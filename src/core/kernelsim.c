/**
 * @file kernelsim.c
 * @brief Core Kernel Simulator implementation for time-sharing, IPC, and virtual memory.
 *
 * This file implements the simulated operating system kernel. It is responsible for:
 * - Bootstrapping the environment (Shared Memory, Pipes, Process Forking).
 * - Implementing a Round-Robin scheduler driven by clock interrupts (IRQ0).
 * - Managing Inter-Process Communication (IPC) via internal queues and blocking pipes.
 * - Handling virtual memory accesses, page faults, and swap completions (IRQ3).
 * - Providing a debug interface (via SIGTSTP/CTRL-Z) and automated benchmark mode.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <assert.h>
#include <poll.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/types.h>
#include <sys/wait.h>

#include "kernelsim.h"
#include "memory.h"
#include "pcb.h"
#include "ipc/intercontroller.h"
#include "process/child.h"
#include "utils/queue.h"
#include "utils/debug.h"

#define READ  0
#define WRITE 1

#ifndef CHILD_BIN
#define CHILD_BIN      "./bin/child"
#endif

#ifndef CONTROLLER_BIN
#define CONTROLLER_BIN "./bin/intercontroller"
#endif

// Macro for the Name of the Brother Pipes for X-Macro
#define BROTHER_PIPES(id)   brother_p##id
#define BROTHER_IDX(id)     (((id) + 1) - 2 * ((id) % 2)) // Brother Index Macro

// Allocate brother pipes (Kernel fake pipes for peer-to-peer data buffering)
#define X(id) QUEUE_INIT(BROTHER_PIPES(id), BROTHER_PIPE_SIZE);
CHILDREN_LIST
#undef X

// Array of pointers to brother pipes for indexed access
static queue_t *brother_pipes[NUM_CHILDREN] = {
#define X(id) &BROTHER_PIPES(id),
    CHILDREN_LIST
#undef X
};

static pcb_child_t children[NUM_CHILDREN];              // Children PCB Array
static pcb_controller_t controller;                     // Intercontroller Pipe
static child_data_t *shared_context[NUM_CHILDREN];      // Context Pointers
static int shmids[NUM_CHILDREN];                        // Shared Memory ID
static int children_done = 0;                           // Counter of children in Done State

// Currently running child ID, or EMPTY if CPU is idle
static int curr_child = DEBUG_RET_EMPTY_QUEUE;
static bool running = false;                            // Global Simulation State Flag
static volatile sig_atomic_t context_triggered = 0;     // CTRL-Z Flag

QUEUE_INIT(children_ready, NUM_CHILDREN);               // Queue for Ready Processes
QUEUE_INIT(children_recv, NUM_CHILDREN);                // Queue for Waiting Recv Syscall
QUEUE_INIT(children_send, NUM_CHILDREN);                // Queue for Waiting Send Syscall


/**
 * @brief Global signal handler for the KernelSim.
 *
 * Captures SIGTSTP (CTRL-Z) to toggle the debug state, rearming the signal
 * to allow multiple toggles (SysV behavior). Captures other termination signals
 * to gracefully kill all child processes before exiting, preventing zombies.
 *
 * @param sig The received signal number.
 */
static void
_handle_sig(int sig)
{
    if (sig == SIGTSTP) {
        context_triggered = 1;
        signal(SIGTSTP, _handle_sig); // Reset signal handler
    }
    // Other signals should kill all active processes as well as the kernelsim
    else {
        for (int i = 0; i < NUM_CHILDREN; i++) {
            if (children[i].state != PCB_STATE_DONE) {
                kill(children[i].pid, SIGKILL);
            }
        }
        kill(controller.pid, SIGKILL);
        _exit(0); // Avoid deadlocks from C flush of simple exit(0)
    }
}

/**
 * @brief Prints the current state of all processes in a formatted table.
 *
 * Invoked when the simulation is paused via CTRL-Z or finishes in BENCHMARK mode.
 * Displays Context (PC, N, MEM), State, IPC syscall counts, and page fault metrics.
 */
