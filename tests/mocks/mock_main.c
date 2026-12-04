/**
 * @file mock_main.c
 * @brief Non-interactive entry point for the mock integration environment.
 *
 * Bootstraps and launches KernelSim directly without waiting for a manual
 * ENTER confirmation prompt.
 */

#include "core/kernelsim.h"

int
main(void)
{
    kernelsim_init();
    kernelsim_start();
    return 0;
}
