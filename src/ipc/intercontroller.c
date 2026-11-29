/**
 * @file intercontroller.c
 * @brief Implementation of the hardware interrupt controller emulator.
 *
 * Periodically emits IRQ0 (time-slice expiration) and probabilistically emits
 * IRQ1 (IPC read), IRQ2 (IPC write), and IRQ3 (swap I/O completion).
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>

#include "ipc/intercontroller.h"

#define PROB_1 10 // Probability of IRQ1 per tick (in %)
#define PROB_2 5  // Probability of IRQ2 per tick (in %)
#define PROB_3 50 // Probability of IRQ3 per tick (in %)

#ifdef BENCHMARK
#define RAND_SEED 0
#else
#define RAND_SEED 1
#endif

/**
 * @brief Writes a raw interrupt signal value directly to STDOUT (KernelSim pipe).
 *
 * @param sig Interrupt signal to emit.
 */
static inline void
_intercontroller_send(IntercontrollerSig sig)
{
    if (write(STDOUT_FILENO, &sig, sizeof(IntercontrollerSig)) == -1) {
        _exit(EXIT_FAILURE);
    }
}

/**
 * @brief Entry point for the InterController Sim process.
 *
 * Seeds the PRNG, suspends itself until KernelSim sends SIGCONT, and runs the
 * infinite interrupt generation loop.
 *
 * @return Never returns under normal operation.
 */
int
main(void)
{
    struct timespec ts;
    ts.tv_sec  = TIME_SLICE / 1000;
    ts.tv_nsec = (TIME_SLICE % 1000) * 1000000L;

#if RAND_SEED
    struct timespec seed_ts;
    clock_gettime(CLOCK_MONOTONIC, &seed_ts);
    unsigned int seed = (unsigned int)(seed_ts.tv_sec ^ seed_ts.tv_nsec);
    srand(seed);
#else
    srand(42U);
#endif

    raise(SIGSTOP); // Wait for KernelSim to release via SIGCONT

    while (true) {
        nanosleep(&ts, NULL);
        _intercontroller_send(INTERCONTROLLER_SIG_IRQ0);

        int prob_recv = rand() % 100;
        int prob_send = rand() % 100;
        int prob_swap = rand() % 100;

        if (prob_recv < PROB_1) {
            _intercontroller_send(INTERCONTROLLER_SIG_IRQ1);
        }
        if (prob_send < PROB_2) {
            _intercontroller_send(INTERCONTROLLER_SIG_IRQ2);
        }
        if (prob_swap < PROB_3) {
            _intercontroller_send(INTERCONTROLLER_SIG_IRQ3);
        }
    }

    return 0;
}
