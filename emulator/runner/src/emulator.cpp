/*
 * Host side of the lockstep emulator (API in s2w/emu/emulator.h).
 *
 * s2w_emu_open() starts the patched QEMU with a control socket on fd 3. QEMU
 * stops before the first instruction and sends report 0. Each s2w_emu_run()
 * then sends a grant (tick count + UART1 bytes) and reads back a report
 * (counters + guest output). The wire format, hw/misc/s2w_arena_wire.h, is
 * shared with the QEMU side (emulator/qemu/overlay/hw/misc/esp_arena.c).
 */
#include "s2w/emu/emulator.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <vector>

#include "hw/misc/s2w_arena_wire.h"
#include "process.h"

#define GUEST_CONTROL_FD 3              /* where QEMU finds the control socket */
#define STDERR_KEEP 8192                /* QEMU stderr kept for error messages */
#define ERROR_MAX (STDERR_KEEP + 1024)  /* our message plus that stderr */

/* The public limits must match what the QEMU side enforces. */
static_assert(S2W_EMU_MAX_INPUT == S2W_MAX_RX, "input limit");
static_assert(S2W_EMU_UART1_MAX == S2W_MAX_UART1_TX, "UART1 limit");
static_assert(S2W_EMU_CONSOLE_MAX == S2W_MAX_UART0_TX, "console limit");
static_assert(S2W_EMU_MAX_TICKS == S2W_MAX_TICKS, "tick limit");

/* One emulated chip: a QEMU process and its private files. */
struct S2wEmu {
    char work[PATH_MAX];      /* private temporary directory: flash.bin, efuse.bin */
    std::vector<char *> argv; /* QEMU command line, built once, NULL-terminated */
    int host_timeout_ms;      /* see S2wEmuConfig */
    bool sandboxed;           /* argv starts with bwrap */
    pid_t pid;   /* the process started (bwrap or QEMU), or -1 */
    int control; /* socket to QEMU, or -1 */
    int errors;  /* read end of QEMU's stderr, or -1 */
    bool started; /* a grant was sent and its report not yet read */
    char stderr_tail[STDERR_KEEP + 1]; /* last bytes QEMU wrote to stderr */
    size_t stderr_len;
    char error[ERROR_MAX];    /* message for s2w_emu_error() */
};

/* ---- small helpers ----------------------------------------------------- */

