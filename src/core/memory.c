#include <stdint.h>

#include "memory.h"
#include "pcb.h"
#include "process/child.h"
#include "utils/queue.h"
#include "utils/debug.h"

// Substitute function scope flag: Local (1) or Global (0)
#ifndef LOCAL_SCOPE
#define LOCAL_SCOPE       1
#endif

/**
 * @attention The code is built specifically for a memory size of 32 bytes to match
 * with the memory_free variable and the frame attribute in mem_page_t types.
 * Any future expansion must change their types and check their logic.
 */
#define MEMORY_SIZE     32
#define CHILD_NUM_PAGES 16  // Child's page table size

/**
 * @note Swap Queue Element Bits (int of 32 or 16 bits):  
 * | 31 |  30 .. 17  |     16 .. 10     |    9    |   8 .. 4   |    3 .. 0    |
 * | 00 |  00 .. 00  |  CHILD IDX (7b)  | CNT (1) | RAM_ADD(5) | PG_IDX (4b)  |
 */
#define QUEUE_CHECK_COUNT(info)     ((info >> 9) & 0x01)
#define QUEUE_GET_CHILD_IDX(info)   (info >> 10)
#define QUEUE_GET_PAGE_IDX(info)    (info & 0x0F)
#define QUEUE_GET_RAM_ADD(info)     ((info >> 4) & 0x1F)
// Builds the element for the swap queue
#define QUEUE_BUILD_ELEMENT(child, count, add, pg)                                          \
((child << 10) | (count << 9) | (add << 4) | pg)

// Boolean that checks if the frame is valid (in RAM)
#define FRAME_IS_VALID(frame)       ((frame >> 7) & 0x01)
// Boolean that checks if the frame is dirty (modified)
#define FRAME_IS_DIRTY(frame)       ((frame >> 5) & 0x01)
// Boolean that checks if the frame is referenced
#define FRAME_IS_REFERENCED(frame)  ((frame >> 6) & 0x01)
#define FRAME_GET_RAM_ADD(frame)    (frame & 0x1F)
#define FRAME_SET_DIRTY(frame)      (frame |= 0x20)         // Activates dirty bit
#define FRAME_SET_VALID(frame)      (frame |= 0x80)         // Activates validity bit
#define FRAME_SET_CLEAN(frame)      (frame &= ~0x20)        // Deactivates dirty bit
#define FRAME_SET_REF(frame)        (frame |= 0x40)         // Activates dirty bit
#define FRAME_SET_UNREF(frame)      (frame &= ~0x40)        // Activates dirty bit

#define NRU_CRITERIA(frame)         (((frame >> 5) & 0x03)) // Criteria (R, M)

#define DEACTIVATE_BIT(var, idx)    (var &= ~(1U << (idx))) // Deactivates bit in a variable
#define ACTIVATE_BIT(var, idx)      (var |= (1U << (idx)))  // Activates bit in a variable

typedef struct
{
    uint32_t when;  // Most recent child's PC when mem has accessed its frame in RAM
    /**
     * @attention The frame's MSB set it's validity (if the page is in RAM), and
     * the second MSB says if the page was modified (last operation was a write).
     * The third MSB is for the NRU substitution algorithm (reference bit), while the
     * 5 LSB are the RAM's page (index in RAM's array) from 0 to 31.
     * 
     * @note A frame 1_XXXXXX is a valid frame and _1XXXXXX is a modified frame.
     * 0_XXXXXX is an invalid frame and _0XXXXXX is an unmodified frame.
     * 
     * @example |    7   |   6   |    5    |    4 .. 0    |
     *          |  VALID |  REF  |  DIRTY  | RAM's index  |
     */
    uint8_t frame;
} memory_page_t;

typedef struct
{
    uint8_t child;
    uint8_t page;
} memory_frame_t;

// Array children's page tables
static memory_page_t page_table[NUM_CHILDREN][CHILD_NUM_PAGES] = { 0 };
static memory_frame_t memory_ram[MEMORY_SIZE] = { 0 };
static uint32_t memory_free = ~0U;      // All 32 RAM slots are initially free
static uint32_t memory_lock = 0U;       // Memory slots that are waiting for swap
QUEUE_INIT(memory_swap, NUM_CHILDREN);  // Queue for Swap Syscall

// Wrappers and data structures for the soft floor approach in local substitution
#if LOCAL_SCOPE
#define LOCAL_SOFT_FLOOR 4U // Soft Floor for each process in RAM
/**
 * Variable that holds the number of frames from each child.
 * As there are 6 children, each one holds 5 bits (first 5 bits for the first child and
 * so on), totalizing 30 bits.
 * @attention If the number of children is greater then 6, the size of the variable must
 * change (e.g.: uint64_t would hold 12 children and uint128_t holds 25 children).
 * @note Its name is used in the GET_FRAMES_COUNT wrapper, so they must match.
 */
static uint32_t frames_count = 0U;
static uint8_t reserved_frames = (NUM_CHILDREN * LOCAL_SOFT_FLOOR);
#define GET_FRAMES_COUNT(child) ((frames_count >> child) & LOCAL_SOFT_FLOOR)
#endif

