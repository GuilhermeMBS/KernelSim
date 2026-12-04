# KernelSim

A POSIX-compliant Operating System kernel simulator written in **C11** (`-Wall -Wextra -pedantic`). It emulates preemptive **Round-Robin** CPU scheduling, asynchronous **Inter-Process Communication (IPC)** over bidirectional UNIX pipes and shared memory, and **Demand-Paged Virtual Memory** with **NRU** page replacement under both **Local** and **Global** scopes.

---

## Overview

`KernelSim` orchestrates **8 concurrent UNIX processes** spawned via `fork()` and `execl()`, isolated into independent process groups (`setpgid`) so the kernel retains exclusive control over terminal signals:

* **1 `KernelSim` process:** Core event loop driven by `poll()` I/O multiplexing (zero busy-waiting), managing process state transitions, context switching, IPC buffers, and virtual memory translation.
* **1 `InterController` process:** Hardware interrupt controller emulator generating periodic time-slice pulses (`IRQ0`) and probabilistic completion interrupts for IPC read (`IRQ1`), IPC write (`IRQ2`), and swap disk I/O (`IRQ3`).
* **6 `child` processes (`A0..A5`):** Application processes paired for peer-to-peer IPC (`0↔1`, `2↔3`, `4↔5`), each operating over a 16-page virtual address space competing for 32 physical RAM frames.

---

## Key Technical Highlights

* **Strict Time-Sharing & CPU Idle:** Preemptive Round-Robin governed by `IRQ0` (`500 ms` quantum). When a process blocks on IPC or swap I/O, the CPU explicitly enters an `IDLE` state until the next `IRQ0`, ensuring equal time-slices across all processes.
* **Encapsulated Virtual Memory Manager (`memory.c`):** Implements 32 physical RAM frames via a reverse-mapped Frame Table (`memory_ram[32]`), `uint32_t` bitmasks (`memory_free`, `memory_lock`), and 1-byte bit-packed Page Table Entries (`VALID | REF | DIRTY | RAM_IDX`).
* **1-Byte Syscall Protocol & Swap Latency Emulation:** Packs IPC and memory syscalls into a single `uint8_t` with blocking ACK synchronization. Clean victim evictions require **1× `IRQ3`** (swap-in), while dirty victims require **2× `IRQ3`** (writeback + re-enqueue + swap-in) using a bit-packed FIFO `Sw_Queue`.
* **NRU Page Replacement (Local vs. Global):** Periodic reference bit reset every `24` clock ticks with timestamp tie-breaking (supporting a global monotonic clock via `GLOBAL_WALL_CLOCK` to prevent I/O-bound bias). Local scope enforces a **Soft Floor** reservation (`LOCAL_SOFT_FLOOR = 4` frames per active process) to eliminate local eviction starvation while dynamically utilizing all 32 RAM frames.
* **Interactive State Visualizer (`CTRL-Z`):** Intercepts `SIGTSTP` to pause all child processes and the interrupt controller, dumping a live PCB table (`PID`, `PC`, `N`, `MEM`, `STATE`, `RECV`, `SEND`, `PG_F`, `WSWP`) without corrupting simulation concurrency.

---

## Project Structure

```text
KernelSim/
├── Makefile                 # Build system (local, global, benchmark, unit tests)
├── run.sh                   # Interactive runner using `exec` for clean CTRL-Z support
├── docs/                    # Technical documentation, specs, and academic reports
│   ├── academics/           # Academic reports and specs
│   │   ├── spec1.pdf / spec2.pdf
│   │   ├── Two reports in pdf
│   │   └── notex.txt        # Personal notebook used during the project development
│   ├── kernelsim.md         # Core kernel, scheduler, IPC, and signal handling
│   ├── memory.md            # VMM architecture, bit-packing, NRU, and Soft Floor
│   ├── make.md              # Build targets, compile-time flags, and benchmark setup
│   ├── tests.md             # Unit test suites and mock environment
├── out/                     # Timestamped benchmark outputs (Local vs. Global)
├── src/
│   ├── main.c               # Entry point and interactive/benchmark bootstrap
│   ├── core/
│   │   ├── kernelsim.{c,h}  # Event loop, scheduler, IPC router, signal handlers
│   │   ├── memory.{c,h}     # Virtual Memory Manager (NRU, RAM bitmasks, Sw_Queue)
│   │   └── pcb.h            # Process Control Block and state machine definitions
│   ├── ipc/
│   │   ├── intercontroller.{c,h} # Hardware IRQ0..IRQ3 emulator
│   │   └── pipes.{c,h}      # Bidirectional UNIX pipe abstraction
│   ├── process/
│   │   └── child.{c,h}      # Simulated application process & 1-byte syscall protocol
│   └── utils/
│       ├── debug.{c,h}      # Return codes and X-Macro state table formatter
│       └── queue.{c,h}      # Static circular FIFO queue (zero dynamic allocation)
└── tests/
    ├── mocks/               # Accelerated mock binaries for integration debugging
    └── suites/              # Unit tests for queues, pipes, intercontroller, and child
```