/* Host monotonic time in ms, for the watchdog only; never guest time. */
static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int set_error(S2wEmu *emu, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Records an error message; returns S2W_EMU_FAILED for convenience. */
static int set_error(S2wEmu *emu, const char *fmt, ...){
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(emu->error, sizeof emu->error, fmt, ap);
    va_end(ap);
    return S2W_EMU_FAILED;
}

/* Running out of memory aborts, as std::vector does without exceptions. */
static void add_arg(S2wEmu *emu, const char *arg) {
    char *copy = strdup(arg);
    if (copy == NULL) {
        abort();
    }
    emu->argv.push_back(copy);
}

/* Adds each argument up to the terminating NULL. */
static void add_args(S2wEmu *emu, const char *first, ...) __attribute__((sentinel));

static void add_args(S2wEmu *emu, const char *first, ...) {
    va_list ap;
    va_start(ap, first);
    for (const char *arg = first; arg != NULL; arg = va_arg(ap, const char *)) {
        add_arg(emu, arg);
    }
    va_end(ap);
}

/* Adds one printf-formatted argument. */
static void add_argf(S2wEmu *emu, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void add_argf(S2wEmu *emu, const char *fmt, ...) {
    char *arg = NULL;
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vasprintf(&arg, fmt, ap);
    va_end(ap);
    if (n < 0) {
        abort();
    }
    emu->argv.push_back(arg);
}

/* Copies a file byte for byte; false on any error. */
static bool copy_file(const char *from, const char *to) {
    char buf[65536];
    size_t n;
    bool ok = true;
    FILE *in = fopen(from, "rb");
    FILE *out;

    if (!in)    return false;

    out = fopen(to, "wb");
    if (out == NULL) {
        fclose(in);
        return false;
    }
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    if (ferror(in)) {
        ok = false;
    }
    fclose(in);
    if (fclose(out) != 0) {
        ok = false;
    }
    return ok;
}

/* eFuse contents ESP-IDF uses for QEMU: all zero except chip revision v0.3. */
static bool write_default_efuse(const char *path) {
    unsigned char efuse[1024];
    FILE *f = fopen(path, "wb");
    bool ok;

    if (f == NULL) {
        return false;
    }
    memset(efuse, 0, sizeof efuse);
    efuse[38] = 0x0c;
    ok = fwrite(efuse, 1, sizeof efuse, f) == sizeof efuse;
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

/* ---- QEMU's stderr ----------------------------------------------------- */

/* Keeps the last STDERR_KEEP bytes QEMU wrote, for error messages. */
static void keep_stderr(S2wEmu *emu, const char *data, size_t len) {
    if (len >= STDERR_KEEP) {
        data += len - STDERR_KEEP;
        len = STDERR_KEEP;
        emu->stderr_len = 0;
    } else if (emu->stderr_len + len > STDERR_KEEP) {
        size_t drop = emu->stderr_len + len - STDERR_KEEP;

        memmove(emu->stderr_tail, emu->stderr_tail + drop, emu->stderr_len - drop);
        emu->stderr_len -= drop;
    }
    memcpy(emu->stderr_tail + emu->stderr_len, data, len);
    emu->stderr_len += len;
    emu->stderr_tail[emu->stderr_len] = '\0';
}

/* Reads whatever QEMU has written to stderr so far, without blocking. */
static void drain_stderr(S2wEmu *emu) {
    char buf[4096];

    while (emu->errors >= 0) {
        ssize_t n = read(emu->errors, buf, sizeof buf);

        if (n > 0) {
            keep_stderr(emu, buf, (size_t)n);
        } else if (n == 0) {
            close(emu->errors);
            emu->errors = -1;
        } else if (errno != EINTR) {
            break; /* EAGAIN: nothing more for now */
        }
    }
}

/* ---- process control --------------------------------------------------- */

/* Asks QEMU to quit, so it flushes the flash image; kills it if it will not. */
static void shutdown_qemu(S2wEmu *emu) {
    int64_t deadline;
    int status = 0;

    emu->started = false;
    if (emu->pid < 0) {
        return;
    }
    if (emu->control >= 0) {
        struct s2w_grant quit;

        memset(&quit, 0, sizeof quit);
        quit.magic = S2W_MAGIC_GRANT;
        quit.command = S2W_CMD_QUIT;
        (void)send(emu->control, &quit, sizeof quit, MSG_NOSIGNAL);
        close(emu->control);
        emu->control = -1;
    }
    deadline = now_ms() + 5000;
    for (;;) {
        pid_t done;

        drain_stderr(emu);
        done = waitpid(emu->pid, &status, WNOHANG);
        if (done == emu->pid || (done < 0 && errno != EINTR)) {
            break;
        }
        if (now_ms() >= deadline) {
            kill(emu->pid, SIGKILL);
            while (waitpid(emu->pid, &status, 0) < 0 && errno == EINTR) {
            }
            break;
        }
        usleep(1000);
    }
    if (emu->errors >= 0) {
        close(emu->errors);
        emu->errors = -1;
    }
    emu->pid = -1;
}

/*
 * Records `what` plus the process's last diagnostics, then stops QEMU. QEMU
 * runs someone else's firmware, so no control character in what it said gets
 * to the terminal.
 */
static int fail(S2wEmu *emu, const char *what) {
    bool sandbox_failed;

    drain_stderr(emu);
    for (size_t i = 0; i < emu->stderr_len; i++) {
        unsigned char c = (unsigned char)emu->stderr_tail[i];

        if ((c < 0x20 && c != '\n' && c != '\t') || c > 0x7e)
            emu->stderr_tail[i] = '?';
    }
    sandbox_failed = emu->sandboxed && strstr(emu->stderr_tail, "bwrap:") != NULL;
    snprintf(emu->error, sizeof emu->error, "%s%s%s%s", what,
             emu->stderr_len > 0 ? "\nstderr: " : "", emu->stderr_tail,
             sandbox_failed ? "\n(the bubblewrap sandbox failed; see README.md)" : "");
    shutdown_qemu(emu);
    return S2W_EMU_FAILED;
}

/*
 * Reads exactly `len` bytes from QEMU, failing at `deadline` (host time).
 * Drains stderr meanwhile, so QEMU never blocks on a full pipe.
 */
static int read_exact(S2wEmu *emu, void *dst, size_t len, int64_t deadline) {
    char *p = (char *)dst;

    while (len > 0) {
        int64_t left = deadline - now_ms();
        struct pollfd fds[2];
        int ready;

        if (left <= 0) {
            return fail(emu, "QEMU made no progress before the host watchdog expired");
        }
        fds[0].fd = emu->control;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = emu->errors; /* poll ignores -1 */
        fds[1].events = POLLIN;
        fds[1].revents = 0;
        ready = poll(fds, 2, left > INT_MAX ? INT_MAX : (int)left);
        if (ready < 0 && errno != EINTR) {
            return fail(emu, "poll failed");
        }
        if (ready <= 0) {
            continue;
        }
        if (fds[1].revents != 0) {
            drain_stderr(emu);
        }
        if (fds[0].revents != 0) {
            ssize_t n = recv(emu->control, p, len, 0);

            if (n > 0) {
                p += n;
                len -= (size_t)n;
            } else if (n == 0 || errno != EINTR) {
                /* Let the process finish writing its diagnostics. */
                struct pollfd e = {emu->errors, POLLIN, 0};

                if (emu->errors >= 0)
                    poll(&e, 1, 500);
                return fail(emu, "QEMU exited unexpectedly");
            }
        }
    }
    return S2W_EMU_OK;
}

/* Writes all of `src`. MSG_NOSIGNAL: a dead QEMU is an error, not SIGPIPE. */
static int write_exact(S2wEmu *emu, const void *src, size_t len) {
    const char *p = (const char *)src;

    while (len > 0) {
        ssize_t n = send(emu->control, p, len, MSG_NOSIGNAL);

        if (n > 0) {
            p += n;
            len -= (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return fail(emu, "cannot send to QEMU");
        }
    }
    return S2W_EMU_OK;
}

/*
 * Reads one report: the fixed header, then the UART1 bytes, then the console
 * bytes. The watchdog covers the whole report, i.e. the round's emulation.
 */
static int read_report(S2wEmu *emu, S2wRound *out)
{
    int64_t deadline = now_ms() + emu->host_timeout_ms;
    struct s2w_report r;

    if (read_exact(emu, &r, sizeof r, deadline) != S2W_EMU_OK) {
        return S2W_EMU_FAILED;
    }
    if (r.magic != S2W_MAGIC_REPORT || r.uart1_len > S2W_MAX_UART1_TX ||
        r.uart0_len > S2W_MAX_UART0_TX) {
        return fail(emu, "malformed report from QEMU");
    }
    out->number = r.round;
    out->vtime_ns = r.vtime_ns;
    out->ticks = r.ticks;
    out->instructions = r.instructions;
    out->total_instructions = r.total_instructions;
    out->guest_resets = r.guest_resets;
    out->ns_per_tick = r.ns_per_tick;
    out->uart1_dropped = r.uart1_dropped;
    out->console_dropped = r.uart0_dropped;
    out->uart1_len = r.uart1_len;
    out->console_len = r.uart0_len;
    if (read_exact(emu, out->uart1, r.uart1_len, deadline) != S2W_EMU_OK ||
        read_exact(emu, out->console, r.uart0_len, deadline) != S2W_EMU_OK) {
        return S2W_EMU_FAILED;
    }
    out->uart1[r.uart1_len] = '\0';
    out->console[r.uart0_len] = '\0';
    return S2W_EMU_OK;
}

/* Closes every descriptor from `first` up. Runs in the child after fork(). */
static void close_from(int first, int limit) {
#ifdef SYS_close_range
    if (syscall(SYS_close_range, (unsigned)first, ~0u, 0u) == 0)
        return; /* Linux 5.9 and later */
#endif
    for (int fd = first; fd < limit; fd++)
        close(fd);
}

/*
 * Starts emu->argv with: stdin and stdout on /dev/null, stderr into a pipe we
 * read, the control socket on fd 3, no other descriptors and no environment.
 * Uses fork() because posix_spawn() can only close the other descriptors on
 * glibc 2.34+. The child makes only async-signal-safe calls before exec.
 */
static int spawn(S2wEmu *emu) {
    static const char exec_failed[] = "s2w: cannot execute the emulator\n";
    char *empty_env[] = {NULL};
    long open_max = sysconf(_SC_OPEN_MAX); /* not safe to call after fork() */
    int fd_limit = open_max > 0 && open_max < INT_MAX ? (int)open_max : 65536;
    int sock[2];
    int err[2];
    int child_sock;
    int child_err;
    pid_t pid;

    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sock) != 0) {
        return set_error(emu, "socketpair failed: %s", strerror(errno));
    }
    if (pipe2(err, O_CLOEXEC) != 0) {
        close(sock[0]);
        close(sock[1]);
        return set_error(emu, "pipe failed: %s", strerror(errno));
    }
    /* Keep the child's ends clear of 0..3 so the dup2 calls cannot collide. */
    child_sock = fcntl(sock[1], F_DUPFD_CLOEXEC, 10);
    child_err = fcntl(err[1], F_DUPFD_CLOEXEC, 10);
    close(sock[1]);
    close(err[1]);
    if (child_sock < 0 || child_err < 0) {
        close(sock[0]);
        close(err[0]);
        if (child_sock >= 0) {
            close(child_sock);
        }
        if (child_err >= 0) {
            close(child_err);
        }
        return set_error(emu, "fcntl failed");
    }

    pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);

        if (devnull < 0 || dup2(devnull, STDIN_FILENO) < 0 || dup2(devnull, STDOUT_FILENO) < 0 ||
            dup2(child_err, STDERR_FILENO) < 0 || dup2(child_sock, GUEST_CONTROL_FD) < 0)
            _exit(127);
        close_from(GUEST_CONTROL_FD + 1, fd_limit);
        execve(emu->argv[0], emu->argv.data(), empty_env);
        /* Only reached if exec failed; the parent sees this on stderr. */
        if (write(STDERR_FILENO, exec_failed, sizeof exec_failed - 1) < 0) {
        }
        _exit(127);
    }
    if (pid < 0) {
        int fork_errno = errno;

        close(sock[0]);
        close(err[0]);
        close(child_sock);
        close(child_err);
        return set_error(emu, "fork failed: %s", strerror(fork_errno));
    }
    close(child_sock);
    close(child_err);
    emu->pid = pid;
    emu->control = sock[0];
    emu->errors = err[0];
    fcntl(emu->errors, F_SETFL, O_NONBLOCK);
    emu->stderr_len = 0;
    emu->stderr_tail[0] = '\0';
    return S2W_EMU_OK;
}

