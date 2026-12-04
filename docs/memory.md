# Virtual Memory Manager (VMM)

This document describes the design, data structures, bit-packing layouts, NRU page replacement algorithm, and Soft Floor reservation mechanism encapsulated in `src/core/memory.{h,c}`.

---

## Encapsulation & Public Interface

The VMM is strictly isolated from `KernelSim` and `pcb.h` (depending only on `child.h`, `queue.h`, and `debug.h`). All page tables, physical frame metadata, bitmasks, and the swap queue are `static` to `memory.c` and accessed solely through four public functions declared in `src/core/memory.h`:

| Function | Trigger | Responsibility |
| :--- | :--- | :--- |
| `MemoryCase memory_get_page(uint8_t op, int child, int pc)` | Memory syscall | Translates virtual page, handles hits/faults, allocates free frames, or triggers NRU eviction and swap queuing. |
| `DebugRet memory_tick(void)` | `IRQ0` | Increments internal tick counter and clears all NRU reference bits every `NRU_RESET_TICKS` (`24`) ticks. |
| `int memory_swap_signal(void)` | `IRQ3` | Advances `Sw_Queue` (`memory_swap`), handles 1×/2× `IRQ3` latency, unlocks RAM frame, and returns the unblocked child index (or `DEBUG_RET_EMPTY_QUEUE`). |
| `DebugRet memory_cleanup_child(int child)` | `CHILD_DONE` | Frees all valid RAM frames owned by a terminated process, clears its PTEs, and updates Soft Floor reservations. |

---

## Data Structures & Bit-Packing Layouts

Six processes (`NUM_CHILDREN = 6`) with `16` virtual pages each (`96` virtual pages total) compete for **`32` physical RAM frames** (`MEMORY_SIZE = 32`).

### 1. Per-Process Page Tables (`page_table[6][16]`)

Each Page Table Entry (`memory_page_t`) stores:
* `uint32_t when`: Last-access timestamp (monotonic wall-clock or child `PC`, controlled by `GLOBAL_WALL_CLOCK`).
* `uint8_t frame`: Single-byte packed control flags and physical frame index:

```text
Bit:    7     |    6    |     5     |      4 .. 0
     [ VALID  |   REF   |   DIRTY   |   RAM_IDX (0..31)  ]
       0x80      0x40       0x20              0x1F
```

Placing `REF` at bit 6 and `DIRTY` at bit 5 allows the NRU priority class (`0..3`) to be extracted in a single bitwise expression:

```c
#define NRU_CRITERIA(frame) (((frame) >> 5) & 0x03)
```

### 2. Reverse-Mapped Frame Table (`memory_ram[32]`)

`memory_ram[32]` stores `{ uint8_t child; uint8_t page; }` per physical frame. Control bits (`VALID`, `REF`, `DIRTY`) live exclusively in `page_table` (**single source of truth**), eliminating desynchronization bugs while still enabling $O(1)$ victim invalidation during replacement.

### 3. Physical Frame Bitmasks (`memory_free` & `memory_lock`)

Because RAM has exactly 32 frames, boolean arrays are replaced by two `uint32_t` bitmasks:
* **`memory_free` (init `~0U`):** Bit `i == 1` indicates `RAM[i]` is free. Uses GCC hardware intrinsics `__builtin_ctz(memory_free)` for $O(1)$ first-free-frame lookup and `__builtin_popcount(memory_free)` for free-frame counting.
* **`memory_lock` (init `0U`):** Bit `i == 1` indicates `RAM[i]` is reserved for an in-flight swap operation awaiting `IRQ3`. Any frame in `(memory_free | memory_lock)` is skipped during NRU scans and reference-bit resets, preventing concurrent eviction of a frame in swap transit.

### 4. Packed Swap Queue (`memory_swap`)

Reuses the static integer FIFO `queue_t` (`QUEUE_INIT(memory_swap, NUM_CHILDREN)`) by packing all swap metadata into a non-negative 32-bit `int` (bit 31 is always `0`, preventing collisions with negative `DebugRet` error codes such as `DEBUG_RET_EMPTY_QUEUE = -702`):

```text
Bit:  31 | 30 .. 17 |    16 .. 10    |    9    |   8 .. 4   |  3 .. 0
     [ 0 |  0 .. 0  | CHILD_IDX (7b) | CNT (1) | RAM_IDX(5) | PG_IDX(4) ]
```

---

## Translation & Swap Latency Flow (1× vs. 2× `IRQ3`)

`memory_get_page()` classifies every virtual memory access into four outcomes (`MemoryCase`):

1. **`MEMORY_CASE_HIT` (`VALID == 1`):** Updates `when`, sets `REF = 1`, and sets `DIRTY = 1` if writing. Read hits never clear an existing `DIRTY` bit.
2. **`MEMORY_CASE_MISS_FREE` (`VALID == 0` and free frame eligible):** Allocates `idx = __builtin_ctz(memory_free)`, clears bit `idx` in `memory_free`, binds `memory_ram[idx]`, sets `VALID = 1`, `REF = 1`, `when`, and `DIRTY` according to `R`/`W`.
3. **`MEMORY_CASE_MISS_CLEAN` (Evicted victim has `DIRTY == 0`):**
   * Invalidates victim PTE (`VALID = 0`), locks `selected_frame` in `memory_lock`, and binds `selected_frame` to the requester's PTE (`VALID` remains `0`).
   * Enqueues requester into `memory_swap` with `CNT = 0`.
   * On **1× `IRQ3`** at the head of `memory_swap`, `memory_swap_signal()` sets `VALID = 1` and `REF = 1`, updates `memory_ram[idx]`, unlocks `memory_lock`, and returns `child`.
