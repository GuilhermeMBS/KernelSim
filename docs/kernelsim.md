# KernelSim Core Architecture

This document details the process orchestration, preemptive scheduler, asynchronous event engine, IPC routing, and signal handling implemented across `src/core/kernelsim.{c,h}`, `src/core/pcb.h`, `src/ipc/`, `src/process/`, and `src/utils/`.

---

## Process Topology

`KernelSim` manages **8 concurrent UNIX processes** communicating exclusively through anonymous bidirectional pipes and POSIX System V Shared Memory (SHM):

```text
                      +--------------------+
                      |  InterController   |
                      | (IRQ0..IRQ3 pipe)  |
                      +---------+----------+
                                |
                                v
+-----------+  1-byte syscall  +-----------------+  SIGSTOP / SIGCONT  +-----------+
| Child A0  | <--------------> |                 | <-----------------> | Child A1  |
|  (SHM 0)  |  ACK / int data  |    KernelSim    |   brother_p0 / p1   |  (SHM 1)  |
+-----------+                  |   poll() Loop   |                     +-----------+
      ...                      |  (Scheduler &   |                          ...
+-----------+                  |   VMM Bridge)   |                     +-----------+
| Child A4  | <--------------> |                 | <-----------------> | Child A5  |
|  (SHM 4)  |                  +-----------------+   brother_p4 / p5   |  (SHM 5)  |
+-----------+                                                          +-----------+
```

* **`KernelSim` (`src/core/kernelsim.c`):** Master process running the `poll()` event loop, scheduler queues, brother IPC buffers, and virtual memory bridge.
* **`InterController` (`src/ipc/intercontroller.c`):** Hardware interrupt emulator emitting periodic clock pulses (`IRQ0`) and probabilistic completion interrupts (`IRQ1`, `IRQ2`, `IRQ3`).
* **`child` (`src/process/child.c`):** Six simulated user applications (`A0..A5`) paired via `BROTHER_IDX(id) = ((id) + 1) - 2 * ((id) % 2)` into three peer-to-peer couples (`0↔1`, `2↔3`, `4↔5`).

---

## Bootstrapping & Startup Synchronization

`kernelsim_init()` initializes the environment in strict order before returning to `main()`:

1. **Signal Handlers:** Registers `_handle_sig` for `SIGTSTP` (`CTRL-Z`) and `SIGINT` (`CTRL-C`).
2. **Shared Memory Allocation (`_kernelsim_alloc_shm`):** Creates 6 private SHM segments (`shmget` + `shmat`) storing `child_data_t { int pc; int n; }`, allowing the kernel to read process context without blocking IPC pipes.
3. **Bidirectional Pipe Setup (`pipe_make`):** Allocates two unidirectional UNIX pipes (`to[2]` and `from[2]`) per child and for the interrupt controller, rolling back descriptors on partial failure.
4. **Process Spawning & Isolation (`fork` + `execl`):**
   * Every spawned process invokes `setpgid(0, 0)` immediately after `fork()` to move out of the terminal foreground process group, ensuring only `KernelSim` intercepts terminal `SIGTSTP`/`SIGINT` signals.
   * Unused pipe ends (including inherited descriptors from prior loop iterations) are closed in every child.
   * Each child receives `<read_fd> <write_fd> <shm_id> <child_id>` via `execl()`.
5. **Deterministic Stop Barrier (`_kernelsim_wait_stopped`):** Both `child` and `intercontroller` self-suspend via `raise(SIGSTOP)` after initialization. `KernelSim` blocks on `waitpid(pid, &status, WUNTRACED)` for every process before starting, eliminating startup race conditions (such as sending `SIGCONT` before `execl()` finishes) and preventing interleaved boot logs.

---

## Asynchronous Event Loop (`poll()` Engine)

`_kernelsim_engine()` monitors `NUM_CHILDREN + 1` file descriptors with `poll(fds, POLL_SIZE, -1)` (zero busy-waiting):

* **Controller Descriptor (`fds[NUM_CHILDREN]`):** Always monitored for incoming `IntercontrollerSig` values.
* **Child Descriptors (`fds[0..NUM_CHILDREN-1]`):** Monitored for active processes; terminated children (`PCB_STATE_DONE`) have their `fd` set to `-1` so `poll()` ignores them and avoids continuous `POLLHUP` busy-spinning.
* **EINTR Resilience:** If `poll()` is interrupted by `SIGTSTP` (`errno == EINTR`), the engine returns immediately to `kernelsim_start()` so the debug pause/resume routine executes cleanly.
* **Guarded Syscall Dispatch:** Syscalls are only read from `fds[curr_child]` when `curr_child != DEBUG_RET_EMPTY_QUEUE` and `children[curr_child].state == PCB_STATE_RUNNING`.

---

## Preemptive Round-Robin Scheduling & CPU Idle Policy

Process scheduling follows strict equal time-slice allocation:

* **Time-Slice Preemption (`IRQ0`):**
  1. Calls `memory_tick()` to advance the NRU reference-bit reset cycle.
  2. If a child is currently `PCB_STATE_RUNNING`, sends `SIGSTOP`, snapshots `pc` and `n` from SHM into the PCB (`_kernelsim_save_ctx`), sets state to `PCB_STATE_READY`, and enqueues it at the tail of `children_ready`.
  3. Dequeues the next process from `children_ready`, marks it `PCB_STATE_RUNNING`, and resumes it with `SIGCONT`.