/* Starts QEMU and waits for report 0: the guest frozen before it starts. */
static int power_on(S2wEmu *emu) {
    S2wRound *ready;
    int rc = spawn(emu);

    if (rc != S2W_EMU_OK)   return rc;

    ready = (S2wRound *)malloc(sizeof *ready);
    if (ready == NULL)
        return fail(emu, "out of memory");

    rc = read_report(emu, ready);
    if (rc == S2W_EMU_OK && (ready->number != 0 || ready->total_instructions != 0))
        rc = fail(emu, "QEMU did not stop before the first instruction");

    free(ready);
    return rc;
}

/* ---- setup ------------------------------------------------------------- */

/*
 * Makes a system path visible in the sandbox, read-only. A symlink (such as
 * /lib -> usr/lib on merged-/usr systems) is recreated as a symlink.
 */
static void add_system_path(S2wEmu *emu, const char *path) {
    char target[PATH_MAX];
    ssize_t n = readlink(path, target, sizeof target - 1);

    if (n > 0) {
        target[n] = '\0';
        add_args(emu, "--symlink", target, path, NULL);
    } else {
        add_args(emu, "--ro-bind-try", path, path, NULL);
    }
}

/*
 * Copies `path` to `out` with every ',' doubled, as QEMU needs in an option's
 * value, so a comma in it cannot end the value; `out` must hold twice the
 * length of `path`, plus one.
 */