4. **`MEMORY_CASE_MISS_DIRTY` (Evicted victim has `DIRTY == 1`):**
   * Enqueues requester into `memory_swap` with `CNT = 1` to emulate the extra disk writeback before swap-in.
   * On the **1st `IRQ3`** at the head of `memory_swap`, `memory_swap_signal()` clears bit 9 (`QUEUE_REDUCE_COUNT`), re-enqueues the element at the **tail** of `memory_swap`, and returns `DEBUG_RET_EMPTY_QUEUE` (process stays blocked).
   * On the **2nd `IRQ3`** when the element reaches the head again with `CNT == 0`, swap-in completes and the process is unblocked.

---

## NRU Replacement Policy & Tie-Breaking

`_memory_substitute()` performs a single $O(32)$ scan over occupied, unlocked frames, selecting the candidate with the lowest NRU class `(R, M)`:

| Eviction Priority | NRU Class | `R` (Ref) | `M` (Dirty) | Swap Latency |
| :---: | :---: | :---: | :---: | :--- |
| 1st (Best victim) | `0` (`00`) | `0` | `0` | Clean, unreferenced (1× `IRQ3`) |
| 2nd | `1` (`01`) | `0` | `1` | Dirty, unreferenced (2× `IRQ3`) |
| 3rd | `2` (`10`) | `1` | `0` | Clean, recently referenced (1× `IRQ3`) |
| 4th (Last resort) | `3` (`11`) | `1` | `1` | Dirty, recently referenced (2× `IRQ3`) |

* **Periodic Reference Reset:** Every `NRU_RESET_TICKS = 24` clock interrupts (~4 full Round-Robin rotations across 6 children), `_memory_reset_reference()` clears `R` on all active unlocked frames so stale dirty pages drop to class `1` and do not stay permanently pinned in RAM.
* **Oldest-Timestamp Tie-Breaker & `GLOBAL_WALL_CLOCK`:** Ties within the same NRU class are broken by the smallest `when`. Because comparing individual process `PC`s under Global scope penalizes I/O-bound processes (whose `PC` lags behind CPU-bound peers), `GLOBAL_WALL_CLOCK=1` (default) stores a global monotonic counter (`++mem_clock`) in `when`. Setting `GLOBAL_WALL_CLOCK=0` reverts `when` to the literal child `pc`.

---

## Local vs. Global Scope & Soft Floor Invariant

The replacement scope is selected at compile time via `LOCAL_SCOPE`:

* **Global Scope (`LOCAL_SCOPE=0`):** Any occupied, unlocked frame in `memory_ram[0..31]` is a valid victim.
* **Local Scope (`LOCAL_SCOPE=1`):** `_memory_substitute()` filters strictly for `memory_ram[i].child == child`.

### Preventing Local Starvation via Soft Floor

Under unrestricted dynamic allocation, five active processes could claim all 32 frames before a sixth I/O-delayed process makes its first memory access, leaving it with zero local victims. Instead of a rigid static partition that wastes leftover frames, `memory.c` implements a **Soft Floor** (`LOCAL_SOFT_FLOOR = 4` frames per active process):

* **Packed Ownership Counter (`uint32_t frames_count`):** Stores each child's owned frame count in 5-bit fields (`6 × 5 = 30` bits), accessed via `GET_FRAMES_COUNT`, `INC_FRAMES_COUNT`, and `CLEAR_FRAMES_COUNT`.
* **Reservation Counter (`uint8_t reserved_frames`):** Initialized to `NUM_CHILDREN * LOCAL_SOFT_FLOOR` (`24`), leaving `8` floating frames available dynamically.
* **Allocation Rule:** A child consumes a free frame from `memory_free` only if:
  * `used_frames < LOCAL_SOFT_FLOOR` (claiming its own guaranteed floor; decrements `reserved_frames`), **or**
  * `__builtin_popcount(memory_free) > reserved_frames` (excess frames exist beyond other active children's unfulfilled floors).
* **Invariant:** $\text{popcount}(\text{memory\_free}) \ge \text{reserved\_frames}$ always holds. Therefore, any process that enters `_memory_substitute()` is guaranteed to own at least `LOCAL_SOFT_FLOOR` unlocked frames of its own (never failing to find a local victim), while still allowing all 32 frames to be utilized.
* **Reclamation on Exit:** When a child finishes (`memory_cleanup_child`), its frames return to `memory_free`, any unused portion of its floor (`LOCAL_SOFT_FLOOR - used_frames`) is subtracted from `reserved_frames`, and its 5-bit counter is cleared so remaining processes dynamically absorb 100% of physical RAM.