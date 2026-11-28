#include <stdint.h>

#include "memory.h"
#include "pcb.h"
#include "process/child.h"

// The Page Table shows where each virtual page is in the RAM
#define X(id) memory_page_t memory_page_table_##id[CHILD_NUM_PAGES] = { 0 };
    CHILDREN_LIST
#undef X

// Array with all children's page tables
memory_page_t *page_table[NUM_CHILDREN] = {
#define X(id) memory_page_table_##id,
    CHILDREN_LIST
#undef X
};


uint32_t memory_ram[MEMORY_SIZE] = { 0 };
uint32_t memory_free = ~0x00; // All 32 RAM slots are initially free


static uint32_t
_memory_substitute(void)
{
    return;
}

/**
 * @brief Gets a memory slot for the read or write operation needed by
 * the child.
 * 
 * @param op Operation: contains the R/W information and the index for
 * child's page table (0 - 15).
 * @param child Child index.
 * @param pc Child's PC.
 * 
 * @return Returns if it was a page Hit, Miss Clean or Miss Dirty.
 */
MemoryCase
memory_get_page(uint8_t op, int child, int pc)
{
    uint8_t page = GET_CHILD_PAGE(op);
    uint8_t frame = page_table[child][page].frame;

    // Case Memory Hit
    if (MEMORY_IS_VALID(frame)) {
        if (IS_CHILD_WRITE(op)) (SET_FRAME_DIRTY(page_table[child][page].frame));
        page_table[child][page].when = pc;

        return MEMORY_CASE_HIT;
    }

    // Case Memory Miss (Page Fault)
    else {
        // Miss without free space in RAM
        if (memory_free == 0x00) {
            // _memory_substitute()
            
            if (IS_CHILD_WRITE(op)) return MEMORY_CASE_MISS_WDIRTY;
            else if (IS_CHILD_READ(op)) return MEMORY_CASE_MISS_RDIRTY;
            else return MEMORY_CASE_ERR;
        }

        // Miss with free RAM slot
        else {
            // Find free spot
            for (uint8_t idx = 0; idx < MEMORY_SIZE; ++idx) {
                if (((memory_free >> idx) & 0x01) == 0x01) {
                    // Atualiza slot idx da RAM (memory_ram[idx] = ...)
                    memory_free &= ~(1 << idx); // Sets the slot to occupied

                    // Update child's page table frame
                    page_table[child][page].frame = idx | FRAME_VALIDITY_BIT |
                        ((IS_CHILD_WRITE(op)) ? FRAME_DIRTY_BIT : 0x00);
                    page_table[child][page].when = pc;

                    return MEMORY_CASE_MISS_CLEAN;
                }
            }

            return MEMORY_CASE_ERR;
        }
    }
}