static void option_value(const char *path, char *out) {
    for (; *path != '\0'; path++) {
        if (*path == ',')
            *out++ = ',';
        *out++ = *path;
    }
    *out = '\0';
}

/* Builds the command line once: an optional bwrap prefix, then QEMU. */
static void build_command_line(S2wEmu *emu, const S2wEmuConfig *c,
                               const char *qemu, const char *rom_dir) {

    /*
     * What QEMU needs to load its shared libraries on any distribution: the
     * usual library directories, the dynamic linker's cache, and the Nix or
     * Guix store where those are used.
     */
    static const char *const system_paths[] = {
        "/usr", "/lib", "/lib32", "/lib64", "/etc/ld.so.cache", "/etc/ld.so.conf",
        "/etc/ld.so.conf.d", "/nix/store", "/gnu/store", NULL};
    char work[2 * PATH_MAX]; /* emu->work, as a -drive value */

    /*
     * bwrap: new namespaces (so no network), dies with us, empty environment,
     * and a filesystem holding only the paths bound below.
     */
    if (c->bwrap && c->bwrap[0]) {
        add_args(emu, c->bwrap, "--unshare-all", "--die-with-parent", "--new-session", "--clearenv", NULL);
        /* Fresh /proc, /dev and an empty /tmp first, so later binds may sit inside them. */
        add_args(emu, "--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp", NULL);
        for (int i = 0; system_paths[i] != NULL; i++)
            add_system_path(emu, system_paths[i]);

        add_args(emu, "--ro-bind-try", qemu, qemu, "--ro-bind-try", rom_dir, rom_dir, NULL);
        for (int i = 0; c->sandbox_ro != NULL && c->sandbox_ro[i] != NULL; i++)
            add_args(emu, "--ro-bind-try", c->sandbox_ro[i], c->sandbox_ro[i], NULL);

        add_args(emu, "--bind", emu->work, emu->work, NULL);
        for (int i = 0; c->sandbox_rw != NULL && c->sandbox_rw[i] != NULL; i++)
            add_args(emu, "--bind", c->sandbox_rw[i], c->sandbox_rw[i], NULL);

        add_arg(emu, "--");
    }

    /* The ESP32-C3 machine in lockstep mode, controlled through fd 3. */
    add_args(emu, qemu, "-L", rom_dir, "-M", NULL);
    add_argf(emu, "esp32c3,arena-fd=%d", GUEST_CONTROL_FD);
    /* Nothing beyond the chip itself: no monitor, display or network. */
    add_args(emu, "-nodefaults", "-no-user-config", "-display", "none", "-monitor", "none",
             "-serial", "none", "-parallel", "none", "-nic", "none", "-icount", NULL);
    /* Each instruction = 2^shift ns, never paced to the host; idle skips ahead. */
    add_argf(emu, "shift=%u,align=off,sleep=off", c->icount_shift);
    add_arg(emu, "-seed"); /* the guest's hardware RNG */
    add_argf(emu, "%" PRIu64, c->seed);
    /* The guest clock follows virtual time, never the host's. */
    add_args(emu, "-rtc", "base=2000-01-01,clock=vm", "-drive", NULL);
    /* Our private copies of flash and eFuse, in a folder that may come from $TMPDIR. */
    option_value(emu->work, work);
    add_argf(emu, "file=%s/flash.bin,if=mtd,format=raw", work);
    add_arg(emu, "-drive");
    add_argf(emu, "file=%s/efuse.bin,if=none,format=raw,id=efuse", work);
    /* QEMU's own seccomp filter, whether or not bwrap is used. */
    add_args(emu, "-global", "driver=nvram.esp32c3.efuse,property=drive,value=efuse", "-sandbox",
                  "on,obsolete=deny,elevateprivileges=deny,spawn=deny,resourcecontrol=deny", NULL);
    for (int i = 0; c->extra_qemu_args != NULL && c->extra_qemu_args[i] != NULL; i++)
        add_arg(emu, c->extra_qemu_args[i]);

    emu->argv.push_back(NULL);
}

