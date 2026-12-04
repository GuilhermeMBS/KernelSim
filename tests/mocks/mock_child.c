/**
 * @file test_child.c
 * @brief Integration tests for the simulated application process (child).
 *
 * Validates startup self-suspension (SIGSTOP), shared memory initialization,
 * 1-byte encoded WRITE/READ IPC syscalls, and blocking memory ACK handshakes.
 */

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/shm.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "process/child.h"

#define CHILD_PATH   "./bin/child"
#define TEST_TIMEOUT 30

static int
create_shm(void)
{
    int shmid = shmget(IPC_PRIVATE, sizeof(child_data_t), IPC_CREAT | 0666);
    assert(shmid >= 0);
    return shmid;
}

static child_data_t *
attach_shm(int shmid)
{
    child_data_t *mem = (child_data_t *)shmat(shmid, NULL, 0);
    assert(mem != (void *)-1);

    memset(mem, 0, sizeof(child_data_t));
    return mem;
}

static void
detach_shm(int shmid, child_data_t *mem)
{
    shmdt(mem);
    shmctl(shmid, IPC_RMID, NULL);
}

static pid_t
start_child(int pipe_args[2], int shmid)
{
    pid_t pid = fork();
    assert(pid >= 0);

    if (pid == 0) {
        char pipe1[16];
        char pipe2[16];
        char shm[16];

        snprintf(pipe1, sizeof(pipe1), "%d", pipe_args[0]);
        snprintf(pipe2, sizeof(pipe2), "%d", pipe_args[1]);
        snprintf(shm, sizeof(shm), "%d", shmid);

        execl(CHILD_PATH, CHILD_PATH, pipe1, pipe2, shm, (char *)NULL);

        perror("execl");
        _exit(EXIT_FAILURE);
    }

    return pid;
}

static void
stop_child(pid_t pid)
{
    if (pid <= 0) {
        return;
    }

    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) == -1 && errno == EINTR) {}
}

/**
 * @brief Waits until the child stops itself with SIGSTOP.
 */
static void
wait_child_stopped(pid_t pid)
{
    int status = 0;
    pid_t result;

    do {
        result = waitpid(pid, &status, WUNTRACED);
    } while (result == -1 && errno == EINTR);

    assert(result == pid);
    assert(WIFSTOPPED(status));
    assert(WSTOPSIG(status) == SIGSTOP);
}

/**
 * @brief Reads one encoded syscall byte from the child pipe within TEST_TIMEOUT.
 */
static int
read_opcode(int fd, uint8_t *opcode)
{
    fd_set readfds;
    struct timeval timeout;
    int result;

    do {
        FD_ZERO(&readfds);
        FD_SET(fd, &readfds);

        timeout.tv_sec  = TEST_TIMEOUT;
        timeout.tv_usec = 0;

        result = select(fd + 1, &readfds, NULL, NULL, &timeout);
    } while (result < 0 && errno == EINTR);

    if (result <= 0) {
        return -1;
    }

    ssize_t n;
    do {
        n = read(fd, opcode, sizeof(*opcode));
    } while (n < 0 && errno == EINTR);

    return (n == (ssize_t)sizeof(*opcode)) ? 0 : -1;
}

/**
 * @brief Sends a 1-byte mock memory acknowledgement to unblock the child.
 */
static int
mock_memory_ack(int fd)
{
    uint8_t ack = 1U;
    return (write(fd, &ack, sizeof(ack)) == (ssize_t)sizeof(ack)) ? 0 : -1;
}

/**
 * @brief Sends a mock IPC read response (partner PC) to unblock the child.
 */
static int
mock_ipc_response(int fd, int n)
{
    return (write(fd, &n, sizeof(n)) == (ssize_t)sizeof(n)) ? 0 : -1;
}

/**
 * @brief Waits for a specific IPC opcode while transparently acknowledging
 *        memory accesses and unrelated blocking reads.
 */
