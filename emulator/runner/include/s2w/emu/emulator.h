/*
 * Host side of the lockstep ESP32-C3 emulator.
 *
 * An S2wEmu owns one patched QEMU process. The guest is frozen except while
 * s2w_emu_run() is executing, and that call advances it by exactly the
 * requested number of ticks (instruction slots). Nothing here knows about
 * mazes or robots.
 *
 * Typical use (error handling left out):
 *
 *   S2wEmuConfig c;
 *   s2w_emu_config_init(&c);
 *   c.qemu = "...";  c.rom_dir = "...";  c.flash = "flash.bin";
 *   S2wEmu *emu = s2w_emu_open(&c, error, sizeof error);
 *   S2wRound *r = (S2wRound *)malloc(sizeof *r);    // about 20 KB
 *   s2w_emu_run(emu, 100000, "PING 1\n", 7, r);     // one round
 *   s2w_emu_close(emu);
 */
#ifndef S2W_EMU_EMULATOR_H
#define S2W_EMU_EMULATOR_H

#include <stddef.h>
#include <stdint.h>

#define S2W_EMU_MAX_INPUT 4096          /* UART1 input bytes per run */
#define S2W_EMU_UART1_MAX 4096          /* UART1 output kept per round */
#define S2W_EMU_CONSOLE_MAX 16384       /* console output kept per round */
#define S2W_EMU_MAX_TICKS (1ull << 32)  /* largest budget for one run */

/* Return codes. */
enum {
    S2W_EMU_OK = 0,
    /* The call was rejected; the emulator is unchanged. */
    S2W_EMU_BAD_ARGUMENT = -1,
    /*
     * The emulator infrastructure failed (QEMU missing, died or hung) and has
     * been stopped. A match hit by this is void: as far as the runner can
     * tell, it is not a result of the firmware's behaviour.
     */
    S2W_EMU_FAILED = -2
};

typedef struct S2wEmuConfig {
    const char *qemu;      /* patched qemu-system-riscv32 */
    const char *rom_dir;   /* directory holding esp32c3-rom.bin */
    const char *flash;     /* merged flash image; copied, never modified */
    unsigned icount_shift; /* one tick = 2^shift ns of virtual time (0..10) */
    uint64_t seed;         /* drives the guest's hardware RNG */

    /*
     * OS sandbox: the path of bwrap, or NULL / "" for none. With it, QEMU runs
     * with no network and a filesystem limited to what it needs. QEMU's own
     * seccomp filter is always on.
     */
    const char *bwrap;

    /*
     * Infrastructure watchdog only: if QEMU makes no progress for this long,
     * the call fails with S2W_EMU_FAILED. It never influences guest results.
     */
    int host_timeout_ms;

    /* Optional NULL-terminated lists, mainly for tests. */
    const char *const *extra_qemu_args;
    const char *const *sandbox_ro; /* extra paths the sandbox exposes read-only */
    const char *const *sandbox_rw; /* ... and writable */
} S2wEmuConfig;

/* What happened during one s2w_emu_run() call. */
typedef struct S2wRound {
    uint32_t number;
    uint64_t vtime_ns;
    uint64_t ticks;
    uint64_t instructions;       /* executed this round, <= ticks */
    uint64_t total_instructions; /* since power on */
    uint32_t guest_resets;       /* reboots since power on */
    uint32_t ns_per_tick;
    uint32_t uart1_dropped;      /* output beyond the per-round limits */
    uint32_t console_dropped;
    uint32_t uart1_len;
    uint32_t console_len;
    char uart1[S2W_EMU_UART1_MAX + 1];     /* robot link output, NUL-terminated */
    char console[S2W_EMU_CONSOLE_MAX + 1]; /* UART0 output, NUL-terminated */
} S2wRound;

typedef struct S2wEmu S2wEmu;

/*
 * Checks that bubblewrap can build its sandbox on this machine; it needs
 * unprivileged user namespaces, which some systems and containers disable.
 * Returns S2W_EMU_OK, or S2W_EMU_FAILED with bwrap's complaint in `error`.
 */
int s2w_emu_check_sandbox(const char *bwrap, char *error, size_t error_size);

/* Fills `config` with defaults: shift 9, seed 0, no sandbox, 60 s watchdog. */
void s2w_emu_config_init(S2wEmuConfig *config);

/*
 * Powers the chip on. No guest instruction has run when this returns.
 * Returns NULL on failure, with the reason in `error`.
 */
S2wEmu *s2w_emu_open(const S2wEmuConfig *config, char *error, size_t error_size);

/*
 * Delivers `input` to the guest's UART1, runs `ticks` ticks, then freezes the
 * guest and fills `round`. Returns S2W_EMU_OK or an error code; the message
 * is available from s2w_emu_error().
 */
int s2w_emu_run(S2wEmu *emu, uint64_t ticks, const char *input, size_t input_len,
                S2wRound *round);

/*
 * s2w_emu_run() in two halves, so that several emulators can run at once:
 * s2w_emu_start() sends the grant and returns without waiting, the guest runs
 * in its own process, and s2w_emu_finish() waits for its report. Every guest
 * gets exactly the result s2w_emu_run() would give it, whatever the others
 * do and in whatever order they are finished. Between the two calls the
 * emulator accepts only s2w_emu_finish() and s2w_emu_close().
 */
int s2w_emu_start(S2wEmu *emu, uint64_t ticks, const char *input, size_t input_len);
int s2w_emu_finish(S2wEmu *emu, S2wRound *round);

/* Hard reset: a fresh chip with the same flash contents. */
int s2w_emu_power_cycle(S2wEmu *emu);

/* The message for the last failed call. */
const char *s2w_emu_error(const S2wEmu *emu);

/* PID of the process started for the guest (the sandbox, if enabled). */
int s2w_emu_pid(const S2wEmu *emu);

/* Stops QEMU and frees everything. Accepts NULL. */
void s2w_emu_close(S2wEmu *emu);

/*
 * A fingerprint of everything in a round, for comparing runs on the same
 * host. Not cryptographic.
 */
uint64_t s2w_round_digest(const S2wRound *round);

#endif
