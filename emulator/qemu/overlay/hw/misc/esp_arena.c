/*
 * script2win lockstep controller for the ESP32-C3 machine.
 *
 * The guest runs under -icount shift=N,sleep=off, where every instruction
 * advances virtual time by exactly 2^N ns and an idle CPU skips straight to
 * the next virtual timer. A timer on the virtual clock therefore stops the
 * guest after an exact number of "ticks" (instruction slots), whether the
 * slots were spent executing or sleeping. QEMU itself cuts translation blocks
 * short so that no instruction beyond the deadline runs.
 *
 * Inside the timer callback this file blocks on the control socket until the
 * runner grants more ticks. Nothing in the guest can advance meanwhile.
 *
 * icount_set_strict() keeps virtual timers and idle-time skipping inside the
 * vCPU thread. Without that, QEMU's main thread can skip time before executed
 * instructions are accounted, and identical runs diverge now and then.
 *
 * UART0 and UART1 are backed by in-memory chardevs, so the guest never sees
 * host I/O timing: transmit always succeeds at once, and received data only
 * appears at a stop.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/misc/esp_arena.h"
#include "hw/misc/s2w_arena_wire.h"
#include "sysemu/cpu-timers.h"
#include "sysemu/reset.h"
#include "sysemu/runstate.h"

#define TYPE_CHARDEV_ESP_ARENA "chardev-esp-arena"
OBJECT_DECLARE_SIMPLE_TYPE(ArenaChardev, CHARDEV_ESP_ARENA)

/* In-memory backend for one UART: buffers both directions between stops. */
struct ArenaChardev {
    Chardev parent;
    GByteArray *tx;   /* guest -> runner, current round */
    GByteArray *rx;   /* runner -> guest, not yet taken by the UART FIFO */
    uint32_t tx_cap;  /* bytes of output kept per round */
    uint32_t tx_dropped; /* output beyond tx_cap this round */
};

/* Controller state; there is one chip per QEMU process. */
typedef struct EspArena {
    int fd;                /* control socket to the runner */
    QEMUTimer *timer;      /* virtual-clock timer that marks each stop */
    int64_t boundary_ns;   /* absolute virtual time of the pending stop */
    uint64_t round_ticks;  /* ticks granted for the current round */
    uint64_t last_icount;  /* instruction count at the previous stop */
    uint32_t round;        /* rounds completed; 0 before the first grant */
    uint32_t guest_resets; /* guest-initiated resets since power on */
    bool started;          /* set at the first stop, before any instruction */
} EspArena;

static EspArena arena = { .fd = -1 };
static ArenaChardev *arena_uart[ESP_ARENA_UART_COUNT];

/* ---- chardev ------------------------------------------------------------ */

/* Guest transmit: keep up to tx_cap bytes for the report, count the rest. */
static int arena_chr_write(Chardev *chr, const uint8_t *buf, int len)
{
    ArenaChardev *s = CHARDEV_ESP_ARENA(chr);
    uint32_t room = s->tx_cap - s->tx->len;
    uint32_t take = MIN(room, (uint32_t)len);

    g_byte_array_append(s->tx, buf, take);
    s->tx_dropped += (uint32_t)len - take;
    return len; /* always accept: the guest must never see back-pressure */
}

/*
 * Moves pending input into the UART as far as its FIFO allows. The UART
 * calls back through arena_chr_accept_input() when the guest makes room.
 */
static void arena_chr_flush_rx(ArenaChardev *s)
{
    while (s->rx->len > 0) {
        int room = qemu_chr_be_can_write(CHARDEV(s));
        int n = MIN(room, (int)s->rx->len);
        uint8_t chunk[256];

        if (n <= 0) {
            return;
        }
        n = MIN(n, (int)sizeof(chunk));
        /* Take the bytes out first: delivery may re-enter this function. */
        memcpy(chunk, s->rx->data, n);
        g_byte_array_remove_range(s->rx, 0, n);
        qemu_chr_be_write(CHARDEV(s), chunk, n);
    }
}

static void arena_chr_accept_input(Chardev *chr)
{
    arena_chr_flush_rx(CHARDEV_ESP_ARENA(chr));
}

static void arena_chr_open(Chardev *chr, ChardevBackend *backend,
                           bool *be_opened, Error **errp)
{
    ArenaChardev *s = CHARDEV_ESP_ARENA(chr);

    s->tx = g_byte_array_new();
    s->rx = g_byte_array_new();
    *be_opened = true;
}

static void arena_chr_class_init(ObjectClass *oc, void *data)
{
    ChardevClass *cc = CHARDEV_CLASS(oc);

    cc->open = arena_chr_open;
    cc->chr_write = arena_chr_write;
    cc->chr_accept_input = arena_chr_accept_input;
}

static const TypeInfo arena_chr_type_info = {
    .name = TYPE_CHARDEV_ESP_ARENA,
    .parent = TYPE_CHARDEV,
    .instance_size = sizeof(ArenaChardev),
    .class_init = arena_chr_class_init,
};

static void arena_register_types(void)
{
    type_register_static(&arena_chr_type_info);
}

type_init(arena_register_types);