static void
_kernelsim_state(void)
{
    int total_pf = 0;
    int total_dirty = 0;

#ifdef BENCHMARK
    puts("[BENCHMARK FINAL STATE]");
#else
    printf("[CTRL-Z SIGNAL RECEIVED] Current Child: %d\n", curr_child);
#endif
    debug_print_table_header();

    for (int i = 0; i < NUM_CHILDREN; i++) {
        pcb_child_t child = children[i];
        total_pf += child.data.page_faults;
        total_dirty += child.data.nswap_dirty;

        // Must follow the order of PRINT_COLS_TABLE and use pcb_state_strings
        printf("%-*d%-*d%-*d%-*d%-*d%-*s%-*d%-*d%-*d%-*d\n",
            DEBUG_COL_WIDTH_CHILD,          i,
            DEBUG_COL_WIDTH_PID,            (int)child.pid,
            DEBUG_COL_WIDTH_PC,             child.ctx.pc,
            DEBUG_COL_WIDTH_N,              child.ctx.n,
            DEBUG_COL_WIDTH_MEM,            child.data.last_mem,
            DEBUG_COL_WIDTH_STATE,          pcb_state_strings[child.state],
            DEBUG_COL_WIDTH_READ_SYSCALLS,  child.data.nread,
            DEBUG_COL_WIDTH_WRITE_SYSCALLS, child.data.nwrite,
            DEBUG_COL_WIDTH_PAGE_FAULTS,    child.data.page_faults,
            DEBUG_COL_WIDTH_WSWAP_SYSCALLS, child.data.nswap_dirty
        );
    }

    debug_print_table_separator();
    printf("TOTAL PAGE FAULTS: %d | DIRTY SWAPS (2x IRQ3): %d (%.2f%%)\n",
        total_pf,
        total_dirty,
        (total_pf > 0) ? ((100.0 * total_dirty) / total_pf) : 0.0
    );
    debug_print_table_separator();
}

/**
 * @brief Waits until a freshly forked process reaches its initial raise(SIGSTOP).
 *
 * Prevents startup race conditions where SIGCONT could be sent before the child
 * or controller finishes execl() and suspends itself.
 *
 * @param pid Process ID to synchronize.
 */
static void
_kernelsim_wait_stopped(pid_t pid)
{
    int status = 0;
    pid_t ret;

    do {
        ret = waitpid(pid, &status, WUNTRACED);
    } while (ret == -1 && errno == EINTR);

    if (ret <= 0 || !WIFSTOPPED(status)) {
        fprintf(stderr, "[KERNEL] Process %d failed to reach initial STOP state.\n", (int)pid);
        exit(DEBUG_RET_WAIT_ERROR);
    }
}

/**
 * @brief Initializes the bidirectional pipes for all application processes.
 * @return DEBUG_RET_SUCCESS on success. Exits on failure.
 */
static inline DebugRet
_kernelsim_build_child_pipes(void)
{
#ifndef BENCHMARK
    printf("Building %d Children Pipes...\n", NUM_CHILDREN);
#endif
    for (int i = 0; i < NUM_CHILDREN; i++) {
        if (pipe_make(&(children[i].child)) != DEBUG_RET_SUCCESS) {
            exit(DEBUG_RET_PIPE_ERROR);
        }
    }
#ifndef BENCHMARK
    puts("Children Pipes Ready.");
#endif

    return DEBUG_RET_SUCCESS;
}

/**
 * @brief Initializes the bidirectional pipes for the Intercontroller.
 * @return DEBUG_RET_SUCCESS on success. Exits on failure.
 */
static inline DebugRet
_kernelsim_build_controller_pipes(void)
{
#ifndef BENCHMARK
    puts("Building Intercontroller Pipes...");
#endif
    if (pipe_make(&controller.child) != DEBUG_RET_SUCCESS) {
        exit(DEBUG_RET_PIPE_ERROR);
    }
#ifndef BENCHMARK
    puts("Intercontroller Pipes Ready.");
#endif

    return DEBUG_RET_SUCCESS;
}

/**
 * @brief Allocates and attaches POSIX Shared Memory segments for each child.
 *
 * This memory is used by children to update their PC and N values without
 * blocking the IPC pipes, allowing the kernel to read them at will.
 *
 * @return DEBUG_RET_SUCCESS on success. Exits on failure.
 */
