# Testing Suites & Mock Environment

This document describes the automated unit/integration test suites in `tests/suites/` and the accelerated mock environment in `tests/mocks/`, both fully aligned with the Phase 2 virtual memory architecture.

---

## Running the Test Suites

All test suites are integrated into the `Makefile`:

```bash
make all              # Builds production binaries required by integration suites
make test_all         # Compiles and executes all four suites sequentially
```

Individual suites can be executed via:

```bash
make test_queues
make test_pipes
make test_intercontroller
make test_child
```

> **Note:** `test_intercontroller` and `test_child` spawn the compiled `./bin/intercontroller` and `./bin/child` executables via `fork()` + `execl()`. Ensure those binaries are built in standard (non-benchmark) mode before running timing-sensitive tests.

---

## Unit & Integration Suites (`tests/suites/`)

### 1. Circular Queue Unit Tests (`tests/suites/test_queues.c`)

Validates the static FIFO circular queue (`src/utils/queue.{h,c}`) and `QUEUE_INIT` macro:

| Test Function | Verification Scope |
| :--- | :--- |
| `test_create_queue` | Confirms `QUEUE_INIT(test, 5)` initializes `size == 5`, `start == 0`, `end == 0`, and `qtd == 0`. |
| `test_queue_put_single_element` | Inserts `10`, verifying `DEBUG_RET_SUCCESS`, buffer placement, `end == 1`, and `qtd == 1`. |
| `test_queue_put_multiple_elements` | Sequentially inserts `{10, 6, 3, 2}` and verifies index progression and `qtd == 4`. |
| `test_queue_get_single_element` | Verifies FIFO retrieval (`5` before `3`) and `start`/`qtd` updates. |
| `test_queue_get_multiple_elements` | Drains 4 elements and inserts `999` to verify circular wrap-around (`end == 0`, `qtd == 1`). |
| `test_queue_full` | Fills a capacity-3 queue, asserts overflow returns `DEBUG_RET_FULL_QUEUE` without corrupting stored data, and drains cleanly. |
| `test_queue_empty` | Drains a capacity-3 queue and asserts underflow returns `DEBUG_RET_EMPTY_QUEUE` with `qtd == 0`. |

---

### 2. Bidirectional Pipe Unit Tests (`tests/suites/test_pipes.c`)

Validates the bidirectional UNIX pipe abstraction (`src/ipc/pipes.{h,c}`):

| Test Function | Verification Scope |
| :--- | :--- |
| `test_pipe_make` | Calls `pipe_make(&p)`, asserts `DEBUG_RET_SUCCESS`, and cleanly closes all four allocated descriptors (`from[PIPE_READ/WRITE]` and `to[PIPE_READ/WRITE]`). |

---

### 3. InterController Integration Tests (`tests/suites/test_intercontroller.c`)

Spawns `./bin/intercontroller`, redirects its `STDOUT` to a pipe, and reads raw `IntercontrollerSig` values using `select()` with `EINTR` retry handling:

| Test Function | Verification Scope |
| :--- | :--- |
| `test_starts_stopped` | Confirms the process self-suspends via `raise(SIGSTOP)` using `waitpid(pid, &status, WUNTRACED)` and `WIFSTOPPED(status)`. |
| `test_iqr_zero` | Sends `SIGCONT`, measures monotonic elapsed time until the first signal arrives, asserts `INTERCONTROLLER_SIG_IRQ0`, and validates timing within `TIME_SLICE ± 100 ms`. |
| `test_valid_signals` | Reads `100` consecutive interrupts, asserts every value belongs to `{IRQ0, IRQ1, IRQ2, IRQ3}`, prints per-IRQ counts, and verifies all four interrupt types occur at least once. |

---

### 4. Application Child Integration Tests (`tests/suites/test_child.c`)

Spawns `./bin/child` attached to a real POSIX Shared Memory segment (`child_data_t`) and bidirectional test pipes, validating the 1-byte (`uint8_t`) syscall protocol and memory ACK handshake:

| Test Function | Verification Scope |
| :--- | :--- |
| `test_starts_stopped` | Confirms the child self-suspends with `SIGSTOP` (`WSTOPSIG(status) == SIGSTOP`) and starts with `pc == 0` and `n == 0` in SHM. |
| `test_child_syscall_write` | Resumes the child with `SIGCONT`, auto-acknowledges any `IS_MEM_SYSCALL(opcode)` via a 1-byte `mock_memory_ack`, waits for `CHILD_WRITE`, and asserts `values->pc > 0`. |
| `test_child_syscall_read` | Resumes the child, auto-acknowledges memory accesses until `CHILD_READ` arrives, writes `expected_n = 42` back through the pipe, and polls SHM (with a `10 s` timeout) to assert `values->n == 42`. |

---

## Mock Integration Environment (`tests/mocks/`)

The `tests/mocks/` directory provides an accelerated integration harness for visually observing scheduling, virtual memory replacement, swap queuing, and `CTRL-Z` inspection without waiting for production timings:

* **`tests/mocks/mock_main.c`:** Minimal non-interactive entry point that initializes and starts `KernelSim` immediately without waiting for `ENTER`.
* **`tests/mocks/mock_intercontroller.c`:** Emits `IRQ0` every `500 ms` alongside elevated completion probabilities (`IRQ1 = 30%`, `IRQ2 = 30%`, `IRQ3 = 70%`) so IPC and swap queues cycle rapidly.
* **`tests/mocks/mock_child.c`:** Runs a `50 ms` loop (10× faster than production `child`) for `200` iterations with elevated probabilities (`50%` virtual memory access with full 1-byte ACK handshake, `20%` peer-to-peer IPC), finishing cleanly with `CHILD_DONE` to exercise `memory_cleanup_child()`.

### Building and Running the Mock Environment

```bash
make mock_env             # Builds isolated mock binaries into bin/mocks/
./bin/mocks/kernel        # Run directly so CTRL-Z (SIGTSTP) works interactively
```

Override policies via the same compile-time flags as the main build (e.g., `make mock_env LOCAL_SCOPE=0`). For deterministic, repeatable Local-vs.-Global performance comparisons using production modules, see **`make benchmark`** in [`docs/make.md`](make.md).