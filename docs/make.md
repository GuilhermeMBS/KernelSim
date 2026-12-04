# Build System, Interactive Runner & Benchmarks

This document explains the `Makefile` architecture, compile-time configuration flags, the `run.sh` interactive launcher, and the automated benchmark pipeline.

---

## Compiler & Strict Standards

All targets are compiled with `gcc` under strict C11 and POSIX.1-2008 compliance with zero warnings:

```text
CFLAGS = -Wall -Wextra -pedantic -std=c11 -D_POSIX_C_SOURCE=200809L -Isrc
```

---

## Directory Layout

| Directory | Purpose | Cleaned by `make clean`? |
| :--- | :--- | :---: |
| `build/` | Intermediate `.o` object files mirroring `src/`. | Yes |
| `bin/` | Main interactive binaries (`kernel`, `child`, `intercontroller`). | Yes |
| `bin/bench/` | Isolated benchmark binaries (`kernel_local`, `kernel_global`, `child`, `intercontroller`) compiled with `-DBENCHMARK`. | Yes |
| `bin/mocks/` | Isolated accelerated mock binaries (`kernel`, `child`, `intercontroller`) built from `tests/mocks/`. | Yes |
| `bin/tests/` | Compiled unit/integration test runners. | Yes |
| `out/` | Timestamped benchmark reports (`benchmark_YYYYMMDD_HHMMSS.txt`). | No (`make clean_out`) |

Keeping `bin/bench/` and `bin/mocks/` separate from `bin/` guarantees that running benchmarks or mock environments never overwrites interactive production binaries.

---

## Interactive Execution (`run.sh`) and `CTRL-Z` Signal Isolation

Running `./bin/kernel` as a child of `make` (e.g., `make run`) breaks interactive `CTRL-Z` debugging: when the user presses `CTRL-Z`, the terminal sends `SIGTSTP` to the entire foreground process group. While `KernelSim` catches `SIGTSTP` to print the PCB table, `make` itself does not ignore `SIGTSTP` and gets suspended by the OS.

`run.sh` solves this in a single command by invoking `make` first and then replacing the shell process with the kernel binary via `exec`:

```bash
chmod +x run.sh      # One-time executable permission
./run.sh local       # Compiles LOCAL_SCOPE=1 and execs ./bin/kernel
./run.sh global      # Compiles LOCAL_SCOPE=0 and execs ./bin/kernel
```

Because `exec ./bin/kernel` reuses the shell's PID without leaving a parent wrapper in the foreground group, `KernelSim` becomes the sole receiver of `CTRL-Z` (`SIGTSTP`) and `CTRL-C` (`SIGINT`), while child processes and the interrupt controller stay isolated via `setpgid(0, 0)`.

---

## Makefile Targets

| Target | Behavior |
| :--- | :--- |
| `make` / `make all` | Builds `bin/kernel`, `bin/child`, and `bin/intercontroller` with current flags (`LOCAL_SCOPE=1` by default). |
| `make local` | Forces recompilation of `memory.o`/`kernelsim.o` with `LOCAL_SCOPE=1` and builds `all`. |
| `make global` | Forces recompilation of `memory.o`/`kernelsim.o` with `LOCAL_SCOPE=0` and builds `all`. |
| `make benchmark` | Builds isolated `-DBENCHMARK` binaries in `bin/bench/`, runs 3 consecutive pairs of `LOCAL` and `GLOBAL` simulations, saves results to `out/benchmark_YYYYMMDD_HHMMSS.txt`, and prints the file to stdout. |
| `make mock_env` | Builds isolated accelerated mock binaries into `bin/mocks/` (run directly via `./bin/mocks/kernel` for `CTRL-Z` support; see [`docs/tests.md`](tests.md)). |
| `make test_all` | Compiles and runs all four test suites (`test_queues`, `test_pipes`, `test_intercontroller`, `test_child`). |
| `make test_<name>` | Compiles and runs an individual test suite (`queues`, `pipes`, `intercontroller`, or `child`). |
| `make clean` | Removes `build/` and `bin/` while preserving saved benchmark history in `out/`. |
| `make clean_out` | Removes the `out/` directory and all saved benchmark logs. |
| `make help` | Prints a quick reference of available commands. |

---

## Compile-Time Configuration Variables

Variables can be overridden directly on the command line without editing source files:

| Variable | Default | Effect |
| :--- | :---: | :--- |
| `LOCAL_SCOPE` | `1` | `1` = NRU Local (with Soft Floor), `0` = NRU Global. |
| `GLOBAL_WALL_CLOCK` | `1` | `1` = global monotonic clock for `when` tie-breaking, `0` = per-process `PC`. |
| `LOCAL_SOFT_FLOOR` | `4` | Guaranteed minimum frames per active child under `LOCAL_SCOPE=1` (valid range `1..5` for 6 children in 32 frames). |

### Override Examples

```bash
# Build interactive Global kernel using per-process PC for tie-breaking
make global GLOBAL_WALL_CLOCK=0

# Build accelerated mock environment under Global NRU scope
make mock_env LOCAL_SCOPE=0

# Benchmark Local (Soft Floor = 5) vs. Global
make benchmark LOCAL_SOFT_FLOOR=5

# Benchmark with literal PC timestamps instead of wall-clock
make benchmark GLOBAL_WALL_CLOCK=0
```

---

## Automated Benchmark Pipeline (`-DBENCHMARK`)

When `make benchmark` runs, `-DBENCHMARK` activates deterministic acceleration across the codebase while preserving the exact 1:1 timing ratio and event probabilities of the interactive build:

| Parameter | Interactive Mode | Benchmark Mode (`-DBENCHMARK`) |
| :--- | :---: | :---: |
| `TIME_SLICE` (`intercontroller.h`) | `500 ms` | `2 ms` |
| `SLEEP_TIME` (`child.c`) | `500 ms` | `2 ms` |
| `MIN_ITER` / `MAX_ITER` (`child.c`) | `5000` / `10000` | `200` / `400` |
| `InterController` PRNG seed | Monotonic clock | Fixed (`srand(42U)`) |
| `child` PRNG seed | Process `PID` | Fixed (`1000U + child_id`) |
| Startup prompt & verbose logs | Enabled | Disabled (prints only final PCB table & totals) |
| Termination behavior | `pause()` awaiting `CTRL-Z`/`CTRL-C` | Prints summary, terminates controller, exits `0` |
| Binary paths (`CHILD_BIN` / `CONTROLLER_BIN`) | `./bin/*` | `./bin/bench/*` |

Each invocation creates a new timestamped file in `out/` (e.g., `out/benchmark_20261129_023744.txt`) recording the active configuration header and all 6 execution tables (`RUN 1..3` for both `LOCAL` and `GLOBAL`).