* **Explicit CPU Idle on Blocking Syscalls:** Whenever the active child blocks on IPC (`CHILD_READ`, `CHILD_WRITE`), swap I/O (`MISS_CLEAN`, `MISS_DIRTY`), or terminates (`CHILD_DONE`), `curr_child` is set to `DEBUG_RET_EMPTY_QUEUE`. The CPU intentionally remains idle until the next `IRQ0` tick so no process inherits a partial residual time-slice.
* **Immediate Continuation on Fast Memory Accesses:** On `MEMORY_CASE_HIT` or `MEMORY_CASE_MISS_FREE`, `_kernelsim_mem_op()` sends a 1-byte ACK and resumes the same child immediately with `SIGCONT` without yielding the CPU.

---

## Process State Machine (`pcb.h`)

| State (`PcbState`) | Display Label | Description |
| :--- | :--- | :--- |
| `PCB_STATE_READY` | `READY` | Waiting in `children_ready` for the next `IRQ0` dispatch. |
| `PCB_STATE_RUNNING` | `RUNNING` | Currently executing on the CPU (`curr_child`). |
| `PCB_STATE_WAIT_RECV` | `WAIT_RECV` | Blocked in `children_recv` waiting for `IRQ1` (IPC read). |
| `PCB_STATE_WAIT_SEND` | `WAIT_SEND` | Blocked in `children_send` waiting for `IRQ2` (IPC write). |
| `PCB_STATE_WAIT_READ_SWAP` | `WAIT_RSWP` | Blocked in `memory_swap` waiting for `IRQ3` on a read fault. |
| `PCB_STATE_WAIT_WRITE_SWAP` | `WAIT_WSWP` | Blocked in `memory_swap` waiting for `IRQ3` on a write fault. |
| `PCB_STATE_DONE` | `DONE` | Completed `max_iterations`, memory released, and process reaped. |

---

## Syscall Protocol & Peer-to-Peer IPC

### 1-Byte Encoded Syscall Format (`src/process/child.h`)

Every request from `child` to `KernelSim` is transmitted as a single `uint8_t`:

```text
Bit:    7     |     6     |     5     |     4     |     3 .. 0
     [ WRITE  |   READ    |   DONE    |    MEM    |  PAGE_IDX (0..15) ]
       0x80       0x40        0x20        0x10            0x0F
```

* **Pure IPC / Lifecycle Opcodes:** `CHILD_WRITE` (`0x80`), `CHILD_READ` (`0x40`), `CHILD_DONE` (`0x20`).
* **Memory Access Opcodes:** `CHILD_MEM` (`0x10`) OR-ed with `CHILD_READ` or `CHILD_WRITE` and the target virtual page index (`0..15`).
* **Blocking Memory ACK:** After writing a memory opcode, `child` performs a blocking 1-byte `read()` (`_child_read_blocking`) until `KernelSim` sends an ACK (immediately on `HIT`/`MISS_FREE`, or upon the final `IRQ3` swap completion). This prevents pipe race conditions when both `MEM_PROB` (30%) and `SYSCALL_PROB` (15%) trigger in the same iteration.

### Interrupt-Driven IPC Resolution

| Interrupt | Probability (per tick) | Queue / Action in `KernelSim` |
| :--- | :---: | :--- |
| `IRQ0` | `100%` | Calls `memory_tick()`, preempts `curr_child`, schedules next from `children_ready`. |
| `IRQ1` | `10%` | Dequeues `children_recv`, reads from partner's `brother` queue (`0` under `NO_WAIT` if empty), writes `int` to unblock `child`'s `read()`, moves child to `children_ready`. |
| `IRQ2` | `5%` | Dequeues `children_send`, pushes sender's `pc` into its `brother` queue (capacity 16; drops oldest entry if full when partner finishes earlier), moves child to `children_ready`. |
| `IRQ3` | `50%` | Calls `memory_swap_signal()`; if a child finished swap, writes 1-byte ACK and moves child to `children_ready`. |

---

## Process Completion, Cleanup & Signal Handling

* **`CHILD_DONE` Reaping:** When a child emits `CHILD_DONE`, `KernelSim` skips `SIGSTOP`, calls `memory_cleanup_child()`, sends `SIGCONT` to guard against a concurrent stop, and reaps the exiting child immediately via `waitpid(pid, NULL, 0)` to prevent zombie processes.
* **`CTRL-Z` (`SIGTSTP`):** `_handle_sig` sets `volatile sig_atomic_t context_triggered = 1` and rearms the handler. In the main loop, `KernelSim` pauses the controller and active child (`_kernelsim_pause`), prints the formatted PCB table (`_kernelsim_state` driven by `PRINT_COLS_TABLE` X-Macro in `debug.h`), and waits for a second `CTRL-Z` to resume (`_kernelsim_resume`).
* **`CTRL-C` (`SIGINT`):** Iterates over all non-`DONE` children plus the controller, terminates them with `SIGKILL`, and exits immediately via `_exit(0)` (async-signal-safe).
* **Final Cleanup (`_kernelsim_cleanup`):** Once `children_done == NUM_CHILDREN`, closes all pipe descriptors, detaches and removes all SHM segments (`shmdt` + `shmctl(IPC_RMID)`). In `BENCHMARK` mode, prints the final state table, terminates the controller, and exits automatically.