/*
 * Checks the config, creates the work directory with copies of flash and
 * eFuse, and builds the command line. Does not start QEMU.
 */
static int prepare(S2wEmu *emu, const S2wEmuConfig *c) {
    char qemu[PATH_MAX];
    char rom_dir[PATH_MAX];
    char path[PATH_MAX + 32];
    const char *tmp = getenv("TMPDIR");

    if (c->icount_shift > 10)
        return set_error(emu, "icount_shift must be between 0 and 10");
    if (c->host_timeout_ms <= 0)
        return set_error(emu, "host_timeout_ms must be positive");
    if (c->qemu == NULL || realpath(c->qemu, qemu) == NULL)
        return set_error(emu, "QEMU not found: %s", c->qemu ? c->qemu : "(not set)");
    if (access(qemu, X_OK) != 0)
        return set_error(emu, "QEMU is not executable: %s", qemu);
    emu->sandboxed = c->bwrap != NULL && c->bwrap[0] != '\0';
    if (emu->sandboxed && access(c->bwrap, X_OK) != 0)
        return set_error(emu, "bubblewrap not found: %s", c->bwrap);
    if (c->rom_dir == NULL || realpath(c->rom_dir, rom_dir) == NULL)
        return set_error(emu, "ROM directory not found: %s", c->rom_dir ? c->rom_dir : "(not set)");
    snprintf(path, sizeof path, "%s/esp32c3-rom.bin", rom_dir);
    if (access(path, R_OK) != 0)
        return set_error(emu, "esp32c3-rom.bin not found in %s", rom_dir);

    if (tmp == NULL || tmp[0] == '\0')
        tmp = "/tmp";
    snprintf(emu->work, sizeof emu->work, "%s/s2w-emu-XXXXXX", tmp);
    if (mkdtemp(emu->work) == NULL) {
        emu->work[0] = '\0';
        return set_error(emu, "cannot create a temporary directory: %s", strerror(errno));
    }
    snprintf(path, sizeof path, "%s/flash.bin", emu->work);
    if (c->flash == NULL || !copy_file(c->flash, path))
        return set_error(emu, "cannot copy flash image %s", c->flash ? c->flash : "(not set)");
    snprintf(path, sizeof path, "%s/efuse.bin", emu->work);
    if (!write_default_efuse(path))
        return set_error(emu, "cannot write %s", path);
    emu->host_timeout_ms = c->host_timeout_ms;
    build_command_line(emu, c, qemu, rom_dir);
    return S2W_EMU_OK;
}