static inline DebugRet
_kernelsim_alloc_shm(void)
{
#ifndef BENCHMARK
    printf("Allocating %d shared memories...\n", NUM_CHILDREN);
#endif

    for (int i = 0; i < NUM_CHILDREN; i++) {
        shmids[i] = shmget(IPC_PRIVATE, sizeof(child_data_t), IPC_CREAT | 0666);
        if (shmids[i] < 0) {
            perror("[SHM] Shmget Error");
            exit(EXIT_FAILURE);
        }

        shared_context[i] = (child_data_t *)shmat(shmids[i], NULL, 0);
        if (shared_context[i] == (void *)-1) {
            perror("[SHM] Shmat Error");
            exit(EXIT_FAILURE);
        }

        shared_context[i]->n = shared_context[i]->pc = 0;
    }

#ifndef BENCHMARK
    puts("Shared Memories Ready.");
#endif
    return DEBUG_RET_SUCCESS;
}

/**
 * @brief Saves the current PC and N from shared memory into the kernel's PCB.
 * @return DEBUG_RET_SUCCESS on success.
 */
static inline DebugRet
_kernelsim_save_ctx(void)
{
    children[curr_child].ctx.pc = (*shared_context[curr_child]).pc;
    children[curr_child].ctx.n = (*shared_context[curr_child]).n;

    return DEBUG_RET_SUCCESS;
}

/**
 * @brief Delegates a memory access syscall to the VMM and updates the child PCB.
 *
 * On immediate resolution (HIT or MISS_FREE), sends a 1-byte ACK and resumes
 * the child immediately. On swap eviction, moves the child to a swap wait state.
 *
 * @param op Encoded memory access syscall byte.
 * @return true if the process was blocked waiting for swap (CPU enters IDLE),
 *         false if resolved immediately (process keeps running).
 */
static bool
_kernelsim_mem_op(uint8_t op)
{
    children[curr_child].data.last_mem = GET_CHILD_PAGE(op);

    MemoryCase access = memory_get_page(op, curr_child, children[curr_child].ctx.pc);

    switch (access) {
        case MEMORY_CASE_MISS_DIRTY:
            children[curr_child].data.nswap_dirty++;
            /* fall through */
        case MEMORY_CASE_MISS_CLEAN:
        {
            children[curr_child].data.page_faults++;
            (IS_CHILD_READ(op)) ?
                (children[curr_child].state = PCB_STATE_WAIT_READ_SWAP) :
                (children[curr_child].state = PCB_STATE_WAIT_WRITE_SWAP);

            return true;
        }

        case MEMORY_CASE_MISS_FREE:
            children[curr_child].data.page_faults++;
            /* fall through */
        case MEMORY_CASE_HIT:
        {
            uint8_t ack = 1;
            if (write(children[curr_child].child.to[WRITE], &ack, sizeof(ack)) == -1) {
                perror("[MEM] ACK Write Error");
            }
            kill(children[curr_child].pid, SIGCONT);
            return false;
        }

        case MEMORY_CASE_ERR:
        default:
            fprintf(stderr, "[MEM] Memory Get Page Error for child %d\n", curr_child);
            exit(EXIT_FAILURE);
    }
}

/**
 * @brief Core interrupt handler for signals sent by the Intercontroller.
 *
 * Handles time-slicing (IRQ0) and simulated asynchronous hardware responses
 * for IPC and swap operations (IRQ1, IRQ2, IRQ3), unlocking blocked processes.
 *
 * @param signal The specific IRQ signal received.
 */