static int
wait_for_ipc(int read_fd, int write_fd, uint8_t expected_opcode)
{
    uint8_t opcode = 0U;

    while (true) {
        if (read_opcode(read_fd, &opcode) < 0) {
            return -1;
        }

        // Memory requests share READ/WRITE bits and must be handled first
        if (IS_MEM_SYSCALL(opcode)) {
            if (mock_memory_ack(write_fd) < 0) {
                return -1;
            }
            continue;
        }

        if (opcode == expected_opcode) {
            return 0;
        }

        if (opcode == CHILD_READ) {
            if (mock_ipc_response(write_fd, 0) < 0) {
                return -1;
            }
        }
    }
}

/**
 * @brief Tests that the child self-suspends on startup with zeroed SHM context.
 */
static void
test_starts_stopped(void)
{
    printf("\ttest_starts_stopped... ");

    int pipe_fd[2];
    assert(pipe(pipe_fd) == 0);

    int shmid = create_shm();
    child_data_t *values = attach_shm(shmid);

    pid_t pid = start_child(pipe_fd, shmid);
    wait_child_stopped(pid);

    int initial_pc = values->pc;
    int initial_n  = values->n;

    stop_child(pid);
    close(pipe_fd[0]);
    close(pipe_fd[1]);
    detach_shm(shmid, values);

    assert(initial_pc == 0);
    assert(initial_n == 0);

    printf("PASS\n");
}

/**
 * @brief Tests emission of the CHILD_WRITE IPC syscall.
 */
static void
test_child_syscall_write(void)
{
    printf("\ttest_child_syscall_write... ");

    int c2p[2];
    int p2c[2];
    assert(pipe(c2p) == 0);
    assert(pipe(p2c) == 0);

    int shmid = create_shm();
    child_data_t *values = attach_shm(shmid);

    int pipe_args[2] = { p2c[0], c2p[1] };
    pid_t pid = start_child(pipe_args, shmid);

    close(p2c[0]);
    close(c2p[1]);

    wait_child_stopped(pid);
    assert(kill(pid, SIGCONT) == 0);

    int result   = wait_for_ipc(c2p[0], p2c[1], CHILD_WRITE);
    int final_pc = values->pc;

    stop_child(pid);
    close(c2p[0]);
    close(p2c[1]);
    detach_shm(shmid, values);

    assert(result == 0);
    assert(final_pc > 0);

    printf("PASS\n");
}

/**
 * @brief Tests emission of CHILD_READ and verifies the response updates SHM.
 */
static void
test_child_syscall_read(void)
{
    printf("\ttest_child_syscall_read... ");

    int c2p[2];
    int p2c[2];
    assert(pipe(c2p) == 0);
    assert(pipe(p2c) == 0);

    int shmid = create_shm();
    child_data_t *values = attach_shm(shmid);

    int pipe_args[2] = { p2c[0], c2p[1] };
    pid_t pid = start_child(pipe_args, shmid);

    close(p2c[0]);
    close(c2p[1]);

    wait_child_stopped(pid);
    assert(kill(pid, SIGCONT) == 0);

    const int expected_n = 42;
    int read_result = wait_for_ipc(c2p[0], p2c[1], CHILD_READ);
    int resp_result = (read_result == 0) ? mock_ipc_response(p2c[1], expected_n) : -1;

    if (resp_result == 0) {
        time_t start = time(NULL);
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000L };

        while (values->n != expected_n && (time(NULL) - start) < TEST_TIMEOUT) {
            nanosleep(&ts, NULL);
        }
    }

    int final_n = values->n;

    stop_child(pid);
    close(c2p[0]);
    close(p2c[1]);
    detach_shm(shmid, values);

    assert(read_result == 0);
    assert(resp_result == 0);
    assert(final_n == expected_n);

    printf("PASS\n");
}

int
main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("Running child tests...\n\n");

    test_starts_stopped();
    test_child_syscall_write();
    test_child_syscall_read();

    printf("\nAll child tests passed.\n");

    return 0;
}
