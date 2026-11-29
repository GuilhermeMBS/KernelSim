/**
 * @file memory.c
 * @brief Virtual Memory Manager (VMM) implementation using NRU replacement.
 *
 * Manages a simulated 32-frame physical RAM, per-process 16-entry page tables,
 * free and swap-locked frame bitmasks, and a FIFO swap wait queue (Sw_Queue)
 * supporting clean (1x IRQ3) and dirty (2x IRQ3) victim replacement.
 */

#include <stdio.h>
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>

#include "memory.h"
#include "process/child.h"
#include "utils/queue.h"
#include "utils/debug.h"

// Substitute function scope flag: Local (1) or Global (0)
#ifndef LOCAL_SCOPE
#define LOCAL_SCOPE       1
#endif

// Tie-breaker timestamp mode: Global monotonic wall-clock (1) or Child PC (0)
#ifndef GLOBAL_WALL_CLOCK
#define GLOBAL_WALL_CLOCK 0
#endif

/**
 * @attention Built specifically for a RAM size of 32 frames so that the
 * memory_free and memory_lock bitmasks map 1-to-1 onto uint32_t and the
 * RAM index fits in the 5 LSB of memory_page_t.frame.
 */
#define MEMORY_SIZE           32
#define CHILD_NUM_PAGES       16  // Child's page table size
#define IS_VALID_CHILD(child) (((child) >= 0) && ((child) < NUM_CHILDREN))

/**
 * @note Swap Queue Element Bits (int of 32 or 16 bits):
 * | 31 |  30 .. 17  |     16 .. 10     |    9    |   8 .. 4   |    3 .. 0    |
 * | 00 |  00 .. 00  |  CHILD IDX (7b)  | CNT (1) | RAM_ADD(5) | PG_IDX (4b)  |
 */
#define QUEUE_CHECK_COUNT(info)     (((info) >> 9) & 0x01)
#define QUEUE_REDUCE_COUNT(info)    ((info) &= ~(1 << 9))
#define QUEUE_GET_CHILD_IDX(info)   ((info) >> 10)
#define QUEUE_GET_PAGE_IDX(info)    ((info) & 0x0F)
#define QUEUE_GET_RAM_ADD(info)     (((info) >> 4) & 0x1F)
// Builds the packed element for the swap queue
#define QUEUE_BUILD_ELEMENT(child, count, add, pg)                                          \
    ((((child) << 10) | ((count) << 9) | ((add) << 4) | (pg)))

// Bitfield helpers for memory_page_t.frame
#define FRAME_IS_VALID(frame)       (((frame) >> 7) & 0x01)
#define FRAME_IS_REFERENCED(frame)  (((frame) >> 6) & 0x01)
#define FRAME_IS_DIRTY(frame)       (((frame) >> 5) & 0x01)
#define FRAME_GET_RAM_ADD(frame)    ((frame) & 0x1F)
#define FRAME_SET_VALID(frame)      ((frame) |= 0x80)       // Activates validity bit
#define FRAME_SET_INVALID(frame)    ((frame) &= ~0x80)      // Deactivates validity bit
#define FRAME_SET_REF(frame)        ((frame) |= 0x40)       // Activates reference bit
#define FRAME_SET_UNREF(frame)      ((frame) &= ~0x40)      // Deactivates reference bit
#define FRAME_SET_DIRTY(frame)      ((frame) |= 0x20)       // Activates dirty bit
#define FRAME_SET_CLEAN(frame)      ((frame) &= ~0x20)      // Deactivates dirty bit

// Extracts the 2-bit NRU class in removal priority order: (R, M) = 00 < 01 < 10 < 11
#define NRU_CRITERIA(frame)         (((frame) >> 5) & 0x03)

#define DEACTIVATE_BIT(var, idx)    ((var) &= ~(1U << (idx)))
#define ACTIVATE_BIT(var, idx)      ((var) |= (1U << (idx)))

/**
 * @brief Page Table Entry (PTE) for a single virtual page.
 */
typedef struct
{
    uint32_t when;  // Access timestamp (wall-clock or child PC) of most recent RAM access
    /**
     * @attention Bit 7 (MSB) is the validity bit (page present in RAM), bit 6
     * is the NRU reference bit, bit 5 is the dirty/modify bit (written while
     * in RAM), and the 5 LSB store the RAM frame index (0 to 31).
     *
     * @example |   7   |  6  |   5   |    4 .. 0    |
     *          | VALID | REF | DIRTY | RAM's index  |
     */
    uint8_t frame;
} memory_page_t;

/**
 * @brief Frame Table entry storing the current owner of a physical RAM slot.
 */
typedef struct
{
    uint8_t child;  // Owner child index (0..NUM_CHILDREN-1)
    uint8_t page;   // Owner virtual page index (0..CHILD_NUM_PAGES-1)
} memory_frame_t;

