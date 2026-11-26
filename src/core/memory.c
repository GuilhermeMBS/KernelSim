#include <stdint.h>

#include "memory.h"
#include "utils/debug.h"


DebugRet
memory_substitute(uint8_t* mem)
{
    return;
}


/**
 * @return The index of the free slot
 */
uint8_t
memory_allocate_in_free_slot()
{
    for (uint8_t idx = 0; idx < MEMORY_SIZE; ++idx) {
        if (((memory_free >> idx) & 1) == 1) {
            return;
        }
    }
}


DebugRet
memory_get_page(memory_page_t* mem)
{
    if (MEMORY_IS_VALID(mem->frame)) return MEMORY_CASE_HIT;

    else {

    }
}
