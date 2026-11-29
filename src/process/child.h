/**
 * @file child.h
 * @brief Definitions for application process data and operations.
 *
 * This header defines the system call operations that an application process 
 * can request from the kernel, as well as the shared memory context structure 
 * used to synchronize the Program Counter (PC) and the partner's counter (N).
 */

#ifndef CHILD_H
#define CHILD_H

#define NUM_CHILDREN 6          // Total number of simulated application processes.

#define CHILD_WRITE 0x80 // Write Operation Signal
#define CHILD_READ  0x40 // Read Operation Signal
#define CHILD_DONE  0x20 // Done Operation Signal
#define CHILD_MEM   0x10 // Memory Access Operation

// Verification of each flag and the mask for the page
#define IS_MEM_SYSCALL(op)  ((op & CHILD_MEM) == CHILD_MEM)
#define IS_CHILD_WRITE(op)  ((op & CHILD_WRITE) == CHILD_WRITE)
#define IS_CHILD_READ(op)   ((op & CHILD_READ) == CHILD_READ)
#define GET_CHILD_PAGE(op)  ((op & 0x0F))

/**
 * @brief Process context stored in shared memory.
 *
 * Holds the execution state of a child process. KernelSim maps this 
 * structure to read the process PC and update the received N value.
 */
typedef struct
{
    int pc; // Program Counter: Current iteration of the process
    int n;  // Received Counter: Partner's PC retrieved via IPC
} child_data_t;

#endif /* CHILD_H */
