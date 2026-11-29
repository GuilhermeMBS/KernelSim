/**
 * @file child.c
 * @brief Application process implementation.
 *
 * This process simulates a user application running under a time-sharing
 * system managed by KernelSim. It performs a random number of iterations
 * and probabilistically requests virtual memory accesses and IPC read/write
 * operations, relying on blocking pipe reads to synchronize with KernelSim.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#include <sys/shm.h>
#include <time.h>

#include "process/child.h"
#include "utils/debug.h"

#ifdef BENCHMARK
#define MAX_ITER     400    // Accelerated max iterations for benchmarking
#define MIN_ITER     200    // Accelerated min iterations for benchmarking
#define SLEEP_TIME   2      // Half-cycle sleep time in ms (1:1 ratio with TIME_SLICE)

#else
#define MAX_ITER     10000  // Maximum number of loop iterations
#define MIN_ITER     5000   // Minimum number of loop iterations
#define SLEEP_TIME   500    // Half-cycle sleep time in ms

#endif

#define SYSCALL_PROB 15     // Probability of an IPC syscall in percentage
#define MEM_PROB     30     // Probability of a virtual memory page change

static int read_pipe;
static int write_pipe;
static child_data_t *data;

/**
 * @brief Generates a random number of iterations for the process lifespan.
 *
 * @param seed PRNG seed (deterministic child_id in benchmark, PID otherwise).
 * @return A random integer between MIN_ITER and MAX_ITER.
 */
static inline int
_generate_iterations(unsigned int seed)
{
    srand(seed);
    return (rand() % (MAX_ITER - MIN_ITER + 1)) + MIN_ITER;
}

/**
 * @brief Triggers a system call or simulated memory access to KernelSim.
 *
 * Sends the requested encoded operation byte to the kernel via the write pipe.
 *
 * @param op Encoded operation byte (IPC flag or memory flags + page index).
 * @return DEBUG_RET_SUCCESS on successful write, exits on failure.
 */
static DebugRet
_child_syscall(uint8_t op)
{
#ifndef BENCHMARK
    if (IS_MEM_SYSCALL(op)) {
        if (IS_CHILD_READ(op)) {
            printf("[MEM | PC %d] Accessing Page %d (Read)\n", data->pc, GET_CHILD_PAGE(op));
        } else if (IS_CHILD_WRITE(op)) {
            printf("[MEM | PC %d] Accessing Page %d (Write)\n", data->pc, GET_CHILD_PAGE(op));
        } else {
            fprintf(stderr, "[MEM] Invalid Memory Operation: 0x%02X\n", op);
        }
    } else {
        const char *op_name = (op == CHILD_READ)  ? "RECV" :
                              (op == CHILD_WRITE) ? "SEND" :
                              (op == CHILD_DONE)  ? "DONE" : "UNKNOWN";
        printf("[SYSCALL | PC %d] Requesting %s\n", data->pc, op_name);
    }
#endif

    uint8_t tmp = op;
    ssize_t bytes_written = write(write_pipe, &tmp, sizeof(tmp));

    if (bytes_written == -1) {
        perror("[SYSCALL] Write Failed");
        exit(DEBUG_RET_ERR_SYSCALL);
    }

    return DEBUG_RET_SUCCESS;
}

/**
 * @brief Blocking pipe read helper that transparently retries on EINTR.
 *
 * @param buf Destination buffer.
 * @param len Number of bytes to read.
 * @return Bytes read (> 0) on success, or <= 0 on EOF/error.
 */
static ssize_t
_child_read_blocking(void *buf, size_t len)
{
    ssize_t bytes_read;

    do {
        bytes_read = read(read_pipe, buf, len);
    } while (bytes_read == -1 && errno == EINTR);

    return bytes_read;
}

/**
 * @brief Main execution loop of the application process.
 *
 * @param max_iterations Total number of iterations before the process exits.
 * @return 0 upon successful completion, -1 on pipe read failure.
 */
static int
_child_loop(int max_iterations)
{
    struct timespec ts;
    ts.tv_sec = SLEEP_TIME / 1000;
    ts.tv_nsec = (SLEEP_TIME % 1000) * 1000000L;

    while (data->pc < max_iterations) {
        data->pc++;
        nanosleep(&ts, NULL);

        int mem_prob = rand() % 100;
        if (mem_prob < MEM_PROB) {
            // One page from the 16 possibilities with memory syscall flag activated
            uint8_t mem_op = (uint8_t)(rand() % 16) | CHILD_MEM;
            (mem_prob % 2) ? (mem_op |= CHILD_READ) : (mem_op |= CHILD_WRITE);
            _child_syscall(mem_op);

            // Wait for KernelSim ACK (immediate on HIT/MISS_FREE, or after final IRQ3)
            uint8_t mem_ack = 0;
            if (_child_read_blocking(&mem_ack, sizeof(mem_ack)) <= 0) {
                fprintf(stderr, "[PIPE | PC %d] Memory ACK Read Failed\n", data->pc);
                return -1;
            }
        }

        int syscall_prob = rand() % 100;
        if (syscall_prob < SYSCALL_PROB) {
            if (syscall_prob % 2) {
                _child_syscall(CHILD_READ);

                int brother_n = 0;
                if (_child_read_blocking(&brother_n, sizeof(brother_n)) <= 0) {
                    fprintf(stderr, "[PIPE | PC %d] Read Failed\n", data->pc);
                    return -1;
                }

                if (brother_n == 0) {
#ifndef BENCHMARK
                    printf("[PIPE | PC %d] Read Pipe Empty (NO_WAIT)\n", data->pc);
#endif
                } else {
                    data->n = brother_n;
#ifndef BENCHMARK
                    printf("[PIPE | PC %d] Received N = %d\n", data->pc, data->n);
#endif
                }
            } else {
                _child_syscall(CHILD_WRITE);
            }
        }

        nanosleep(&ts, NULL);
    }

    return 0;
}

/**
 * @brief Entry point for the child application process.
 *
 * @param argc Argument count.
 * @param argv Argument vector (expects read_pipe, write_pipe, shm_id, [child_id]).
 * @return 0 upon successful termination.
 */
int
main(int argc, char *argv[])
{
    if (argc < 4) {
        fprintf(stderr, "Usage: ./child <read_pipe> <write_pipe> <shm_id> [child_id]\n");
        exit(DEBUG_RET_EXEC_ERROR);
    }

    pid_t pid = getpid();
    read_pipe  = atoi(argv[1]);
    write_pipe = atoi(argv[2]);
    int shm_id = atoi(argv[3]);
    int child_id = (argc >= 5) ? atoi(argv[4]) : (int)pid;

    data = (child_data_t *)shmat(shm_id, NULL, 0);
    if (data == (void *)-1) {
        fprintf(stderr, "[CHILD | PID %d] shmat failed\n", (int)pid);
        exit(DEBUG_RET_ERR_SHM);
    }

#ifdef BENCHMARK
    unsigned int seed = 1000U + (unsigned int)child_id;
#else
    unsigned int seed = (unsigned int)pid;
    (void)child_id;
#endif

    int max_iterations = _generate_iterations(seed);
#ifndef BENCHMARK
    printf("[Process %d Running]\n", (int)pid);
    printf("[Process %d] Max Iterations: %d\n", (int)pid, max_iterations);
    fflush(stdout);
#endif

    raise(SIGSTOP); // Suspends until KernelSim sends SIGCONT
    _child_loop(max_iterations);

    _child_syscall(CHILD_DONE);
    shmdt(data);
    return 0;
}
