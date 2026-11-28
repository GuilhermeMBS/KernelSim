#ifndef MEMORY_H
#define MEMORY_H

#include <stdbool.h>
#include <stdint.h>

#include "utils/debug.h"

/**
 * @attention The code is built specifically for a memory size of 32 bytes to match
 * with the memory_free variable and the frame attribute in mem_page_t types.
 * Any future expansion must change their types and check their logic.
 */
#define MEMORY_SIZE 32
#define CHILD_NUM_PAGES 16 // Child's page table size

#define FRAME_VALIDITY_BIT  0x80    // First bit of frame
#define FRAME_DIRTY_BIT     0x40    // Second bit of frame
#define FRAME_SLOT_BITS     0x1F    // 5 LSB from the frame


typedef enum
{
    MEMORY_CASE_HIT,
    MEMORY_CASE_MISS_CLEAN,
    MEMORY_CASE_MISS_RDIRTY,
    MEMORY_CASE_MISS_WDIRTY,
    MEMORY_CASE_ERR
} MemoryCase;

typedef struct
{
    uint32_t when;  // Most recent child's PC when mem has accessed its frame in RAM
    /**
     * @attention The frame's MSB set it's validity (if the page is in RAM), and
     * the second MSB says if the page was modified (last operation was a write).
     * The 5 LSB are the RAM's page (index in RAM's array) from 0 to 31.
     * @note A frame 1_XXXXXX is a valid frame and _1XXXXXX is a modified frame.
     * 0_XXXXXX is an invalid frame and _0XXXXXX is an unmodified frame.
     */
    uint8_t frame;
} memory_page_t;


// Gets the RAM's page (index in RAM's array) from 0 to 31
#define MEMORY_GET_SLOT(frame) (frame & FRAME_SLOT_BITS)
/**
 * Checks if the frame is valid:
 * 1: The page is already in RAM
 * 0: The page is not in RAM
 */
#define MEMORY_IS_VALID(frame) ((frame & FRAME_VALIDITY_BIT) == true)
/**
 * Checks if the frame is dirty:
 * 1: The page was modified (last operation was a write)
 * 0: The page was not modified
 */
#define MEMORY_IS_DIRTY(frame) ((frame & FRAME_DIRTY_BIT) == true)
// Activates the dirty flag for the frame
#define SET_FRAME_DIRTY(frame) (frame |= FRAME_DIRTY_BIT)


MemoryCase
memory_get_page(uint8_t op, int child, int pc);

#endif /* MEMORY_H */
