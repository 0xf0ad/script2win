/* Runs a helper program (esptool) and captures what it prints. */
#include "process.h"

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Unlike QEMU, helpers keep our environment: PATH, Python settings. */
extern char **environ;

int s2w_run_command(const char *const argv[], char *output, size_t output_size) {
    posix_spawn_file_actions_t actions;
    char buf[4096];
    size_t used = 0;
    pid_t pid = -1;
    int status = 0;
    int fds[2];
    int rc;

    if (output_size > 0)    output[0] = '\0';
    if (argv == NULL || argv[0] == NULL || pipe2(fds, O_CLOEXEC) != 0) {
        snprintf(output, output_size, "cannot run command");
        return -1;
    }

    /* stdout and stderr both go into the one pipe. */
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDERR_FILENO);
    rc = posix_spawnp(&pid, argv[0], &actions, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        snprintf(output, output_size, "cannot start %s: %s", argv[0], strerror(rc));
        return -1;
    }

    /* Read to the end even when `output` is full, so the child never blocks. */
    for (;;) {
        ssize_t n = read(fds[0], buf, sizeof buf);

        if (n > 0) {
            size_t room = output_size > used + 1 ? output_size - used - 1 : 0;
            size_t keep = (size_t)n < room ? (size_t)n : room;

            memcpy(output + used, buf, keep);
            used += keep;
        } else if (n == 0 || errno != EINTR) {
            break;
        }
    }
    close(fds[0]);
    if (output_size > 0) {
        output[used] = '\0';
    }

    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128; /* 128: killed by a signal */
}