// Per-process page tables and physical RAM state
static memory_page_t page_table[NUM_CHILDREN][CHILD_NUM_PAGES] = { 0 };
static memory_frame_t memory_ram[MEMORY_SIZE] = { 0 };
static uint32_t memory_free = ~0U;      // Bit i == 1 means RAM[i] is free
static uint32_t memory_lock = 0U;       // Bit i == 1 means RAM[i] is locked in swap
static uint32_t nru_tick_counter = 0U;  // Counter of IRQ0 ticks for NRU reference reset
QUEUE_INIT(memory_swap, NUM_CHILDREN);  // FIFO wait queue for swap operations

#if GLOBAL_WALL_CLOCK
static uint32_t mem_clock = 0U;         // Global monotonic counter across all accesses
#endif

// Wrappers and data structures for the soft floor approach in local substitution
#if LOCAL_SCOPE

#ifndef LOCAL_SOFT_FLOOR
// Soft floor of guaranteed frames per active child
#define LOCAL_SOFT_FLOOR 4
#endif

/**
 * Packed bitfield storing the number of owned RAM frames per child.
 * With 6 children, each occupies 5 bits (child 0 in bits 0..4, child 1 in
 * bits 5..9, etc.), totaling 30 bits.
 * @attention If NUM_CHILDREN exceeds 6, the storage type must be widened.
 */
static uint32_t frames_count = 0U;
static uint8_t reserved_frames = (NUM_CHILDREN * LOCAL_SOFT_FLOOR);

#define GET_FRAMES_COUNT(child)     ((frames_count >> ((child) * 5)) & 0x1FU)
#define INC_FRAMES_COUNT(child)     (frames_count += (1U << ((child) * 5)))
#define CLEAR_FRAMES_COUNT(child)   (frames_count &= ~(0x1FU << ((child) * 5)))
#endif

/**
 * @brief Selects a victim frame using the NRU algorithm (local or global scope
 *        according to LOCAL_SCOPE), evicts it, locks the frame, and enqueues
 *        the requesting page in the swap queue.
 *
 * @param child Requesting child index.
 * @param page Requesting virtual page index (0..15).
 * @return MEMORY_CASE_MISS_CLEAN, MEMORY_CASE_MISS_DIRTY, or MEMORY_CASE_ERR.
 */
static MemoryCase
_memory_substitute(int child, uint8_t page)
{
    uint32_t invalid_frames = (memory_free | memory_lock);
    uint32_t best_when = UINT32_MAX;        // Oldest timestamp tie-breaker within same class
    uint8_t best_criteria = UINT8_MAX;      // Lowest (R, M) class wins eviction
    uint8_t selected_frame = UINT8_MAX;
    uint8_t selected_child, selected_page, criteria;

    // Scan physical RAM to select the lowest-priority NRU victim
    for (int i = 0; i < MEMORY_SIZE; i++) {
        // Skip frames that are free or currently locked in swap I/O
        if ((invalid_frames >> i) & 1U) continue;
#if LOCAL_SCOPE
        if (memory_ram[i].child != child) continue;
#endif

        selected_child = memory_ram[i].child;
        selected_page = memory_ram[i].page;
        criteria = NRU_CRITERIA(page_table[selected_child][selected_page].frame);
        uint32_t selected_when = page_table[selected_child][selected_page].when;

        if (
            (criteria < best_criteria) ||
            ((criteria == best_criteria) && (selected_when < best_when))
        ) {
            selected_frame = i;
            best_criteria = criteria;
            best_when = selected_when;
        }
    }

    if (selected_frame == UINT8_MAX) {
        fprintf(stderr, "[MEM] Asked for substitution, but no victim could be found.\n");
        return MEMORY_CASE_ERR;
    }

    // Lock the selected frame, invalidate the victim PTE, and bind frame index to requester
    ACTIVATE_BIT(memory_lock, selected_frame);
    selected_child = memory_ram[selected_frame].child;
    selected_page = memory_ram[selected_frame].page;
    FRAME_SET_INVALID(page_table[selected_child][selected_page].frame);
    page_table[child][page].frame = selected_frame;

    bool is_dirty = FRAME_IS_DIRTY(page_table[selected_child][selected_page].frame);
    int element = QUEUE_BUILD_ELEMENT(child, is_dirty, selected_frame, page);
    DebugRet qret = queue_put(&memory_swap, element);
    assert(qret == DEBUG_RET_SUCCESS);
    (void)qret;

    return is_dirty ? MEMORY_CASE_MISS_DIRTY : MEMORY_CASE_MISS_CLEAN;
}

/**
 * @brief Clears the NRU reference bit (R) of all occupied, unlocked RAM frames.
 *
 * @return DEBUG_RET_SUCCESS on success.
 */
static DebugRet
_memory_reset_reference(void)
{
    uint32_t invalid_frames = (memory_free | memory_lock);
    uint8_t child, page;

    for (int i = 0; i < MEMORY_SIZE; i++) {
        if ((invalid_frames >> i) & 1U) continue;

        child = memory_ram[i].child;
        page = memory_ram[i].page;
        FRAME_SET_UNREF(page_table[child][page].frame);
    }

    return DEBUG_RET_SUCCESS;
}


