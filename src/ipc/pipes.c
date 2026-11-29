/**
 * @file pipes.c
 * @brief Implementation of bidirectional pipe utilities.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "ipc/pipes.h"


DebugRet
pipe_make(pipe_t *p)
{
    if (pipe(p->to) < 0) {
        perror("[PIPE ERROR] Failed to create 'to' pipe");
        return DEBUG_RET_PIPE_ERROR;
    }
#ifndef BENCHMARK
    puts("Pipe 'To' Created");
#endif

    if (pipe(p->from) < 0) {
        perror("[PIPE ERROR] Failed to create 'from' pipe");
        close(p->to[PIPE_READ]);
        close(p->to[PIPE_WRITE]);
        return DEBUG_RET_PIPE_ERROR;
    }
#ifndef BENCHMARK
    puts("Pipe 'From' Created");
#endif

    return DEBUG_RET_SUCCESS;
}