/* Creates the backend for UART `index` once; the machine attaches it. */
Chardev *esp_arena_uart_chardev(int index)
{
    g_assert(index >= 0 && index < ESP_ARENA_UART_COUNT);

    if (!arena_uart[index]) {
        g_autofree char *id = g_strdup_printf("arena-uart%d", index);
        Chardev *chr = qemu_chardev_new(id, TYPE_CHARDEV_ESP_ARENA, NULL,
                                        NULL, &error_fatal);

        arena_uart[index] = CHARDEV_ESP_ARENA(chr);
        arena_uart[index]->tx_cap = index == 0 ? S2W_MAX_UART0_TX
                                               : S2W_MAX_UART1_TX;
    }
    return CHARDEV(arena_uart[index]);
}

/* ---- control socket ----------------------------------------------------- */

/* Blocking read of exactly `len` bytes; false if the runner went away. */
static bool arena_read_all(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;

    while (len > 0) {
        ssize_t n = read(fd, p, len);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

static bool arena_write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;

    while (len > 0) {
        ssize_t n = write(fd, p, len);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

/* Sends the report for the round just ended, then clears the output buffers. */
static bool arena_send_report(void)
{
    ArenaChardev *u0 = arena_uart[0];
    ArenaChardev *u1 = arena_uart[1];
    uint64_t icount = icount_get_raw();
    struct s2w_report r = {
        .magic = S2W_MAGIC_REPORT,
        .round = arena.round,
        .vtime_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
        .ticks = arena.round_ticks,
        .instructions = icount - arena.last_icount,
        .total_instructions = icount,
        .guest_resets = arena.guest_resets,
        .uart1_len = u1->tx->len,
        .uart0_len = u0->tx->len,
        .uart1_dropped = u1->tx_dropped,
        .uart0_dropped = u0->tx_dropped,
        .ns_per_tick = icount_to_ns(1),
    };
    bool ok = arena_write_all(arena.fd, &r, sizeof(r)) &&
              arena_write_all(arena.fd, u1->tx->data, u1->tx->len) &&
              arena_write_all(arena.fd, u0->tx->data, u0->tx->len);

    arena.last_icount = icount;
    for (int i = 0; i < ESP_ARENA_UART_COUNT; i++) {
        g_byte_array_set_size(arena_uart[i]->tx, 0);
        arena_uart[i]->tx_dropped = 0;
    }
    return ok;
}

static void arena_quit(ShutdownCause cause)
{
    /*
     * Stop the CPU first, so no instruction runs after the last report, then
     * let the main loop exit cleanly (which flushes the flash image).
     */
    vm_stop(RUN_STATE_PAUSED);
    qemu_system_shutdown_request(cause);
}

/*
 * The stop timer's callback, run at the end of every round (and once before
 * the first instruction): report, block until the next grant, re-arm the
 * timer, then deliver the round's input. Any protocol error shuts QEMU down.
 */
static void arena_boundary(void *opaque)
{
    struct s2w_grant g;
    uint8_t rx[S2W_MAX_RX];

    if (!arena.started) {
        if (icount_enabled() != ICOUNT_PRECISE) {
            error_report("arena: requires -icount shift=N (not auto)");
            exit(1);
        }
        arena.started = true;
    }

    if (!arena_send_report() ||
        !arena_read_all(arena.fd, &g, sizeof(g))) {
        arena_quit(SHUTDOWN_CAUSE_HOST_ERROR);
        return;
    }
    if (g.magic != S2W_MAGIC_GRANT || g.rx_len > S2W_MAX_RX ||
        (g.command == S2W_CMD_RUN &&
         (g.ticks == 0 || g.ticks > S2W_MAX_TICKS))) {
        error_report("arena: malformed grant");
        arena_quit(SHUTDOWN_CAUSE_HOST_ERROR);
        return;
    }
    if (g.command != S2W_CMD_RUN) {
        arena_quit(SHUTDOWN_CAUSE_HOST_QMP_QUIT);
        return;
    }
    if (!arena_read_all(arena.fd, rx, g.rx_len)) {
        arena_quit(SHUTDOWN_CAUSE_HOST_ERROR);
        return;
    }

    arena.round++;
    arena.round_ticks = g.ticks;
    /* Stops lie on an absolute grid, so rounding never accumulates. */
    arena.boundary_ns += icount_to_ns(g.ticks);

    timer_mod_ns(arena.timer, arena.boundary_ns);
    /* Input for the robot link only; UART0 is the console. */
    g_byte_array_append(arena_uart[1]->rx, rx, g.rx_len);
    arena_chr_flush_rx(arena_uart[1]);
}

/* Guest reset (restart, panic, watchdog): count it; pending input is lost. */
static void arena_reset(void *opaque)
{
    if (!arena.started) {
        return;
    }
    arena.guest_resets++;
    for (int i = 0; i < ESP_ARENA_UART_COUNT; i++) {
        g_byte_array_set_size(arena_uart[i]->rx, 0);
    }
}

/* Called once at the end of machine init when arena-fd is set. */
void esp_arena_start(int fd)
{
    for (int i = 0; i < ESP_ARENA_UART_COUNT; i++) {
        esp_arena_uart_chardev(i);
    }
    arena.fd = fd;
    arena.timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, arena_boundary, NULL);
    icount_set_strict();
    qemu_register_reset(arena_reset, NULL);
    /* Fires before the first instruction and reports "ready". */
    timer_mod_ns(arena.timer, 0);
}