/* Deletes the work directory and the two files in it. */
static void remove_work_dir(S2wEmu *emu) {
    char path[PATH_MAX + 32];

    if (emu->work[0] == '\0')   return;
    snprintf(path, sizeof path, "%s/flash.bin", emu->work);
    unlink(path);
    snprintf(path, sizeof path, "%s/efuse.bin", emu->work);
    unlink(path);
    rmdir(emu->work);
    emu->work[0] = '\0';
}

/* ---- public API (documented in emulator.h) ------------------------------ */

int s2w_emu_check_sandbox(const char *bwrap, char *error, size_t error_size) {
    /* The same namespaces and mounts a real run needs, around `true`. */
    const char *const argv[] = {bwrap, "--unshare-all", "--die-with-parent", "--ro-bind", "/",
                                "/", "--proc", "/proc", "--dev", "/dev", "true", NULL};
    char output[2048];
    size_t len;

    if (bwrap == NULL || bwrap[0] == '\0') {
        snprintf(error, error_size, "bubblewrap is not installed");
        return S2W_EMU_FAILED;
    }
    if (s2w_run_command(argv, output, sizeof output) == 0)
        return S2W_EMU_OK;
    len = strlen(output);
    while (len > 0 && output[len - 1] == '\n')
        output[--len] = '\0';
    snprintf(error, error_size, "%s", len > 0 ? output : "bwrap failed");
    return S2W_EMU_FAILED;
}

void s2w_emu_config_init(S2wEmuConfig *config) {
    memset(config, 0, sizeof *config);
    config->icount_shift = 9;
    config->host_timeout_ms = 60000;
}