---

## Getting Started

### Prerequisites

* Linux / POSIX environment
* `gcc` (C11 support) and `make`

### Interactive Execution (with `CTRL-Z` support)

Running directly through `make` causes `make` to intercept `SIGTSTP` (`CTRL-Z`). Use `run.sh`, which compiles the target and replaces the shell process via `exec ./bin/kernel`:

```bash
chmod +x run.sh          # One-time setup
./run.sh local           # Build & run with NRU Local replacement (default)
./run.sh global          # Build & run with NRU Global replacement
```

* Press **`CTRL-Z`** at any point to pause the simulation and inspect the live PCB & page-fault table (press **`CTRL-Z`** again to resume).
* Press **`CTRL-C`** to terminate all child processes cleanly without leaving zombies.

### Build, Benchmark, and Test Commands

```bash
make local               # Compile binaries with NRU Local scope
make global              # Compile binaries with NRU Global scope
make benchmark           # Run 3x Local vs. 3x Global deterministic benchmark into out/
make test_all            # Compile and run all unit test suites
make clean               # Remove build/ and bin/ artifacts (preserves out/)
make clean_out           # Remove saved benchmark logs in out/
make help                # Display all available targets
make mock_env            # Build isolated mock binaries into bin/mocks/
```

### Compile-Time Configuration

| Flag | Default | Description |
| :--- | :---: | :--- |
| `LOCAL_SCOPE` | `1` | Replacement scope: `1` for Local NRU (with Soft Floor), `0` for Global NRU. |
| `GLOBAL_WALL_CLOCK` | `1` | NRU tie-breaker timestamp: `1` for global monotonic clock, `0` for process `PC`. |
| `LOCAL_SOFT_FLOOR` | `4` | Minimum guaranteed RAM frames per active process under Local scope. |
| `BENCHMARK` | *(unset)* | Enabled automatically by `make benchmark` (fixed seeds, `2 ms` tick, auto-exit). |

Example override:

```bash
make benchmark LOCAL_SOFT_FLOOR=5 GLOBAL_WALL_CLOCK=0
```

---

## Benchmark Summary (NRU Local vs. Global)

Using deterministic seeds (`1000 + child_id` and `srand(42)`), `200..400` iterations per process, `LOCAL_SOFT_FLOOR=4`, `GLOBAL_WALL_CLOCK=1`, and `NRU_RESET_TICKS=24`, three consecutive runs produced:

| Policy | Avg. Page Faults | Avg. Dirty Swaps (2× `IRQ3`) | Dirty Swap Ratio |
| :--- | :---: | :---: | :---: |
| **NRU Local (Soft Floor)** | **365.00** | 161.67 | 44.29% |
| **NRU Global** | 386.00 | **162.00** | **41.97%** |

* **Why Local achieved ~5.44% fewer page faults:** Under uniform random page access (`rand() % 16`) combined with long IPC blocks (`IRQ1` at 10%, `IRQ2` at 5%), Global replacement allows active processes to steal frames from I/O-blocked processes (*frame starvation*), causing repeated cold starts upon wake-up. Local Soft Floor isolates each process's resident set across IPC waits.
* **Why Global had a lower dirty-swap ratio:** Scanning all 32 physical frames increases the likelihood of finding a clean `(R=0, M=0)` victim compared to scanning only a single process's `4..7` frames.

Full benchmark logs are stored in [`out/`](out/).

---

## Documentation

* [**Kernel & IPC Architecture**](docs/kernelsim.md) — Process lifecycle, `poll()` engine, state machine, IPC routing, and signal handling.
* [**Virtual Memory Manager**](docs/memory.md) — Bit-packing layouts, Frame Table design, NRU classes, `GLOBAL_WALL_CLOCK`, and Soft Floor invariant.
* [**Build System & Benchmarks**](docs/make.md) — `Makefile` targets, `run.sh` signal isolation, and benchmark reproducibility.
* [**Testing & Mocks**](docs/tests.md) — Unit test suites, assertions, and mock configuration.

---

## Academic Context

Developed for **INF1316 – Operating Systems** at **PUC-Rio** (2026.2) by **Guilherme Machado de Bragança Soares** and **João Pedro Capechi Telhado**, under the guidance of Prof. Markus Endler.
