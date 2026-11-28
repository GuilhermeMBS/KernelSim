#ifndef MEMORY_H
#define MEMORY_H

#include <stdint.h>

#include "utils/debug.h"

#define NRU_RESET_TICKS 24

// Return cases when there is a request for memory access
typedef enum
{
    MEMORY_CASE_HIT,
    MEMORY_CASE_MISS_FREE,
    MEMORY_CASE_MISS_CLEAN,
    MEMORY_CASE_MISS_DIRTY,
    MEMORY_CASE_ERR
} MemoryCase;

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
memory_get_page(uint8_t op, int child, int pc);

DebugRet
memory_reset_ref(void);

DebugRet
memory_swap_signal(void);

DebugRet
memory_cleanup_child(int child);

#endif /* MEMORY_H */
