/**
 * @file main.c
 * @brief Entry point for the KernelSim application.
 *
 * Bootstraps the simulated operating system environment and launches the
 * main scheduling and virtual memory management loop.
 */

#include <stdio.h>

#include "core/kernelsim.h"

/**
 * @brief Main entry point.
 *
 * Initializes all kernel resources (shared memory, IPC pipes, child processes,
 * and interrupt controller) and enters the simulation loop. In interactive mode,
 * waits for the user to press ENTER before starting.
 *
 * @return 0 upon normal termination.
 */
int
main(void)
{
#ifndef BENCHMARK
    puts("[Building Kernel Simulation]");
#endif

    kernelsim_init();

#ifndef BENCHMARK
    puts("\n[Kernel Simulation Ready]");
    puts("[Press ENTER to Start Simulation]");
    getchar();
    puts("[Starting Kernel Simulation]");
#endif

    kernelsim_start();

    return 0;
}