DebugRet
memory_tick(void)
{
    if (++nru_tick_counter >= NRU_RESET_TICKS) {
        _memory_reset_reference();
        nru_tick_counter = 0U;
    }

    return DEBUG_RET_SUCCESS;
}


MemoryCase
memory_get_page(uint8_t op, int child, int pc)
{
    if (!IS_VALID_CHILD(child)) {
        fprintf(stderr, "[MEM] Invalid child index: %d\n", child);
        return MEMORY_CASE_ERR;
    }

#if GLOBAL_WALL_CLOCK
    uint32_t access_time = ++mem_clock;
    (void)pc;
#else
    uint32_t access_time = (uint32_t)pc;
#endif

    uint8_t page = GET_CHILD_PAGE(op);
    uint8_t frame = page_table[child][page].frame;
    MemoryCase ret_code = MEMORY_CASE_ERR;

    // Memory Hit
    if (FRAME_IS_VALID(frame)) {
        page_table[child][page].when = access_time;
        FRAME_SET_REF(page_table[child][page].frame);
        ret_code = MEMORY_CASE_HIT;
    }

    // Memory Miss (Page Fault)
    else {
        bool can_use_free = (memory_free != 0U);
#if LOCAL_SCOPE
        uint8_t used_frames = GET_FRAMES_COUNT(child);
        if (can_use_free) {
            can_use_free = (used_frames < LOCAL_SOFT_FLOOR) ||
                           (__builtin_popcount(memory_free) > reserved_frames);
        }
#endif

        if (can_use_free) {
            uint8_t idx = __builtin_ctz(memory_free);   // Find first free frame
            memory_ram[idx].child = child;              // Update RAM owner child
            memory_ram[idx].page = page;                // Update RAM owner page
            DEACTIVATE_BIT(memory_free, idx);           // Mark slot as occupied

            page_table[child][page].frame = idx;
            FRAME_SET_VALID(page_table[child][page].frame);
            FRAME_SET_REF(page_table[child][page].frame);

#if LOCAL_SCOPE
            INC_FRAMES_COUNT(child);
            if (used_frames < LOCAL_SOFT_FLOOR) reserved_frames--;
#endif
            ret_code = MEMORY_CASE_MISS_FREE;
        } else {
            ret_code = _memory_substitute(child, page);
        }

        if (ret_code == MEMORY_CASE_ERR) return ret_code;

        page_table[child][page].when = access_time;
        if (IS_CHILD_READ(op)) FRAME_SET_CLEAN(page_table[child][page].frame);
    }

    if (IS_CHILD_WRITE(op)) FRAME_SET_DIRTY(page_table[child][page].frame);

    return ret_code;
}


int
memory_swap_signal(void)
{
    int info = queue_get(&memory_swap);
    if (info == DEBUG_RET_EMPTY_QUEUE) return info;

    // First IRQ3 of a dirty replacement: writeback finished, re-enqueue for swap-in read
    if (QUEUE_CHECK_COUNT(info)) {
        QUEUE_REDUCE_COUNT(info);
        DebugRet qret = queue_put(&memory_swap, info);
        assert(qret == DEBUG_RET_SUCCESS);
        (void)qret;

        return DEBUG_RET_EMPTY_QUEUE;
    } else {
        int child = QUEUE_GET_CHILD_IDX(info);
        uint8_t page = QUEUE_GET_PAGE_IDX(info);
        uint8_t idx = QUEUE_GET_RAM_ADD(info);

        FRAME_SET_VALID(page_table[child][page].frame);
        FRAME_SET_REF(page_table[child][page].frame);
        memory_ram[idx].child = child;
        memory_ram[idx].page = page;

        DEACTIVATE_BIT(memory_lock, idx);
        return child;
    }
}


DebugRet
memory_cleanup_child(int child)
{
    if (!IS_VALID_CHILD(child)) {
        fprintf(stderr, "[MEM] Invalid child index on cleanup: %d\n", child);
        return DEBUG_RET_ERR_SYSCALL;
    }

    for (int i = 0; i < CHILD_NUM_PAGES; i++) {
        uint8_t frame = page_table[child][i].frame;

        if (FRAME_IS_VALID(frame)) {
            ACTIVATE_BIT(memory_free, FRAME_GET_RAM_ADD(frame));
            page_table[child][i].frame = 0;
        }
    }

#if LOCAL_SCOPE
    uint8_t used_frames = GET_FRAMES_COUNT(child);
    if (used_frames < LOCAL_SOFT_FLOOR) reserved_frames -= (LOCAL_SOFT_FLOOR - used_frames);
    CLEAR_FRAMES_COUNT(child);
#endif

    return DEBUG_RET_SUCCESS;
}
