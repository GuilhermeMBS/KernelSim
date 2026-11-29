/**
 * @file memory.h
 * @brief Virtual Memory Manager (VMM) public interface for KernelSim.
 *
 * Encapsulates the simulated physical RAM (32 page frames), per-process page
 * tables (16 virtual pages per process), swap wait queue (Sw_Queue), and NRU
 * page replacement algorithm under compile-time Local or Global scope.
 */

#ifndef MEMORY_H
#define MEMORY_H

#include <stdint.h>

#include "utils/debug.h"

/**
 * @brief Number of IRQ0 ticks between periodic NRU reference bit resets.
 */
#define NRU_RESET_TICKS 24U

/**
 * @brief Outcome of a virtual memory page translation request.
 */
typedef enum
{
    MEMORY_CASE_HIT,        // Page is already valid in RAM
    MEMORY_CASE_MISS_FREE,  // Page fault resolved immediately via a free RAM frame
    MEMORY_CASE_MISS_CLEAN, // Page fault replacing a clean victim (requires 1x IRQ3)
    MEMORY_CASE_MISS_DIRTY, // Page fault replacing a dirty victim (requires 2x IRQ3)
    MEMORY_CASE_ERR         // Internal error during page translation or substitution
} MemoryCase;

/**
 * @brief Translates and resolves a virtual memory access for a child process.
 *
 * Checks the requesting process's page table. On a hit, updates the access
 * timestamp, reference bit, and dirty bit (if writing). On a page fault,
 * allocates a free frame when allowed or invokes NRU substitution and enqueues
 * the request in the swap queue.
 *
 * @param op Encoded syscall byte containing R/W flags and virtual page index (0..15).
 * @param child Requesting child process index (0..NUM_CHILDREN-1).
 * @param pc Current program counter of the requesting child.
 * @return A MemoryCase value describing how the access was handled.
 */
MemoryCase
memory_get_page(uint8_t op, int child, int pc);

/**
 * @brief Advances the internal NRU clock tick on each IRQ0 interrupt.
 *
 * Periodically clears the reference bit (R) of all occupied, unlocked RAM
 * frames every NRU_RESET_TICKS ticks.
 *
 * @return DEBUG_RET_SUCCESS on success.
 */
DebugRet
memory_tick(void);

/**
 * @brief Processes a swap completion interrupt (IRQ3).
 *
 * Dequeues the head of the swap queue. If its wait counter is still set
 * (dirty victim writeback phase), clears the counter and re-enqueues it at
 * the tail. Otherwise, finishes loading the page into RAM, unlocks the frame,
 * and returns the unblocked child index.
 *
 * @return Unblocked child index (>= 0), or DEBUG_RET_EMPTY_QUEUE if no process
 *         completed its swap operation on this IRQ3.
 */
int
memory_swap_signal(void);

/**
 * @brief Releases all RAM frames owned by a terminated child process.
 *
 * Marks the child's valid frames as free in the physical memory bitmask,
 * clears its page table entries, and releases its local soft-floor reservation.
 *
 * @param child Index of the terminated child process.
 * @return DEBUG_RET_SUCCESS on success.
 */
DebugRet
memory_cleanup_child(int child);

#endif /* MEMORY_H */