S2wEmu *s2w_emu_open(const S2wEmuConfig *config, char *error, size_t error_size) {
    /* The () zeroes every plain field before the vector is constructed. */
    S2wEmu *emu = new S2wEmu();

    emu->pid = -1;
    emu->control = -1;
    emu->errors = -1;
    if (prepare(emu, config) != S2W_EMU_OK || power_on(emu) != S2W_EMU_OK) {
        /* close() undoes whatever prepare() managed to do. */
        snprintf(error, error_size, "%s", emu->error);
        s2w_emu_close(emu);
        return NULL;
    }
    return emu;
}

int s2w_emu_start(S2wEmu *emu, uint64_t ticks, const char *input, size_t input_len) {
    struct s2w_grant g;

    if (ticks == 0 || ticks > S2W_EMU_MAX_TICKS) {
        set_error(emu, "ticks out of range: %" PRIu64, ticks);
        return S2W_EMU_BAD_ARGUMENT;
    }
    if (input_len > S2W_EMU_MAX_INPUT) {
        set_error(emu, "input larger than one run can carry");
        return S2W_EMU_BAD_ARGUMENT;
    }
    if (emu->started) {
        set_error(emu, "a run is already under way");
        return S2W_EMU_BAD_ARGUMENT;
    }
    if (emu->pid < 0) {
        return set_error(emu, "the emulator is not running");
    }
    /* A grant is the header followed by the input bytes. */
    memset(&g, 0, sizeof g);
    g.magic = S2W_MAGIC_GRANT;
    g.command = S2W_CMD_RUN;
    g.ticks = ticks;
    g.rx_len = (uint32_t)input_len;
    if (write_exact(emu, &g, sizeof g) != S2W_EMU_OK ||
        write_exact(emu, input, input_len) != S2W_EMU_OK) {
        return S2W_EMU_FAILED;
    }
    emu->started = true;
    return S2W_EMU_OK;
}

int s2w_emu_finish(S2wEmu *emu, S2wRound *round) {
    if (!emu->started) {
        set_error(emu, "no run is under way");
        return S2W_EMU_BAD_ARGUMENT;
    }
    emu->started = false;
    return read_report(emu, round);
}

int s2w_emu_run(S2wEmu *emu, uint64_t ticks, const char *input,
                size_t input_len, S2wRound *round) {
    int rc = s2w_emu_start(emu, ticks, input, input_len);

    return rc == S2W_EMU_OK ? s2w_emu_finish(emu, round) : rc;
}

/* Same flash file: flash writes survive, RAM and RTC memory do not. */
int s2w_emu_power_cycle(S2wEmu *emu) {
    shutdown_qemu(emu);
    return power_on(emu);
}

const char *s2w_emu_error(const S2wEmu *emu) {
    return emu->error;
}

int s2w_emu_pid(const S2wEmu *emu) {
    return emu->pid;
}

void s2w_emu_close(S2wEmu *emu) {
    if (emu == NULL)    return;
    shutdown_qemu(emu);
    remove_work_dir(emu);
    for (size_t i = 0; i < emu->argv.size(); i++)
        free(emu->argv[i]); /* free(NULL) is fine */
    delete emu;
}

/* 64-bit FNV-1a: simple and fast; enough to tell runs apart. */
static uint64_t fnv1a(uint64_t hash, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;

    for (size_t i = 0; i < len; i++) {
        hash ^= p[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

uint64_t s2w_round_digest(const S2wRound *r) {
    /* Every counter (in host byte order), then the output bytes. */
    uint64_t fields[11];
    uint64_t hash = 14695981039346656037ull;

    fields[0] = r->number;
    fields[1] = r->vtime_ns;
    fields[2] = r->ticks;
    fields[3] = r->instructions;
    fields[4] = r->total_instructions;
    fields[5] = r->guest_resets;
    fields[6] = r->ns_per_tick;
    fields[7] = r->uart1_dropped;
    fields[8] = r->console_dropped;
    fields[9] = r->uart1_len;
    fields[10] = r->console_len;
    hash = fnv1a(hash, fields, sizeof fields);
    hash = fnv1a(hash, r->uart1, r->uart1_len);
    return fnv1a(hash, r->console, r->console_len);
}
