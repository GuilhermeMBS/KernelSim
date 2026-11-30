
/**
 * @file test_child.c
 * @brief Unit tests for the application process (child).
 */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/shm.h>
#include <unistd.h>
#include <time.h>

#include "process/child.h"

#define CHILD_PATH "./bin/child"
#define TEST_TIMEOUT 10

static int create_shm(void)
{
    int shmid = shmget(IPC_PRIVATE, sizeof(child_data_t),
                       IPC_CREAT | 0666);
    assert(shmid >= 0);
    return shmid;
}

static child_data_t *attach_shm(int shmid)
{
    child_data_t *mem = shmat(shmid, NULL, 0);
    assert(mem != (void *)-1);

    memset(mem, 0, sizeof(child_data_t));
    return mem;
}

static void detach_shm(int shmid, child_data_t *mem)
{
    shmdt(mem);
    shmctl(shmid, IPC_RMID, NULL);
}

static pid_t start_child(int pipe_args[2], int shmid)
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

        execl(CHILD_PATH, CHILD_PATH, pipe1, pipe2, shm, NULL);

        perror("execl");
        _exit(EXIT_FAILURE);
    }

    return pid;
}

static void stop_child(pid_t pid)
{
    if (pid <= 0)
        return;

    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

/**
 * @brief Waits until the child stops itself with SIGSTOP.
 */
static void wait_child_stopped(pid_t pid)
{
    int status;

    pid_t result = waitpid(pid, &status, WUNTRACED);

    assert(result == pid);
    assert(WIFSTOPPED(status));
    assert(WSTOPSIG(status) == SIGSTOP);
}

/**
 * @brief Reads one operation byte with a timeout.
 */
static int read_opcode(int fd, uint8_t *opcode)
{
    fd_set readfds;
    struct timeval timeout;

    FD_ZERO(&readfds);
    FD_SET(fd, &readfds);

    timeout.tv_sec = TEST_TIMEOUT;
    timeout.tv_usec = 0;

    int result = select(fd + 1, &readfds, NULL, NULL, &timeout);

    if (result <= 0)
        return -1;

    ssize_t n;

    do {
        n = read(fd, opcode, sizeof(*opcode));
    } while (n < 0 && errno == EINTR);

    return n == sizeof(*opcode) ? 0 : -1;
}

/**
 * @brief Sends a mock memory acknowledgement.
 */
static void mock_memory_ack(int fd)
{
    uint8_t ack = 0;
    assert(write(fd, &ack, sizeof(ack)) == sizeof(ack));
}

/**
 * @brief Sends a mock IPC response.
 */
static void mock_ipc_response(int fd, int n)
{
    assert(write(fd, &n, sizeof(n)) == sizeof(n));
}

/**
 * @brief Waits for a specific IPC operation.
 *
 * Memory operations are acknowledged automatically.
 */
static int wait_for_ipc(int read_fd, int write_fd,
                        uint8_t expected_opcode)
{
    uint8_t opcode;

    while (1) {
        if (read_opcode(read_fd, &opcode) < 0)
            return -1;

        /*
         * Memory requests must be handled before IPC checks.
         * Memory operations may also contain READ/WRITE bits.
         */
        if (IS_MEM_SYSCALL(opcode)) {
            mock_memory_ack(write_fd);
            continue;
        }

        if (opcode == expected_opcode)
            return 0;

        if (opcode == CHILD_READ) {
            /*
             * Respond to unexpected reads to avoid blocking
             * the child process.
             */
            mock_ipc_response(write_fd, 0);
        }
    }
}

/**
 * @brief Tests that the child initially stops itself.
 */
static void test_starts_stopped(void)
{
    printf("\ttest_starts_stopped... ");

    int pipe_fd[2];
    assert(pipe(pipe_fd) == 0);

    int shmid = create_shm();
    child_data_t *values = attach_shm(shmid);

    pid_t pid = start_child(pipe_fd, shmid);

    wait_child_stopped(pid);

    assert(values->pc == 0);
    assert(values->n == 0);

    stop_child(pid);

    close(pipe_fd[0]);
    close(pipe_fd[1]);

    detach_shm(shmid, values);

    printf("PASS\n");
}

/**
 * @brief Tests the emission of the WRITE system call.
 */
static void test_child_syscall_write(void)
{
    printf("\ttest_child_syscall_write... ");

    int c2p[2];
    int p2c[2];

    assert(pipe(c2p) == 0);
    assert(pipe(p2c) == 0);

    int shmid = create_shm();
    child_data_t *values = attach_shm(shmid);

    int pipe_args[] = { p2c[0], c2p[1] };

    pid_t pid = start_child(pipe_args, shmid);

    close(p2c[0]);
    close(c2p[1]);

    wait_child_stopped(pid);

    assert(kill(pid, SIGCONT) == 0);

    int result = wait_for_ipc(c2p[0], p2c[1], CHILD_WRITE);

    assert(result == 0);
    assert(values->pc > 0);

    stop_child(pid);

    close(c2p[0]);
    close(p2c[1]);

    detach_shm(shmid, values);

    printf("PASS\n");
}

/**
 * @brief Tests the emission of the READ system call
 *        and verifies that the response is stored in shared memory.
 */
static void test_child_syscall_read(void)
{
    printf("\ttest_child_syscall_read... ");

    int c2p[2];
    int p2c[2];

    assert(pipe(c2p) == 0);
    assert(pipe(p2c) == 0);

    int shmid = create_shm();
    child_data_t *values = attach_shm(shmid);

    int pipe_args[] = { p2c[0], c2p[1] };

    pid_t pid = start_child(pipe_args, shmid);

    close(p2c[0]);
    close(c2p[1]);

    wait_child_stopped(pid);

    assert(kill(pid, SIGCONT) == 0);

    uint8_t opcode;

    /*
     * Wait for a genuine IPC READ request.
     * Automatically acknowledge memory operations.
     */
    while (1) {
        assert(read_opcode(c2p[0], &opcode) == 0);

        if (IS_MEM_SYSCALL(opcode)) {
            mock_memory_ack(p2c[1]);
            continue;
        }

        if (opcode == CHILD_READ)
            break;

        if (opcode == CHILD_WRITE) {
            continue;
        }
    }

    /*
     * KernelSim mock response.
     */
    const int expected_n = 42;

    mock_ipc_response(p2c[1], expected_n);

    /*
     * Wait until the child processes the response.
     * The shared memory value is updated after the read.
     */
    time_t start = time(NULL);

    while (values->n != expected_n) {
        assert(time(NULL) - start < TEST_TIMEOUT);
        struct timespec ts = {
            .tv_sec = 0,
            .tv_nsec = 1000000L
        };

        nanosleep(&ts, NULL);
    }

    assert(values->n == expected_n);

    stop_child(pid);

    close(c2p[0]);
    close(p2c[1]);

    detach_shm(shmid, values);

    printf("PASS\n");
}

int main(void)
{
    printf("Running child tests...\n\n");

    test_starts_stopped();
    test_child_syscall_write();
    test_child_syscall_read();

    printf("\nAll child tests passed.\n");

    return 0;
}