/**
 * @brief Uses an NRU algorithm for substitution, that can be local or
 * global depending on the flag LOCAL_SCOPE.
 * 
 * @return Returns if it was a page Miss Clean or Miss Dirty.
 */
static MemoryCase
_memory_substitute(int child)
{
    uint32_t invalid_frames = (memory_free | memory_lock);
    uint32_t best_when = 0;                 // Best when (untie criteria)
    uint8_t best_criteria = UINT8_MAX;      // Should be the minimum (R, D)
    uint8_t selected_frame = UINT8_MAX;
    uint8_t selected_child, selected_page, criteria;

    // Finds a spot for the swap
    for (int i = 0; i < MEMORY_SIZE; i++) {
        // Skips frames locked (swap) or free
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
            ((criteria == best_criteria) && (selected_when > best_when))
        ) {
            selected_frame = i;
            best_criteria = criteria;
            best_when = selected_when;
        }
    }

    if (selected_frame == UINT8_MAX) {
        perror("Asked for Substitution, but no Victim could be Found");
        return MEMORY_CASE_ERR;
    }
    ACTIVATE_BIT(memory_lock, selected_frame); // Reserves the slot for the Swap

    if (FRAME_IS_DIRTY(page_table[selected_child][selected_page].frame)) {
        int element = QUEUE_BUILD_ELEMENT(selected_child, 1U, selected_frame, selected_page);
        assert(queue_put(&memory_swap, element) == DEBUG_RET_FULL_QUEUE);
        return MEMORY_CASE_MISS_DIRTY;
    } else {
        int element = QUEUE_BUILD_ELEMENT(selected_child, 0U, selected_frame, selected_page);
        assert(queue_put(&memory_swap, element) == DEBUG_RET_FULL_QUEUE);
        return MEMORY_CASE_MISS_CLEAN;
    }
}


MemoryCase
memory_get_page(uint8_t op, int child, int pc)
{
    uint8_t page = GET_CHILD_PAGE(op);
    uint8_t frame = page_table[child][page].frame;
    MemoryCase ret_code = MEMORY_CASE_ERR;

    // Memory Hit
    if (FRAME_IS_VALID(frame)) {
        page_table[child][page].when = pc;
        FRAME_SET_REF(page_table[child][page].frame);
        ret_code = MEMORY_CASE_HIT;
    }

    // Memory Miss (Page Fault)
    else {
        // Miss without free space in RAM
        if (memory_free == 0U) ret_code = _memory_substitute(child);

        // Miss with free RAM slot
        else {
#if LOCAL_SCOPE
            uint8_t used_frames = GET_FRAMES_COUNT(child);

            if (used_frames < LOCAL_SOFT_FLOOR ||
                (__builtin_popcount(memory_free) > reserved_frames)) {

#endif
            uint8_t idx = __builtin_ctz(memory_free);   // Finds free spot
            memory_ram[idx].child = child;              // Update RAMs Child
            memory_ram[idx].page = page;                // Update RAMs Page
            DEACTIVATE_BIT(memory_free, idx);           // Set slot to occupied

            page_table[child][page].when = pc;
            page_table[child][page].frame = FRAME_SET_VALID(idx);

            ret_code = MEMORY_CASE_MISS_FREE;
#if LOCAL_SCOPE
                if (used_frames < LOCAL_SOFT_FLOOR) reserved_frames--;
            }
            
            else ret_code = _memory_substitute(child);
#endif
        }

        if (IS_CHILD_READ(op)) (FRAME_SET_CLEAN(page_table[child][page].frame));
    }

    if (IS_CHILD_WRITE(op)) (FRAME_SET_DIRTY(page_table[child][page].frame));

    return ret_code;
}


DebugRet
memory_reset_ref(void)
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
memory_swap_signal(void)
{
    int info = queue_get(&memory_swap);
    if (info == DEBUG_RET_EMPTY_QUEUE) return info;

    if (QUEUE_CHECK_COUNT(info)) {
        assert(queue_put(&memory_swap, info) == DEBUG_RET_SUCCESS);
        return DEBUG_RET_EMPTY_QUEUE;
    } else {
        int child = QUEUE_GET_CHILD_IDX(info);
        uint8_t page = QUEUE_GET_PAGE_IDX(info);
        uint8_t idx = QUEUE_GET_RAM_ADD(info);

        FRAME_SET_VALID(page_table[child][page].frame);
        memory_ram[idx].child = child;
        memory_ram[idx].page = page;
        DEACTIVATE_BIT(memory_lock, idx);
        
        return child;
    }
}


DebugRet
memory_cleanup_child(int child)
{
    for (int i = 0; i < CHILD_NUM_PAGES; i++) {
        uint8_t frame = page_table[child][i].frame;
        
        if(FRAME_IS_VALID(frame)) {
            ACTIVATE_BIT(memory_free, FRAME_GET_RAM_ADD(frame));
            page_table[child][i].frame = 0;
        }
    }

    return DEBUG_RET_SUCCESS;
}