static void
_kernelsim_handle_irq(IntercontrollerSig signal)
{
    switch (signal) {
        case INTERCONTROLLER_SIG_IRQ0:
        {
            DebugRet tick_ret = memory_tick();
            assert(tick_ret == DEBUG_RET_SUCCESS);
            (void)tick_ret;

            // If a child is running, preempt it (Time-slice expired)
            if (curr_child != DEBUG_RET_EMPTY_QUEUE &&
                children[curr_child].state == PCB_STATE_RUNNING) {
                kill(children[curr_child].pid, SIGSTOP);
                _kernelsim_save_ctx();
                children[curr_child].state = PCB_STATE_READY;
                DebugRet qret = queue_put(&children_ready, curr_child);
                assert(qret == DEBUG_RET_SUCCESS);
                (void)qret;
            }

            // Schedule the next ready child
            curr_child = queue_get(&children_ready);

            if (curr_child != DEBUG_RET_EMPTY_QUEUE) {
                children[curr_child].state = PCB_STATE_RUNNING;
                kill(children[curr_child].pid, SIGCONT);
            }

            break;
        }

        // READ Operation Concluded
        case INTERCONTROLLER_SIG_IRQ1:
        {
            int child_to_move = queue_get(&children_recv);

            if (child_to_move != DEBUG_RET_EMPTY_QUEUE) {
                int partner_pc = queue_get(children[BROTHER_IDX(child_to_move)].brother);
                if (partner_pc == DEBUG_RET_EMPTY_QUEUE) partner_pc = 0; // NO_WAIT

                // Unblock the native read() in the child application
                if (write(children[child_to_move].child.to[WRITE],
                          &partner_pc,
                          sizeof(partner_pc)) == -1) {
                    perror("[IRQ1] Pipe Write Error");
                }

                children[child_to_move].state = PCB_STATE_READY;
                DebugRet qret = queue_put(&children_ready, child_to_move);
                assert(qret == DEBUG_RET_SUCCESS);
                (void)qret;
            }

            break;
        }

        // WRITE Operation Concluded
        case INTERCONTROLLER_SIG_IRQ2:
        {
            int child_to_move = queue_get(&children_send);

            if (child_to_move != DEBUG_RET_EMPTY_QUEUE) {
                // Deposit data into the internal brother queue (drop oldest if full)
                int sender_pc = (*shared_context[child_to_move]).pc;
                if (queue_put(children[child_to_move].brother, sender_pc) == DEBUG_RET_FULL_QUEUE) {
                    (void)queue_get(children[child_to_move].brother);
                    DebugRet bret = queue_put(children[child_to_move].brother, sender_pc);
                    assert(bret == DEBUG_RET_SUCCESS);
                    (void)bret;
                }

                children[child_to_move].state = PCB_STATE_READY;
                DebugRet qret = queue_put(&children_ready, child_to_move);
                assert(qret == DEBUG_RET_SUCCESS);
                (void)qret;
            }

            break;
        }

        // SWAP Operation Concluded
        case INTERCONTROLLER_SIG_IRQ3:
        {
            int child_to_move = memory_swap_signal();

            if (child_to_move != DEBUG_RET_EMPTY_QUEUE) {
                uint8_t ack = 1;
                if (write(children[child_to_move].child.to[WRITE], &ack, sizeof(ack)) == -1) {
                    perror("[IRQ3] Swap ACK Write Error");
                }

                children[child_to_move].state = PCB_STATE_READY;
                DebugRet qret = queue_put(&children_ready, child_to_move);
                assert(qret == DEBUG_RET_SUCCESS);
                (void)qret;
            }

            break;
        }

        case INTERCONTROLLER_SIG_ERROR: exit(10);

        default: puts("[Undefined Intercontroller Signal]");
    }
}

/**
 * @brief Handles system call requests from the currently running application.
 *
 * Suspends the requesting process and updates its state and wait queues.
 * On blocking syscalls or process completion, sets the CPU to IDLE until
 * the next IRQ0 interrupt so every process receives an equal time-slice.
 *
 * @param op The encoded syscall byte sent by the child process.
 */
static void
_kernelsim_handle_syscall(uint8_t op)
{
    if (op != CHILD_DONE) {
        kill(children[curr_child].pid, SIGSTOP);
    }
    _kernelsim_save_ctx();

    switch (op) {
        case CHILD_WRITE:
        {
            DebugRet qret = queue_put(&children_send, curr_child);
            assert(qret == DEBUG_RET_SUCCESS);
            (void)qret;
            children[curr_child].data.nwrite++;
            children[curr_child].state = PCB_STATE_WAIT_SEND;

            break;
        }

        case CHILD_READ:
        {
            DebugRet qret = queue_put(&children_recv, curr_child);
            assert(qret == DEBUG_RET_SUCCESS);
            (void)qret;
            children[curr_child].data.nread++;
            children[curr_child].state = PCB_STATE_WAIT_RECV;

            break;
        }

        case CHILD_DONE:
        {
            children[curr_child].state = PCB_STATE_DONE;
            children_done++;
            memory_cleanup_child(curr_child);

            // Ensure the exiting child is not stopped by a concurrent IRQ0, then reap it
            kill(children[curr_child].pid, SIGCONT);
            while (waitpid(children[curr_child].pid, NULL, 0) == -1 && errno == EINTR) {}

            break;
        }

        // Memory Operation
        default:
        {
            if (IS_MEM_SYSCALL(op)) {
                // Keep CPU if resolved immediately (HIT / MISS_FREE); go IDLE only on swap
                if (!_kernelsim_mem_op(op)) return;
            } else {
                fprintf(stderr, "[Undefined Child OP Signal: 0x%02X]\n", op);
                kill(children[curr_child].pid, SIGCONT);
                return;
            }

            break;
        }
    }

    // Leave CPU idle until the next IRQ0 to preserve equal time-slices
    curr_child = DEBUG_RET_EMPTY_QUEUE;
}

