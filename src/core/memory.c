#include <stdint.h>

#include "memory.h"
#include "pcb.h"
#include "process/child.h"
#include "utils/queue.h"
#include "utils/debug.h"

/**
 * @attention The code is built specifically for a memory size of 32 bytes to match
 * with the memory_free variable and the frame attribute in mem_page_t types.
 * Any future expansion must change their types and check their logic.
 */
#define MEMORY_SIZE     32
#define CHILD_NUM_PAGES 16  // Child's page table size
#define GLOBAL_SUB      1   // Substitute function: Global (1) or Local (0)

/**
 * @note Swap Queue Element Bits:  
 * | 31 |     30 .. 10     |    9    |   8 .. 4   |    3 .. 0    |
 * | 0  | CHILD IDX (21b)  | CNT (1) | RAM_ADD(5) | PG_IDX (4b)  |
 */
#define QUEUE_CHECK_COUNT(info)         ((info >> 9) & 0x01)
#define QUEUE_GET_CHILD_IDX(info)       (info >> 10)
#define QUEUE_GET_PAGE_IDX(info)        (info & 0x0F)
#define QUEUE_GET_RAM_ADD(info)         ((info << 4) & 0x1F)

// Boolean that checks if the frame is valid (in RAM)
#define FRAME_IS_VALID(frame)           ((frame >> 7) & 0x01)
// Boolean that checks if the frame is dirty (modified)
#define FRAME_IS_DIRTY(frame)           ((frame >> 6) & 0x01)
#define FRAME_SET_DIRTY(frame)          (frame |= 0x40)         // Activates dirty bit
#define FRAME_SET_VALID(frame)          (frame |= 0x80)         // Activates validity bit
#define FRAME_SET_CLEAN(frame)          (frame &= ~0x40)        // Deactivates dirty bit

// Deactivates the bit in a variable
#define DEACTIVATE_BIT(var, idx)        (var &= ~(1 << idx))

typedef struct
{
    uint32_t when;  // Most recent child's PC when mem has accessed its frame in RAM
    /**
     * @attention The frame's MSB set it's validity (if the page is in RAM), and
     * the second MSB says if the page was modified (last operation was a write).
     * The 5 LSB are the RAM's page (index in RAM's array) from 0 to 31.
     * 
     * @note A frame 1_XXXXXX is a valid frame and _1XXXXXX is a modified frame.
     * 0_XXXXXX is an invalid frame and _0XXXXXX is an unmodified frame.
     * 
     * @example |    7   |    6    |  5  |    4 .. 0    |
     *          |  VALID |  DIRTY  |  -  | RAM's index  |
     */
    uint8_t frame;
} memory_page_t;

// Array children's page tables
static memory_page_t page_table[NUM_CHILDREN][CHILD_NUM_PAGES] = { 0 };
static memory_page_t memory_ram[MEMORY_SIZE] = { 0 };
static uint32_t memory_free = ~0U;      // All 32 RAM slots are initially free
static uint32_t memory_lock = 0U;       // Memory slots that are waiting for swap
QUEUE_INIT(memory_swap, NUM_CHILDREN);  // Queue for Swap Syscall

/**
 * @brief Uses an algorithm for substitution, that can be local or
 * global depending on the flag
 * 
 * @return Returns if it was a page Hit, Miss Clean or Miss Dirty.
 */
static uint32_t
_memory_substitute(void)
{
#if GLOBAL_SUB

// Global sub alg

#else

// Local sub alg

#endif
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
        ret_code = MEMORY_CASE_HIT;
    }

    // Memory Miss (Page Fault)
    else {
        // Miss without free space in RAM
        if (memory_free == 0U) ret_code = _memory_substitute();

        // Miss with free RAM slot
        else {
            uint8_t idx = __builtin_ctz(memory_free);   // Finds free spot

            memory_ram[idx] = page_table[child][page];  // Updates RAM
            DEACTIVATE_BIT(memory_free, idx);           // Set slot to occupied

            page_table[child][page].when = pc;
            page_table[child][page].frame = FRAME_SET_VALID(idx);

            ret_code = MEMORY_CASE_MISS_FREE;
        }

        if (IS_CHILD_READ(op)) (FRAME_SET_CLEAN(page_table[child][page].frame));
    }

    if (IS_CHILD_WRITE(op)) (FRAME_SET_DIRTY(page_table[child][page].frame));

    return ret_code;
}


DebugRet
memory_swap_signal(void)
{
    int info = queue_get(&memory_swap);
    if (info == DEBUG_RET_EMPTY_QUEUE) return info;

    if (QUEUE_CHECK_COUNT(info)) {
        assert(queue_put(&memory_swap, info) == DEBUG_RET_SUCCESS);
        return DEBUG_RET_EMPTY_QUEUE;
    }

    else {
        int child = QUEUE_GET_CHILD_IDX(info);
        uint8_t page = QUEUE_GET_PAGE_IDX(info);
        uint8_t mem_idx = QUEUE_GET_RAM_ADD(info);

        FRAME_SET_VALID(page_table[child][page].frame);
        memory_ram[mem_idx] = page_table[child][page];
        DEACTIVATE_BIT(memory_lock, mem_idx);
        
        return child;
    }
}
