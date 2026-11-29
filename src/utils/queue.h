/**
 * @file queue.h
 * @brief Static circular FIFO queue data structure and utilities.
 *
 * Provides a fixed-capacity circular queue backed by statically allocated
 * integer arrays, avoiding dynamic memory allocation (malloc/free).
 */

#ifndef QUEUE_H
#define QUEUE_H

#include "utils/debug.h"

/**
 * @brief Circular FIFO queue structure.
 */
typedef struct
{
    int *buffer; // Pointer to the underlying integer storage array
    int start;   // Index of the front element
    int end;     // Index of the next available insertion slot
    int size;    // Maximum capacity of the queue
    int qtd;     // Current number of stored elements
} queue_t;

/**
 * @brief Internal implementation macro for static queue allocation.
 */
#define _QUEUE_INIT_IMPL(name, q_size)   \
    static int _##name##_buffer[q_size]; \
    static queue_t name = {              \
        .buffer = _##name##_buffer,      \
        .start  = 0,                     \
        .end    = 0,                     \
        .size   = q_size,                \
        .qtd    = 0                      \
    }

/**
 * @brief Declares and initializes a static circular queue of capacity q_size.
 *
 * @param name Identifier for the created queue_t instance.
 * @param q_size Maximum number of elements the queue can store.
 */
#define QUEUE_INIT(name, q_size) _QUEUE_INIT_IMPL(name, q_size)

/**
 * @brief Inserts an element at the tail of the queue.
 *
 * @param q Pointer to the target queue.
 * @param e Integer element to enqueue.
 * @return DEBUG_RET_SUCCESS on success, DEBUG_RET_FULL_QUEUE if full.
 */
DebugRet
queue_put(queue_t *q, int e);

/**
 * @brief Removes and returns the element at the head of the queue.
 *
 * @param q Pointer to the target queue.
 * @return Front integer element on success, or DEBUG_RET_EMPTY_QUEUE if empty.
 */
DebugRet
queue_get(queue_t *q);

#endif /* QUEUE_H */