/**
 * @brief Suspends the entire simulation.
 */
static inline void
_kernelsim_pause(void)
{
    kill(controller.pid, SIGSTOP);
    if (curr_child != DEBUG_RET_EMPTY_QUEUE) kill(children[curr_child].pid, SIGSTOP);
}

/**
 * @brief Resumes the entire simulation.
 */
static inline void
_kernelsim_resume(void)
{
    kill(controller.pid, SIGCONT);
    if (curr_child != DEBUG_RET_EMPTY_QUEUE) {
        children[curr_child].state = PCB_STATE_RUNNING;
        kill(children[curr_child].pid, SIGCONT);
    }
}

/**
 * @brief Forks and executes all simulated application processes.
 *
 * Configures pipes, cleans up inherited file descriptors, isolates the child
 * processes into separate Process Groups, and waits until all children suspend
 * at their initial raise(SIGSTOP).
 *
 * @return DEBUG_RET_SUCCESS on success. Exits on failure.
 */
static DebugRet
_kernelsim_exec_child(void)
{
    fflush(stdout);

    for (int i = 0; i < NUM_CHILDREN; i++) {
        pid_t pid = fork();

        if (pid > 0) {
            // Set PCB Struct for Kernel reference
            children[i].brother          = brother_pipes[i];
            children[i].pid              = pid;
            children[i].state            = PCB_STATE_READY;
            children[i].data.nread       = 0;
            children[i].data.nwrite      = 0;
            children[i].data.nswap_dirty = 0;
            children[i].data.page_faults = 0;
            children[i].data.last_mem    = -1;
            children[i].ctx.n            = 0;
            children[i].ctx.pc           = 0;

            // Close Child Unused Pipe Ends
            close(children[i].child.to[READ]);
            close(children[i].child.from[WRITE]);

            // Add to Ready Queue
            DebugRet qret = queue_put(&children_ready, i);
            assert(qret == DEBUG_RET_SUCCESS);
            (void)qret;
        } else if (pid == 0) {
            setpgid(0, 0); // Isolate from signals CTRL-Z and CTRL-C from terminal

            // Close Unused Pipe Ends
            close(children[i].child.to[WRITE]);
            close(children[i].child.from[READ]);

            // Close Brother Pipe Ends inherited from previous loop iterations
            for (int j = 0; j < i; j++) {
                close(children[j].child.to[READ]);
                close(children[j].child.from[WRITE]);
            }

            char read_fd_str[16], write_fd_str[16], shm_str[16], id_str[16];
            snprintf(read_fd_str,  sizeof(read_fd_str),  "%d", children[i].child.to[READ]);
            snprintf(write_fd_str, sizeof(write_fd_str), "%d", children[i].child.from[WRITE]);
            snprintf(shm_str,      sizeof(shm_str),      "%d", shmids[i]);
            snprintf(id_str,       sizeof(id_str),       "%d", i);

            execl(CHILD_BIN, "child", read_fd_str, write_fd_str, shm_str, id_str, (char *)NULL);
            perror("[EXEC ERROR] Child");
            exit(DEBUG_RET_EXEC_ERROR);
        } else {
            printf("[PID %d] Child %d Fork Error!\n", (int)pid, i);
            exit(DEBUG_RET_FORK_ERROR);
        }
    }

    // Wait until every child finishes startup prints and reaches raise(SIGSTOP)
    for (int i = 0; i < NUM_CHILDREN; i++) {
        _kernelsim_wait_stopped(children[i].pid);
    }

    return DEBUG_RET_SUCCESS;
}

