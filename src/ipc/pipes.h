/**
 * @file pipes.h
 * @brief Bidirectional pipe definitions and utilities.
 *
 * Encapsulates a pair of standard UNIX unidirectional pipes to provide
 * full-duplex communication between KernelSim and child processes.
 */

#ifndef PIPES_H
#define PIPES_H

#include "utils/debug.h"

#define PIPE_READ  0 // Read end index of a UNIX pipe
#define PIPE_WRITE 1 // Write end index of a UNIX pipe

/**
 * @brief Structure representing a bidirectional pipe pair.
 */
typedef struct
{
    int to[2];   // Parent -> Child pipe
    int from[2]; // Child -> Parent pipe
} pipe_t;

/**
 * @brief Creates and initializes a bidirectional pipe pair.
 *
 * If creation of the second pipe fails, rolls back by closing the first pipe's
 * file descriptors before returning an error code.
 *
 * @param p Pointer to the pipe_t structure to initialize.
 * @return DEBUG_RET_SUCCESS on success, DEBUG_RET_PIPE_ERROR on failure.
 */
DebugRet
pipe_make(pipe_t *p);

#endif /* PIPES_H */
