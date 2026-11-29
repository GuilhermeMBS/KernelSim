/**
 * @file intercontroller.h
 * @brief Interrupt controller emulator signal definitions.
 *
 * Defines the time-slice frequency and interrupt request (IRQ) signal values
 * emitted by the InterController Sim process to KernelSim.
 */

#ifndef INTERCONTROLLER_H
#define INTERCONTROLLER_H

/**
 * @brief Time-slice frequency for the Round-Robin scheduler (in milliseconds).
 *
 * Accelerated proportionally in BENCHMARK builds to allow fast local-vs-global
 * comparison runs while preserving relative event probabilities.
 */
#ifdef BENCHMARK
#define TIME_SLICE 5
#else
#define TIME_SLICE 500
#endif

/**
 * @brief System interrupt signal enumerations.
 */
typedef enum
{
    INTERCONTROLLER_SIG_IRQ0, // Periodic time-slice interrupt
    INTERCONTROLLER_SIG_IRQ1, // IPC pipe read completion interrupt
    INTERCONTROLLER_SIG_IRQ2, // IPC pipe write completion interrupt
    INTERCONTROLLER_SIG_IRQ3, // Virtual memory swap I/O completion interrupt
    INTERCONTROLLER_SIG_ERROR // Internal controller error signal
} IntercontrollerSig;

#endif /* INTERCONTROLLER_H */