/**
 * @brief Forks and executes the Intercontroller process.
 *
 * Redirects its STDIN and STDOUT to the kernel pipes and waits until the
 * controller reaches its initial raise(SIGSTOP).
 *
 * @return DEBUG_RET_SUCCESS on success. Exits on failure.
 */
static DebugRet
_kernelsim_exec_controller(void)
{
    fflush(stdout);
    pid_t pid = fork();

    if (pid > 0) {
        controller.pid = pid;

        // Close Unused Pipe Ends
        close(controller.child.to[READ]);
        close(controller.child.from[WRITE]);

        _kernelsim_wait_stopped(controller.pid);
    } else if (pid == 0) {
        setpgid(0, 0); // Isolate from signals CTRL-Z and CTRL-C from terminal

        // Redirects the Pipes to STDIN and STDOUT
        dup2(controller.child.to[READ], STDIN_FILENO);
        dup2(controller.child.from[WRITE], STDOUT_FILENO);

        // Close Unused Pipe Ends
        close(controller.child.to[WRITE]);
        close(controller.child.from[READ]);

        execl(CONTROLLER_BIN, "controller", (char *)NULL);

        perror("[Intercontroller] Exec Failed!");
        exit(DEBUG_RET_EXEC_ERROR);
    } else {
        printf("[PID %d] Controller Fork Error!\n", (int)getpid());
        exit(DEBUG_RET_FORK_ERROR);
    }

    return DEBUG_RET_SUCCESS;
}

/**
 * @brief The main event loop engine utilizing poll().
 *
 * Listens for incoming signals from the Intercontroller (IRQ) and system call
 * requests from the currently active application process (if not idle).
 */
static void
_kernelsim_engine(void)
{
    #define POLL_SIZE   (NUM_CHILDREN + 1) // Children + Intercontroller
    #define POLL_IC_IDX (POLL_SIZE - 1)    // Intercontroller Index

    struct pollfd fds[POLL_SIZE];

    // Intercontroller
    fds[POLL_IC_IDX].fd = controller.child.from[READ];
    fds[POLL_IC_IDX].events = POLLIN;

    // Children (ignore DONE descriptors with fd = -1 to prevent POLLHUP busy-spinning)
    for (int i = 0; i < NUM_CHILDREN; i++) {
        fds[i].fd = (children[i].state == PCB_STATE_DONE) ? -1 : children[i].child.from[READ];
        fds[i].events = POLLIN;
    }

    int activity = poll(fds, POLL_SIZE, -1);

    if (activity < 0) {
        if (errno == EINTR) return; // Ignores the CTRL-Z Signal
        perror("[POLL ERROR]");
        exit(3);
    }

    // Intercontroller Signal Processing
    if (fds[POLL_IC_IDX].revents & POLLIN) {
        IntercontrollerSig signal;
        int bytes_read = read(fds[POLL_IC_IDX].fd, &signal, sizeof(IntercontrollerSig));

        if (bytes_read > 0) {
#ifndef BENCHMARK
            printf("[INTERCONTROLLER] IRQ%d\n", (int)signal);
#endif
            _kernelsim_handle_irq(signal);
        } else if (bytes_read == 0) {
            puts("[INTERCONTROLLER] Closed Pipe!");
        }
    }

    /**
     * Children Signal Processing
     * Validates curr_child to prevent negative index access when CPU is idle (-702)
     */
    if (curr_child != DEBUG_RET_EMPTY_QUEUE && (fds[curr_child].revents & POLLIN)) {
        uint8_t op;
        int bytes_read = read(fds[curr_child].fd, &op, sizeof(uint8_t));

        if (bytes_read > 0) {
            // Only accept syscalls if the process is genuinely running
            if (children[curr_child].state == PCB_STATE_RUNNING) {
#ifndef BENCHMARK
                if (IS_MEM_SYSCALL(op)) {
                    printf("[Child %d] Memory Access: Page %d (%c)\n",
                        curr_child,
                        GET_CHILD_PAGE(op),
                        IS_CHILD_WRITE(op) ? 'W' : 'R'
                    );
                } else {
                    const char *op_name = (op == CHILD_READ)  ? "RECV" :
                                          (op == CHILD_WRITE) ? "SEND" :
                                          (op == CHILD_DONE)  ? "DONE" : "UNKNOWN";
                    printf("[Child %d] Syscall: %s\n", curr_child, op_name);
                }
#endif
                _kernelsim_handle_syscall(op);
            }
        } else if (bytes_read == 0) {
#ifndef BENCHMARK
            printf("[SIGNAL | P%d] Closed Pipe.\n", curr_child);
#endif
        }
    }

    #undef POLL_SIZE
    #undef POLL_IC_IDX
}

