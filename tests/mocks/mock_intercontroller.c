/**
 * @file mock_intercontroller.c
 * @brief Accelerated interrupt controller mock for KernelSim integration testing.
 *
 * Emits periodic IRQ0 clock ticks and higher-probability IRQ1, IRQ2, and IRQ3
 * completion interrupts to exercise IPC queues and virtual memory swapping
 * more aggressively during debugging.
 */

#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "ipc/intercontroller.h"

#define MOCK_TIME_SLICE 500 // Time-slice interval in ms
#define MOCK_PROB_1     30  // Accelerated IRQ1 (IPC read) probability in %
#define MOCK_PROB_2     30  // Accelerated IRQ2 (IPC write) probability in %
#define MOCK_PROB_3     70  // Accelerated IRQ3 (Swap I/O) probability in %

/**
 * @brief Writes a raw interrupt signal to STDOUT (connected to KernelSim pipe).
 *
 * @param sig Interrupt signal to emit.
 */
static inline void
_mock_send_irq(IntercontrollerSig sig)
{
    if (write(STDOUT_FILENO, &sig, sizeof(IntercontrollerSig)) == -1) {
        _exit(EXIT_FAILURE);
    }
}

int
main(void)
{
    struct timespec ts;
    ts.tv_sec  = MOCK_TIME_SLICE / 1000;
    ts.tv_nsec = (MOCK_TIME_SLICE % 1000) * 1000000L;

    struct timespec seed_ts;
    clock_gettime(CLOCK_MONOTONIC, &seed_ts);
    srand((unsigned int)(seed_ts.tv_sec ^ seed_ts.tv_nsec));

    raise(SIGSTOP); // Wait for KernelSim to release via SIGCONT

    while (true) {
        nanosleep(&ts, NULL);
        _mock_send_irq(INTERCONTROLLER_SIG_IRQ0);

        if ((rand() % 100) < MOCK_PROB_1) {
            _mock_send_irq(INTERCONTROLLER_SIG_IRQ1);
        }
        if ((rand() % 100) < MOCK_PROB_2) {
            _mock_send_irq(INTERCONTROLLER_SIG_IRQ2);
        }
        if ((rand() % 100) < MOCK_PROB_3) {
            _mock_send_irq(INTERCONTROLLER_SIG_IRQ3);
        }
    }

    return 0;
}
