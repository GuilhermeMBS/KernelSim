/**
 * @file child.c
 * @brief Application process implementation.
 *
 * This process simulates a user application running under a time-sharing 
 * system managed by KernelSim. It performs a random number of iterations 
 * and probabilistically requests IPC read/write operations, relying on 
 * blocking pipe reads to simulate the suspension of system calls.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <signal.h>
#include <unistd.h>
#include <sys/shm.h>
#include <time.h>

#include "process/child.h"
#include "utils/debug.h"

#define MAX_ITER     10000  // Maximum number of loop iterations
#define MIN_ITER     5000   // Minimum number of loop iterations
#define SLEEP_TIME   500    // Half-cycle sleep time in ms
#define SYSCALL_PROB 15     // Probability of a syscall in percentage
#define MEM_PROB     30     // Probability of a virtual memory page change

static int read_pipe;
static int write_pipe;
static child_data_t *data;

/**
 * @brief Generates a random number of iterations for the process lifespan.
 * 
 * @param pid Process ID used as the seed.
 * @return A random integer between MIN_ITER and MAX_ITER.
 */
static inline int
_generate_iterations(pid_t pid)
{
    srand(pid); 
    return (rand() % (MAX_ITER - MIN_ITER + 1)) + MIN_ITER;
}

/**
 * @brief Triggers a system call to the KernelSim.
 * 
 * Sends the requested operation to the kernel via the write pipe.
 * 
 * @param op The requested ChildOp (CHILD_OP_WRITE or CHILD_OP_READ).
 * @return DEBUG_RET_SUCCESS on successful write, exits on failure.
 */
static DebugRet
_child_syscall(uint8_t op)
{
    if (IS_MEM_SYSCALL(op)) {
        if (op & CHILD_READ) {
            printf("[SYSCALL | PC %d] Memory %d Read\n", data->pc, GET_CHILD_PAGE(op));
        } else if (op & CHILD_WRITE) {
            printf("[SYSCALL | PC %d] Memory %d Write\n", data->pc, GET_CHILD_PAGE(op));
        } else perror("[SYSCALL] Memory Operation Failed");
    }

    else printf("[SYSCALL | PC %d] Signal OP %d\n", data->pc, op);

    uint8_t tmp = op;
    ssize_t bytes_written = write(write_pipe, &tmp, sizeof(tmp));
    
    if (bytes_written == -1) {
        perror("[SYSCALL] Write Failed");
        exit(DEBUG_RET_ERR_SYSCALL);
    }

    return DEBUG_RET_SUCCESS;
}

/**
 * @brief Main execution loop of the application process.
 * 
 * @param max_iterations Total number of iterations before the process exits.
 * @return 0 upon successful completion.
 */
static int
_child_loop(int max_iterations)
{
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = SLEEP_TIME * 1000000L; // 500 ms in nanoseconds

    while (data->pc < max_iterations) {
        data->pc++;
        nanosleep(&ts, NULL);

        int mem_prob = rand() % 100;
        if (mem_prob < MEM_PROB) {
            // One page from the 16 possibilities with memory syscall flag activated
            uint8_t mem_op = (rand() % 16) | CHILD_MEM;

            (mem_prob % 2) ? (mem_op |= CHILD_READ) : (mem_op |= CHILD_WRITE);
            _child_syscall(mem_op);
        }

        int syscall_prob = rand() % 100;
        if (syscall_prob < SYSCALL_PROB) {
            if (syscall_prob % 2) {
                _child_syscall(CHILD_READ);
                
                int brother_n;
                ssize_t bytes_read = read(read_pipe, &brother_n, sizeof(brother_n));
                
                if (bytes_read == -1) {
                    printf("[PIPE | PC %d] Read Failed\n", data->pc);
                    return -1;
                }
                
                if (brother_n == 0) {
                    printf("[PIPE | PC %d] Read Pipe Empty (NO_WAIT)\n", data->pc);
                } else {
                    data->n = brother_n;
                    printf("[PIPE | PC %d] Received N = %d\n", data->pc, data->n);
                }
            }
            
            else _child_syscall(CHILD_WRITE);
        }
       
        nanosleep(&ts, NULL);
    }

    return 0;
}

/**
 * @brief Entry point for the child application process.
 * 
 * @param argc Argument count.
 * @param argv Argument vector (expects read_pipe, write_pipe, and shm_id).
 * @return 0 upon successful termination.
 */
int
main(int argc, char *argv[])
{
    if (argc < 4) {
        fprintf(stderr, "Usage: ./child <read_pipe> <write_pipe> <shm_id>\n");
        exit(DEBUG_RET_EXEC_ERROR);
    }
    
    pid_t pid = getpid();
    printf("[Process %d Running]\n", pid);

    read_pipe  = atoi(argv[1]);
    write_pipe = atoi(argv[2]);
    int shm_id = atoi(argv[3]);

    data = (child_data_t *)shmat(shm_id, NULL, 0);
    if (data == (void *)-1) {
        printf("[CHILD | PID %d] shmat failed", pid);
        exit(1);
    }
    
    int max_iterations = _generate_iterations(pid);
    printf("[Process %d] Max Iterations: %d\n", pid, max_iterations);

    raise(SIGSTOP); // Suspends until KernelSim sends SIGCONT
    _child_loop(max_iterations);

    _child_syscall(CHILD_DONE);
    return 0;
}