/**
 * @brief Closes all kernel pipes, reaps finished children, and removes shared memory.
 */
static inline void
_kernelsim_cleanup(void)
{
    kill(controller.pid, SIGSTOP); // Stops Intercontroller

    // Close all Kernel Pipes
    for (int i = 0; i < NUM_CHILDREN; i++) {
        close(children[i].child.to[WRITE]);
        close(children[i].child.from[READ]);
    }
    close(controller.child.to[WRITE]);
    close(controller.child.from[READ]);

    // Destroy Shared Memories
    for (int i = 0; i < NUM_CHILDREN; i++) {
        shmdt(shared_context[i]);
        shmctl(shmids[i], IPC_RMID, NULL);
    }

#ifndef BENCHMARK
    puts("\n[All Children Processes Have Finished]");
    puts("[All Pipes Successfully Closed]");
    puts("[Shared Memory Segments Detached and Removed]");
    puts("[System Idle and Intercontroller Stopped]");
    puts("\n[Press CTRL-Z to view final states]");
    puts("[Press CTRL-C to safely terminate the system]");
#endif
}

/**
 * @brief Bootstraps the entire kernel simulation environment.
 *
 * Registers signal handlers, allocates memory, builds IPC mechanisms,
 * and spawns all necessary external processes.
 */
void
kernelsim_init(void)
{
    // Set Handlers
    if (signal(SIGTSTP, _handle_sig) == SIG_ERR) {
        perror("[Error Registering CTRL-Z Signal Handler]");
        exit(1);
    }

    if (signal(SIGINT, _handle_sig) == SIG_ERR) {
        perror("[Error Registering CTRL-C Signal Handler]");
        exit(1);
    }

    // Allocate Shared Memories
    _kernelsim_alloc_shm();

    // Build Pipes
    _kernelsim_build_child_pipes();
    _kernelsim_build_controller_pipes();

    // Create Processes (blocks until all reach raise(SIGSTOP))
    _kernelsim_exec_child();
    _kernelsim_exec_controller();
}

/**
 * @brief Starts the simulation and enters the infinite operational loop.
 *
 * Awakens the initially suspended processes (Controller and first Child)
 * and handles the debug visualizer context triggers.
 */
void
kernelsim_start(void)
{
    curr_child = queue_get(&children_ready);
#ifndef BENCHMARK
    printf("[Starting Child: %d]\n", curr_child);
#endif

    _kernelsim_resume();
    running = true;

    while (true) {
        // Checks CTRL-Z Signal
        if (context_triggered) {
            if (children_done == NUM_CHILDREN) {
                _kernelsim_state();
            } else {
#if DEBUG
                if (running) {
                    _kernelsim_pause();
                    puts("[Kernel Simulation Paused]");
                    running = false;

                    _kernelsim_state();
                    puts("[Press CTRL-Z Again to Resume Simulation]");
                } else {
                    puts("[Resuming Kernel Simulation...]");
                    running = true;
                    _kernelsim_resume();
                }
#else
                _kernelsim_state();
#endif
            }

            context_triggered = 0;
        }

        if (children_done != NUM_CHILDREN) {
            _kernelsim_engine();
        } else {
            // All Children Are Done
            static bool cleaned_up = false;

            if (!cleaned_up) {
                _kernelsim_cleanup();
                cleaned_up = true;
            }

#ifdef BENCHMARK
            _kernelsim_state();
            fflush(stdout);
            kill(controller.pid, SIGKILL);
            while (waitpid(controller.pid, NULL, 0) == -1 && errno == EINTR) {}
            exit(EXIT_SUCCESS);
#else
            // Sleeps until receives a signal
            pause();
#endif
        }
    }
}

#undef WRITE
#undef READ
