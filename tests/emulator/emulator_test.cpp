/*
 * Integration tests: real ESP32-C3 firmware (firmware/examples/m1_probe)
 * inside the patched QEMU. Nothing here simulates the guest natively.
 *
 * Each test opens a Guest (an emulator plus everything it has printed),
 * sends the probe firmware commands with step() and until(), and checks the
 * reports. `emulator_tests NAME` runs one test; with no argument every test
 * runs in its own child process.
 */
#include <dirent.h>
#include <errno.h>
#include <ftw.h>
#include <glob.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <vector>

#include "s2w/emu/emulator.h"
#include "s2w/emu/flash_image.h"
#include "test.h"
#include "scratch.h"

static const uint64_t BUDGET = 100000; /* ticks per round: 51.2 ms at shift 9 */

/* bwrap's path, or NULL where the sandbox cannot work (set once in main). */
static const char *sandbox;

/* ---- firmware and configuration ---------------------------------------- */

/* Image inputs for `elf` with the probe build's bootloader and partitions. */
static S2wImageInputs probe_inputs(const char *elf)
{
    S2wImageInputs in;

    in.app_elf = elf;
    in.bootloader = S2W_PROBE_BUILD "/bootloader/bootloader.bin";
    in.partition_table = S2W_PROBE_BUILD "/partition_table/partition-table.bin";
    in.python = S2W_DEFAULT_ESPTOOL_PYTHON;
    return in;
}

/* The probe firmware's flash image, built once per process. */
static const char *flash_image(void)
{
    static char path[PATH_MAX];

    if (path[0] == '\0') {
        char error[8192];
        S2wImageInputs in = probe_inputs(S2W_PROBE_BUILD "/m1_probe.elf");

        scratch_path(path, sizeof path, "flash.bin");
        CHECK_MSG(s2w_build_flash_image(&in, path, error, sizeof error) == 0, "%s", error);
    }
    return path;
}

/* The standard test configuration: the probe image, sandboxed if possible. */
static S2wEmuConfig config(uint64_t seed)
{
    S2wEmuConfig c;

    s2w_emu_config_init(&c);
    c.qemu = S2W_DEFAULT_QEMU;
    c.rom_dir = S2W_DEFAULT_ROM_DIR;
    c.flash = flash_image();
    c.seed = seed;
    c.bwrap = sandbox;
    return c;
}

/* ---- guest output ------------------------------------------------------ */

/* Bytes the guest printed. Not NUL-terminated: print with "%.*s". */
typedef std::vector<char> Text;

static void text_append(Text *t, const char *s, size_t n)
{
    t->insert(t->end(), s, s + n);
}

/* True if `needle` occurs at or after byte `from`. */
static bool text_find(const Text *t, size_t from, const char *needle)
{
    if (from >= t->size()) {
        return false;
    }
    return memmem(t->data() + from, t->size() - from, needle, strlen(needle)) != NULL;
}

static bool contains(const Text *t, const char *needle)
{
    return text_find(t, 0, needle);
}

/* ---- traces ------------------------------------------------------------ */

/* What the tests keep of each round. */
typedef struct {
    uint32_t number;
    uint32_t guest_resets;
    uint64_t vtime_ns;
    uint64_t instructions;
    uint64_t total_instructions;
    uint64_t digest; /* covers everything in the round, output included */
} RoundSummary;

typedef std::vector<RoundSummary> Trace;

static const RoundSummary *trace_last(const Trace *t)
{
    CHECK(!t->empty());
    return &t->back();
}

static void check_same_trace(const Trace *a, const Trace *b)
{
    CHECK_EQ(a->size(), b->size());
    for (size_t i = 0; i < a->size(); i++) {
        const RoundSummary *x = &(*a)[i];
        const RoundSummary *y = &(*b)[i];

        CHECK_MSG(x->digest == y->digest,
                  "round %" PRIu32 " differs: instructions %" PRIu64 " vs %" PRIu64
                  ", vtime %" PRIu64 " vs %" PRIu64 ", resets %" PRIu32 " vs %" PRIu32,
                  x->number, x->instructions, y->instructions, x->vtime_ns, y->vtime_ns,
                  x->guest_resets, y->guest_resets);
    }
}

/* Compares a fresh run with `reference`. */
static void expect_same(const Trace *reference, Trace run)
{
    check_same_trace(reference, &run);
}

/* ---- a guest: an emulator plus everything it has said ------------------- */

typedef struct {
    S2wEmu *emu;
    Trace trace;                /* every round so far */
    Text link;                  /* all UART1 output */
    Text console;               /* all UART0 output */
    void (*before_round)(void); /* optional hook, e.g. host-side jitter */
    uint64_t ticks;             /* granted to the run under way */
    S2wRound round;             /* the latest round */
} Guest;

/* Guests still open, so a failed CHECK can stop their QEMU at exit. */
static std::vector<Guest *> live_guests;

static void guest_close(Guest *g)
{
    for (size_t i = 0; i < live_guests.size(); i++) {
        if (live_guests[i] == g) {
            live_guests.erase(live_guests.begin() + i);
            break;
        }
    }
    s2w_emu_close(g->emu);
    delete g;
}

static void close_live_guests(void)
{
    while (!live_guests.empty()) {
        guest_close(live_guests.back());
    }
}

static Guest *guest_open_with(const S2wEmuConfig *c)
{
    static bool registered;
    char error[8192];
    /* The () zeroes every plain field before the vectors are constructed. */
    Guest *g = new Guest();

    if (!registered) {
        atexit(close_live_guests);
        registered = true;
    }
    g->emu = s2w_emu_open(c, error, sizeof error);
    CHECK_MSG(g->emu != NULL, "%s", error);
    live_guests.push_back(g);
    return g;
}

static Guest *guest_open(void)
{
    S2wEmuConfig c = config(1);

    return guest_open_with(&c);
}

/* Moves the trace out of `g`; round numbering then restarts at 1. */
static Trace take_trace(Guest *g)
{
    Trace t;

    t.swap(g->trace);
    return t;
}

/* Starts one round of `ticks`, delivering `input` (or nothing). */
static void step_begin(Guest *g, const char *input, uint64_t ticks)
{
    int rc;

    if (g->before_round != NULL) {
        g->before_round();
    }
    rc = s2w_emu_start(g->emu, ticks, input, input != NULL ? strlen(input) : 0);
    CHECK_MSG(rc == S2W_EMU_OK, "%s", s2w_emu_error(g->emu));
    g->ticks = ticks;
}

/* Waits for the round step_begin() started, and records it. */
static const S2wRound *step_end(Guest *g)
{
    S2wRound *r = &g->round;
    uint32_t expected = g->trace.empty() ? 1 : trace_last(&g->trace)->number + 1;
    RoundSummary s;
    int rc;

    rc = s2w_emu_finish(g->emu, r);
    CHECK_MSG(rc == S2W_EMU_OK, "%s", s2w_emu_error(g->emu));

    /* Invariants that must hold for every round of every test. */
    CHECK_EQ(r->ticks, g->ticks);
    CHECK_MSG(r->instructions <= r->ticks, "%" PRIu64 " > %" PRIu64, r->instructions,
              r->ticks);
    CHECK_EQ(r->number, expected);

    text_append(&g->link, r->uart1, r->uart1_len);
    text_append(&g->console, r->console, r->console_len);
    s.number = r->number;
    s.guest_resets = r->guest_resets;
    s.vtime_ns = r->vtime_ns;
    s.instructions = r->instructions;
    s.total_instructions = r->total_instructions;
    s.digest = s2w_round_digest(r);
    g->trace.push_back(s);
    return r;
}

/* Runs one round of `ticks`, delivering `input` (or nothing), and records it. */
static const S2wRound *step_ticks(Guest *g, const char *input, uint64_t ticks)
{
    step_begin(g, input, ticks);
    return step_end(g);
}

/* One round of the standard budget. */
static const S2wRound *step(Guest *g, const char *input)
{
    return step_ticks(g, input, BUDGET);
}

/* Runs until the link output contains `needle`; returns the rounds taken. */
static int until(Guest *g, const char *needle, int max_rounds, const char *input)
{
    size_t n = strlen(needle);
    /* Back up far enough to catch a needle split across rounds, no further. */
    size_t from = g->link.size() >= n ? g->link.size() - n + 1 : 0;

    for (int i = 1; i <= max_rounds; i++) {
        step(g, i == 1 ? input : NULL);
        if (text_find(&g->link, from, needle)) {
            return i;
        }
    }
    FAIL("never saw '%s'.\nlink: %.*s\nconsole: %.*s", needle, (int)g->link.size(),
         g->link.data(), (int)g->console.size(), g->console.data());
}

/* Runs until the firmware's READY line after a power on (about 21 rounds). */
static int boot(Guest *g)
{
    return until(g, "READY reason=1 boots=1\n", 300, NULL);
}

/* Copies the last complete link line starting with `prefix` into `out`. */
static void last_line(const Guest *g, const char *prefix, char *out, size_t size)
{
    const char *p = g->link.data();
    const char *end = p + g->link.size();
    size_t prefix_len = strlen(prefix);
    bool found = false;

    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        size_t len;

        if (nl == NULL) {
            break; /* an unfinished last line does not count */
        }
        len = (size_t)(nl - p);
        if (len >= prefix_len && memcmp(p, prefix, prefix_len) == 0) {
            snprintf(out, size, "%.*s", (int)len, p);
            found = true;
        }
        p = nl + 1;
    }
    CHECK_MSG(found, "no line starting with %s", prefix);
}

/* Hard reset; the caller decides whether to keep the trace and output. */
static void power_cycle(Guest *g)
{
    CHECK_MSG(s2w_emu_power_cycle(g->emu) == S2W_EMU_OK, "%s", s2w_emu_error(g->emu));
}

/* ---- host noise -------------------------------------------------------- */

static std::vector<pthread_t> load_threads;
static bool load_stop;

static void *load_spin(void *arg)
{
    volatile uint64_t x = 0;

    (void)arg;
    while (!__atomic_load_n(&load_stop, __ATOMIC_RELAXED)) {
        x = x + 1;
    }
    return NULL;
}

/* Keeps every host core busy, to perturb QEMU's thread scheduling. */
static void host_load_start(void)
{
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    int want = cpus > 0 ? (int)cpus * 2 : 2;

    __atomic_store_n(&load_stop, false, __ATOMIC_RELAXED);
    for (int i = 0; i < want; i++) {
        pthread_t thread;

        CHECK(pthread_create(&thread, NULL, load_spin, NULL) == 0);
        load_threads.push_back(thread);
    }
}

static void host_load_end(void)
{
    __atomic_store_n(&load_stop, true, __ATOMIC_RELAXED);
    for (size_t i = 0; i < load_threads.size(); i++) {
        pthread_join(load_threads[i], NULL);
    }
    load_threads.clear();
}

/* Sleeps a pseudo-random 0..4 ms before a round. */
static void jitter(void)
{
    static unsigned state = 12345;

    state = state * 1103515245u + 12345u;
    usleep((state >> 16) % 4000);
}

/* ---- boot and communication -------------------------------------------- */

TEST(boot_and_uart_roundtrip)
{
    Guest *g = guest_open();
    int rounds = boot(g);

    printf("  booted in %d rounds, %" PRIu64 " instructions\n", rounds,
           trace_last(&g->trace)->total_instructions);
    CHECK(contains(&g->console, "probe: console alive"));
    CHECK(contains(&g->console, "ESP-ROM:esp32c3"));

    /* Delivered at the start of one round, answered within that round. */
    CHECK_EQ(until(g, "PONG hello world\n", 3, "PING hello world\n"), 1);
    guest_close(g);
}

TEST(large_input_arrives_complete_and_in_order)
{
    Guest *g = guest_open();
    char input[1024];
    char expected[1024];
    size_t input_len = 0;
    size_t expected_len = 0;
    size_t from;

    boot(g);
    for (int i = 0; i < 60; i++) { /* several times the 128-byte UART FIFO */
        input_len += snprintf(input + input_len, sizeof input - input_len, "PING %d\n", i);
        expected_len +=
            snprintf(expected + expected_len, sizeof expected - expected_len, "PONG %d\n", i);
    }
    CHECK(input_len < sizeof input && expected_len < sizeof expected);
    from = g->link.size();
    until(g, "PONG 59\n", 50, input);
    CHECK_MSG(g->link.size() - from == expected_len &&
                  memcmp(g->link.data() + from, expected, expected_len) == 0,
              "got:\n%.*s", (int)(g->link.size() - from), g->link.data() + from);
    guest_close(g);
}

/* ---- the instruction budget -------------------------------------------- */

TEST(infinite_loop_is_stopped_at_exactly_the_budget)
{
    /* A busy CPU must execute exactly what it was granted, however odd or tiny. */
    static const uint64_t budgets[] = {100000, 1,     1,     7,     1000,
                                       12345,  65535, 65536, 65537, 250000};
    Guest *g = guest_open();

    boot(g);
    step(g, "SPIN\n");
    for (size_t i = 0; i < sizeof budgets / sizeof budgets[0]; i++) {
        const S2wRound *r = step_ticks(g, NULL, budgets[i]);

        CHECK_MSG(r->instructions == budgets[i], "budget %" PRIu64 " ran %" PRIu64,
                  budgets[i], r->instructions);
    }
    for (int i = 0; i < 20; i++) {
        CHECK_EQ(step(g, NULL)->instructions, BUDGET);
    }
    CHECK(contains(&g->link, "SPIN "));
    CHECK_EQ(trace_last(&g->trace)->guest_resets, 0);
    guest_close(g);
}

/* With interrupts off nothing in the guest can preempt; only the budget stops it. */
TEST(lockup_with_interrupts_disabled_is_still_stopped)
{
    Guest *g = guest_open();
    int busy_rounds = 0;

    boot(g);
    until(g, "LOCKING\n", 3, "LOCKUP\n");
    while (trace_last(&g->trace)->guest_resets == 0) {
        const S2wRound *r;

        CHECK_MSG(++busy_rounds < 200, "the interrupt watchdog never fired");
        r = step(g, NULL);
        if (r->guest_resets == 0) {
            CHECK_EQ(r->instructions, BUDGET);
        }
    }
    /* The emulated watchdog reboots the chip, as it would on hardware. */
    until(g, "boots=2\n", 300, NULL);
    printf("  watchdog reset after %d rounds\n", busy_rounds);
    guest_close(g);
}

/* Idle time (WFI) still uses up the round: unused slots never carry over. */
TEST(sleeping_consumes_ticks_but_not_instructions)
{
    Guest *g = guest_open();
    int rounds;

    boot(g);
    for (int i = 0; i < 10; i++) {
        uint64_t before = trace_last(&g->trace)->vtime_ns;
        const S2wRound *r = step(g, NULL);
        /* The slots still pass: virtual time moves by exactly one round. */
        uint64_t elapsed = r->vtime_ns - before;
        uint64_t round_ns = BUDGET * r->ns_per_tick;

        CHECK_MSG(r->instructions < BUDGET / 10, "idle round ran %" PRIu64, r->instructions);
        CHECK_MSG(elapsed + r->ns_per_tick > round_ns && elapsed < round_ns + r->ns_per_tick,
                  "%" PRIu64 " vs %" PRIu64, elapsed, round_ns);
    }
    /* 500 ms of guest time at 51.2 ms per round. */
    rounds = until(g, "SLEPT 500\n", 30, "SLEEP 500\n");
    CHECK_MSG(rounds >= 9 && rounds <= 11, "%d", rounds);
    guest_close(g);
}

/* Returns the hog tasks' total loop count; `instructions` gets what they cost. */
static uint64_t hog_work(int tasks, uint64_t *instructions)
{
    Guest *g = guest_open();
    char cmd[32];
    char line[128];
    uint64_t start;
    uint64_t count[4];
    uint64_t sum = 0;
    int progressed = 0;

    boot(g);
    snprintf(cmd, sizeof cmd, "TASKS %d\n", tasks);
    step(g, cmd);
    start = trace_last(&g->trace)->total_instructions;
    for (int i = 0; i < 60; i++) {
        step(g, NULL);
    }
    *instructions = trace_last(&g->trace)->total_instructions - start;
    last_line(g, "TASKS ", line, sizeof line);
    CHECK_MSG(sscanf(line, "TASKS %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64, &count[0],
                     &count[1], &count[2], &count[3]) == 4,
              "%s", line);
    for (int i = 0; i < 4; i++) {
        sum += count[i];
        progressed += count[i] > 0;
    }
    CHECK_EQ(progressed, tasks);
    guest_close(g);
    return sum;
}

/* Four busy tasks must get no more done than one: they share one budget. */
TEST(background_tasks_share_one_budget)
{
    uint64_t one_instructions = 0;
    uint64_t four_instructions = 0;
    uint64_t one = hog_work(1, &one_instructions);
    uint64_t four = hog_work(4, &four_instructions);

    printf("  hog iterations: 1 task %" PRIu64 ", 4 tasks %" PRIu64 "\n", one, four);
    CHECK(one_instructions <= 60 * BUDGET);
    CHECK(four_instructions <= 60 * BUDGET);
    CHECK_MSG(four < one * 103 / 100, "more tasks must not buy more work");
    CHECK_MSG(four > one * 90 / 100, "context switching should cost little");
}

/*
 * A TCG plugin counts executed instructions without icount; the totals must
 * be equal. This is the test that caught WFI being over-counted.
 */
TEST(instruction_count_matches_independent_plugin)
{
    char counted[PATH_MAX];
    char plugin_arg[PATH_MAX * 2];
    const char *extra[] = {"-plugin", plugin_arg, NULL};
    const char *read_only[] = {S2W_INSN_PLUGIN, NULL};
    const char *writable[] = {scratch_dir, NULL};
    S2wEmuConfig c = config(1);
    uint64_t reported;
    uint64_t plugin = 0;
    Guest *g;
    FILE *f;

    scratch_path(counted, sizeof counted, "plugin-count.txt");
    snprintf(plugin_arg, sizeof plugin_arg, "%s,out=%s", S2W_INSN_PLUGIN, counted);
    c.extra_qemu_args = extra;
    c.sandbox_ro = read_only;
    c.sandbox_rw = writable;
    g = guest_open_with(&c);
    boot(g);
    /* Idle (WFI), sleeping, then preemption: all must be counted exactly. */
    for (int i = 0; i < 20; i++) {
        step(g, NULL);
    }
    until(g, "SLEPT 200\n", 30, "SLEEP 200\n");
    step(g, "TASKS 2\n");
    for (int i = 0; i < 40; i++) {
        step(g, NULL);
    }
    reported = trace_last(&g->trace)->total_instructions;
    guest_close(g); /* QEMU quits here, and the plugin writes its total */

    f = fopen(counted, "r");
    CHECK_MSG(f != NULL && fscanf(f, "%" SCNu64, &plugin) == 1, "plugin wrote nothing");
    fclose(f);
    printf("  icount %" PRIu64 ", plugin %" PRIu64 "\n", reported, plugin);
    CHECK_EQ(plugin, reported);
}

/* ---- determinism ------------------------------------------------------- */

/* Racing tasks, a timer interrupt and the RNG for 100 rounds after boot. */
static Trace chaos_run(void (*before_round)(void))
{
    Guest *g = guest_open();
    Trace t;

    g->before_round = before_round;
    boot(g);
    step(g, "CHAOS\n");
    for (int i = 0; i < 100; i++) {
        step(g, NULL);
    }
    CHECK(contains(&g->link, "CHAOS "));
    t = take_trace(g);
    guest_close(g);
    return t;
}

/* Any change in where preemption lands changes the printed hash, so the trace. */
TEST(preemptive_workload_is_reproducible_under_host_noise)
{
    Trace quiet = chaos_run(NULL);

    expect_same(&quiet, chaos_run(NULL));
    expect_same(&quiet, chaos_run(jitter));
    host_load_start();
    expect_same(&quiet, chaos_run(NULL));
    host_load_end();
}

/* The RAND line a fresh chip prints with this seed. */
static void random_line(uint64_t seed, char *out, size_t size)
{
    S2wEmuConfig c = config(seed);
    Guest *g = guest_open_with(&c);

    boot(g);
    until(g, "RAND ", 3, "RAND\n");
    step(g, NULL);
    last_line(g, "RAND ", out, size);
    guest_close(g);
}

TEST(hardware_rng_follows_the_seed)
{
    char first[128];
    char again[128];
    char other[128];

    random_line(1, first, sizeof first);
    random_line(1, again, sizeof again);
    random_line(2, other, sizeof other);
    CHECK_MSG(strcmp(first, again) == 0, "%s vs %s", first, again);
    CHECK_MSG(strcmp(first, other) != 0, "%s", first);
}

/*
 * Two guests running at once (s2w_emu_start, then s2w_emu_finish) each get
 * exactly the rounds they get alone, whichever is waited for first.
 */
TEST(emulators_running_at_once_do_not_affect_each_other)
{
    Trace alone = chaos_run(NULL);
    size_t boot_rounds = alone.size() - 101; /* chaos_run: boot, CHAOS, 100 more */
    Guest *a = guest_open();
    Guest *b = guest_open();

    for (size_t i = 0; i < alone.size(); i++) {
        const char *input = i == boot_rounds ? "CHAOS\n" : NULL;

        step_begin(a, input, BUDGET);
        step_begin(b, input, BUDGET);
        if (i % 2 == 0) {
            step_end(a);
            step_end(b);
        } else {
            step_end(b);
            step_end(a);
        }
    }
    CHECK(contains(&a->link, "CHAOS ") && contains(&b->link, "CHAOS "));
    expect_same(&alone, take_trace(a));
    expect_same(&alone, take_trace(b));
    guest_close(a);
    guest_close(b);
}

/* Two software restarts, then a TIME reading. */
static Trace reboot_run(void)
{
    Guest *g = guest_open();
    Trace t;

    boot(g);
    until(g, "READY reason=3 boots=2\n", 300, "RESTART\n");
    until(g, "READY reason=3 boots=3\n", 300, "RESTART\n");
    until(g, "TIME ", 3, "TIME\n");
    step(g, NULL);
    CHECK_EQ(trace_last(&g->trace)->guest_resets, 2);
    t = take_trace(g);
    guest_close(g);
    return t;
}

TEST(guest_reboot_is_reproducible)
{
    Trace first = reboot_run();

    for (int i = 0; i < 4; i++) {
        expect_same(&first, reboot_run());
    }
    /* A reboot races QEMU's main thread against its CPU thread; load the host. */
    host_load_start();
    for (int i = 0; i < 4; i++) {
        expect_same(&first, reboot_run());
    }
    host_load_end();}

/* ---- reset, crash and abuse -------------------------------------------- */

TEST(panic_reboots_the_chip)
{
    Guest *g = guest_open();

    boot(g);
    until(g, "boots=2\n", 400, "ABORT\n");
    CHECK(contains(&g->console, "abort()"));
    CHECK_EQ(trace_last(&g->trace)->guest_resets, 1);
    guest_close(g);
}

TEST(power_cycle_gives_an_identical_fresh_chip)
{
    Guest *g = guest_open();
    Trace first;

    boot(g);
    first = g->trace;
    until(g, "RESTARTING\n", 3, "RESTART\n");
    power_cycle(g);
    g->trace.clear();
    g->link.clear();
    boot(g); /* boots=1 again: RTC memory was lost */
    check_same_trace(&first, &g->trace);
    guest_close(g);
}

/* Flash writes, a reboot, more writes, a power cycle, and one more write. */
static Trace flash_session(void)
{
    Guest *g = guest_open();
    Trace t;

    boot(g);
    until(g, "NVS 1\n", 60, "NVS\n");
    until(g, "NVS 2\n", 60, "NVS\n");
    until(g, "boots=2\n", 300, "RESTART\n");
    until(g, "NVS 3\n", 60, "NVS\n");
    power_cycle(g);
    t = take_trace(g);
    until(g, "boots=1\n", 300, NULL);
    until(g, "NVS 4\n", 60, "NVS\n");
    t.insert(t.end(), g->trace.begin(), g->trace.end());
    guest_close(g);
    return t;
}

TEST(flash_writes_last_a_match_but_never_leak_into_the_next)
{
    /*
     * A second emulator starting from the same image must count from 1 again,
     * and every flash operation must take the same guest time.
     */
    Trace first = flash_session();

    expect_same(&first, flash_session());
    host_load_start();
    expect_same(&first, flash_session());
    host_load_end();}

/* More output than a round may carry: the excess is dropped and counted. */
static Trace flood_run(void)
{
    Guest *g = guest_open();
    const S2wRound *r = NULL;
    Trace t;

    boot(g);
    step(g, "FLOOD\n");
    for (int i = 0; i < 10; i++) {
        /* Long rounds, so the guest can print more than a round may keep. */
        r = step_ticks(g, NULL, 10 * BUDGET);
        CHECK(r->uart1_len <= S2W_EMU_UART1_MAX);
        CHECK(r->console_len <= S2W_EMU_CONSOLE_MAX);
    }
    CHECK(r->uart1_dropped > 0);
    t = take_trace(g);
    guest_close(g);
    return t;
}

TEST(output_flood_is_bounded_and_reproducible)
{
    Trace first = flood_run();

    expect_same(&first, flood_run());}

/* ---- isolation and failures -------------------------------------------- */

/* The parent of `pid`, from /proc/PID/stat; -1 if it cannot be read. */
static pid_t parent_of(pid_t pid)
{
    char path[64];
    char stat[512];
    const char *after_name;
    size_t n;
    int ppid;
    FILE *f;

    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    f = fopen(path, "r");
    if (f == NULL) {
        return -1;
    }
    n = fread(stat, 1, sizeof stat - 1, f);
    fclose(f);
    stat[n] = '\0';
    /* "PID (NAME) STATE PPID ...", where NAME may itself contain ") ". */
    after_name = strrchr(stat, ')');
    if (after_name == NULL || sscanf(after_name + 1, " %*c %d", &ppid) != 1) {
        return -1;
    }
    return ppid;
}

static bool is_qemu(pid_t pid)
{
    char path[64];
    char name[64] = "";
    FILE *f;

    snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
    f = fopen(path, "r");
    if (f != NULL) {
        if (fgets(name, sizeof name, f) == NULL) {
            name[0] = '\0';
        }
        fclose(f);
    }
    return strncmp(name, "qemu-system", 11) == 0;
}

/*
 * Finds the QEMU process at or below `pid` (bwrap runs it as a grandchild);
 * 0 if there is none. Walks /proc, which every Linux kernel provides.
 */
static pid_t find_qemu(pid_t pid)
{
    struct dirent *entry;
    pid_t found = 0;
    DIR *proc;

    if (is_qemu(pid)) {
        return pid;
    }
    proc = opendir("/proc");
    if (proc == NULL) {
        return 0;
    }
    while (found == 0 && (entry = readdir(proc)) != NULL) {
        pid_t child = (pid_t)atoi(entry->d_name);

        if (child > 0 && parent_of(child) == pid) {
            found = find_qemu(child);
        }
    }
    closedir(proc);
    return found;
}

/* readlink() into a NUL-terminated buffer. */
static void read_link(const char *path, char *out, size_t size)
{
    ssize_t n = readlink(path, out, size - 1);

    CHECK_MSG(n > 0, "readlink %s: %s", path, strerror(errno));
    out[n] = '\0';
}

/* Inspects the running QEMU from outside, through /proc. */
TEST(qemu_runs_without_network_filesystem_or_spawn_access)
{
    char path[PATH_MAX * 2];
    char binary[PATH_MAX];
    char ours[128];
    char theirs[128];
    char line[256];
    int seccomp = -1;
    Guest *g;
    pid_t qemu;
    FILE *f;

    if (sandbox == NULL) {
        SKIP("the bubblewrap sandbox is not available on this machine");
    }
    /* The emulator mounts QEMU at its real path, which may differ through a symlink. */
    CHECK_MSG(realpath(S2W_DEFAULT_QEMU, binary) != NULL, "%s: %s", S2W_DEFAULT_QEMU,
              strerror(errno));
    g = guest_open();
    step(g, NULL);
    qemu = find_qemu(s2w_emu_pid(g->emu));
    CHECK(qemu > 0);

    snprintf(path, sizeof path, "/proc/%d/ns/net", (int)qemu);
    read_link(path, theirs, sizeof theirs);
    read_link("/proc/self/ns/net", ours, sizeof ours);
    CHECK_MSG(strcmp(ours, theirs) != 0, "shares network namespace %s", ours);

    snprintf(path, sizeof path, "/proc/%d/status", (int)qemu);
    f = fopen(path, "r");
    CHECK(f != NULL);
    while (fgets(line, sizeof line, f) != NULL) {
        sscanf(line, "Seccomp: %d", &seccomp);
    }
    fclose(f);
    CHECK_EQ(seccomp, 2);

    /* The sandbox's root is readable: the QEMU binary is there... */
    snprintf(path, sizeof path, "/proc/%d/root%s", (int)qemu, binary);
    CHECK_MSG(access(path, F_OK) == 0, "%s: %s", path, strerror(errno));
    /* ...but the repository and the user's home are not mounted. */
    CHECK(access(S2W_SOURCE_DIR "/README.md", F_OK) == 0);
    snprintf(path, sizeof path, "/proc/%d/root%s/README.md", (int)qemu, S2W_SOURCE_DIR);
    CHECK_MSG(access(path, F_OK) != 0 && errno == ENOENT, "%s: %s", path, strerror(errno));
    guest_close(g);
}

TEST(semihosting_does_not_reach_the_host)
{
    Guest *g = guest_open();

    boot(g);
    /* Unhandled, the sequence is an ordinary breakpoint: panic and reboot. */
    until(g, "boots=2\n", 400, "SEMIHOST\n");
    CHECK(contains(&g->console, "Breakpoint"));
    CHECK(!contains(&g->link, "SEMIHOST handled"));
    guest_close(g);
}

TEST(bad_arguments_leave_the_emulator_running)
{
    static char big[S2W_EMU_MAX_INPUT + 1];
    Guest *g = guest_open();
    int rc;

    boot(g);
    rc = s2w_emu_run(g->emu, 0, NULL, 0, &g->round);
    CHECK_MSG(rc == S2W_EMU_BAD_ARGUMENT, "zero ticks: %d", rc);
    rc = s2w_emu_run(g->emu, S2W_EMU_MAX_TICKS + 1, NULL, 0, &g->round);
    CHECK_MSG(rc == S2W_EMU_BAD_ARGUMENT, "too many ticks: %d", rc);
    memset(big, 'x', sizeof big);
    rc = s2w_emu_run(g->emu, BUDGET, big, sizeof big, &g->round);
    CHECK_MSG(rc == S2W_EMU_BAD_ARGUMENT, "too much input: %d", rc);
    rc = s2w_emu_finish(g->emu, &g->round);
    CHECK_MSG(rc == S2W_EMU_BAD_ARGUMENT, "finish with no run under way: %d", rc);
    step_begin(g, NULL, BUDGET);
    rc = s2w_emu_start(g->emu, BUDGET, NULL, 0);
    CHECK_MSG(rc == S2W_EMU_BAD_ARGUMENT, "a second start: %d", rc);
    rc = s2w_emu_run(g->emu, BUDGET, NULL, 0, &g->round);
    CHECK_MSG(rc == S2W_EMU_BAD_ARGUMENT, "run during a run: %d", rc);
    step_end(g);
    /* Nothing ran: the next round follows on from the last good one. */
    CHECK_EQ(until(g, "PONG still here\n", 3, "PING still here\n"), 1);
    guest_close(g);
}

/* QEMU killed from outside must surface as S2W_EMU_FAILED, not a hang. */
TEST(dead_emulator_is_reported_not_hidden)
{
    Guest *g = guest_open();
    pid_t qemu;
    int rc;

    step(g, NULL);
    qemu = find_qemu(s2w_emu_pid(g->emu));
    CHECK(qemu > 0); /* kill(0, ...) would signal this whole process group */
    kill(qemu, SIGKILL);
    rc = s2w_emu_run(g->emu, BUDGET, NULL, 0, &g->round);
    CHECK_MSG(rc == S2W_EMU_FAILED, "%d", rc);
    CHECK(strstr(s2w_emu_error(g->emu), "exited unexpectedly") != NULL);
    guest_close(g);
}

TEST(host_watchdog_abandons_a_stuck_run)
{
    S2wEmuConfig c = config(1);
    Guest *g;
    int rc;

    /*
     * Wide enough for any normal round on a loaded host, and far shorter than
     * the 2^32 instructions requested below can take.
     */
    c.host_timeout_ms = 2000;
    g = guest_open_with(&c);
    boot(g);
    step(g, "SPIN\n");
    rc = s2w_emu_run(g->emu, 1ull << 32, NULL, 0, &g->round);
    CHECK_MSG(rc == S2W_EMU_FAILED, "%d", rc);
    CHECK(strstr(s2w_emu_error(g->emu), "watchdog") != NULL);
    guest_close(g);
}

/* A shell script named .elf is refused before esptool even runs. */
TEST(non_riscv_input_is_rejected)
{
    char bogus[PATH_MAX];
    char output[PATH_MAX];
    char error[8192];
    S2wImageInputs in;
    FILE *f;

    scratch_path(bogus, sizeof bogus, "bogus.elf");
    scratch_path(output, sizeof output, "bogus.bin");
    f = fopen(bogus, "w");
    CHECK(f != NULL);
    fputs("#!/bin/sh\necho not firmware\n", f);
    fclose(f);
    in = probe_inputs(bogus);
    CHECK(s2w_build_flash_image(&in, output, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "not a 32-bit RISC-V ELF") != NULL, "%s", error);
}

/* Python looks there first for `-m esptool`; see flash_image.cpp. */
TEST(an_esptool_in_the_current_folder_is_never_run)
{
    S2wImageInputs in = probe_inputs(S2W_PROBE_BUILD "/m1_probe.elf");
    char dir[PATH_MAX];
    char planted[PATH_MAX];
    char output[PATH_MAX];
    char error[8192];
    FILE *f;

    scratch_path(dir, sizeof dir, "entries");
    scratch_path(planted, sizeof planted, "entries/esptool.py");
    scratch_path(output, sizeof output, "entry.bin");
    CHECK(mkdir(dir, 0700) == 0);
    f = fopen(planted, "w");
    CHECK(f != NULL);
    fputs("raise SystemExit('the planted esptool.py ran')\n", f);
    fclose(f);
    CHECK(chdir(dir) == 0);
    CHECK_MSG(s2w_build_flash_image(&in, output, error, sizeof error) == 0, "%s", error);
}

/* ---- the s2w-emu tool -------------------------------------------------- */

/*
 * Starts s2w-emu on the probe firmware for `rounds` rounds, with `input` sent before
 * round 30, `tmp` as its $TMPDIR and its output in `log`. Like a shell, it puts the tool in
 * a process group of its own.
 */
static pid_t tool_start(const char *tmp, const char *log, const char *rounds, const char *input)
{
    const char *argv[] = {S2W_EMU_TOOL, "--elf", S2W_PROBE_BUILD "/m1_probe.elf", "--console",
                          "--rounds", rounds, "--send", input,
                          sandbox == NULL ? "--no-sandbox" : NULL, NULL};
    pid_t pid = fork();

    CHECK(pid >= 0);
    if (pid == 0) {
        setpgid(0, 0);
        signal(SIGINT, SIG_DFL); /* it is ignored where the tests run in the background */
        setenv("TMPDIR", tmp, 1);
        if (freopen(log, "w", stdout) != NULL && dup2(STDOUT_FILENO, STDERR_FILENO) >= 0) {
            execv(argv[0], (char *const *)argv);
        }
        _exit(127);
    }
    setpgid(pid, pid); /* whichever of the two comes first */
    return pid;
}

/* All that the tool wrote. */
static Text tool_output(const char *log)
{
    FILE *f = fopen(log, "rb");
    char buf[4096];
    Text text;
    size_t n;

    CHECK(f != NULL);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        text_append(&text, buf, n);
    }
    fclose(f);
    return text;
}

TEST(ctrl_c_leaves_no_files_behind)
{
    char tmp[PATH_MAX];
    char log[PATH_MAX];
    char work[PATH_MAX + 16];
    bool running = false;
    int status = 0;
    glob_t found;
    pid_t pid;
    Text out;

    scratch_path(tmp, sizeof tmp, "tmp");
    scratch_path(log, sizeof log, "log");
    CHECK(mkdir(tmp, 0700) == 0);
    pid = tool_start(tmp, log, "1000000000", "30:PING hi");

    /* Once the emulator's folder is there, give it time to run some rounds. */
    snprintf(work, sizeof work, "%s/s2w-emu-*", tmp);
    for (int i = 0; i < 6000 && !running && waitpid(pid, &status, WNOHANG) == 0; i++) {
        usleep(10000);
        running = glob(work, 0, NULL, &found) == 0;
        if (running) {
            globfree(&found);
        }
    }
    usleep(500000);
    kill(-pid, running ? SIGINT : SIGKILL); /* a terminal sends it to the whole group */
    waitpid(pid, &status, 0);
    out = tool_output(log);
    CHECK_MSG(running, "no emulator was started:\n%.*s", (int)out.size(), out.data());
    CHECK_MSG(WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "status %#x", status);
    CHECK_MSG(contains(&out, "s2w-emu: stopped\n"), "%.*s", (int)out.size(), out.data());
    CHECK_MSG(rmdir(tmp) == 0, "files are left in %s", tmp);
}

/*
 * The probe sends back what follows PING: here the sequence that fills a terminal's
 * clipboard, then a tab, an 8-bit control character and a carriage return.
 */
TEST(what_the_firmware_prints_cannot_command_the_terminal)
{
    char tmp[PATH_MAX];
    char log[PATH_MAX];
    int status = 0;
    pid_t pid;
    Text out;

    scratch_path(tmp, sizeof tmp, "tmp");
    scratch_path(log, sizeof log, "log");
    CHECK(mkdir(tmp, 0700) == 0);
    pid = tool_start(tmp, log, "40", "30:PING \x1b]52;c;aGk=\x07\tok\x9b\r.");
    waitpid(pid, &status, 0);
    out = tool_output(log);
    CHECK_MSG(status == 0, "status %#x:\n%.*s", status, (int)out.size(), out.data());
    CHECK_MSG(contains(&out, "uart1: PONG \\x1b]52;c;aGk=\\x07\tok\\x9b\\x0d.\n"), "%.*s",
              (int)out.size(), out.data());
    /* The console ends its lines with \r\n; they still print as they always did. */
    CHECK_MSG(contains(&out, "uart0: probe: console alive\n"), "%.*s", (int)out.size(),
              out.data());
    for (size_t i = 0; i < out.size(); i++) {
        unsigned char c = (unsigned char)out[i];

        CHECK_MSG(c == '\n' || c == '\t' || (c >= 0x20 && c <= 0x7e), "byte %zu is %#x", i, c);
    }
}

/* Every test, in run order. CMake registers each TEST() name with CTest. */
static const TestCase tests[] = {
    TEST_ENTRY(boot_and_uart_roundtrip),
    TEST_ENTRY(large_input_arrives_complete_and_in_order),
    TEST_ENTRY(infinite_loop_is_stopped_at_exactly_the_budget),
    TEST_ENTRY(lockup_with_interrupts_disabled_is_still_stopped),
    TEST_ENTRY(sleeping_consumes_ticks_but_not_instructions),
    TEST_ENTRY(background_tasks_share_one_budget),
    TEST_ENTRY(instruction_count_matches_independent_plugin),
    TEST_ENTRY(preemptive_workload_is_reproducible_under_host_noise),
    TEST_ENTRY(hardware_rng_follows_the_seed),
    TEST_ENTRY(emulators_running_at_once_do_not_affect_each_other),
    TEST_ENTRY(guest_reboot_is_reproducible),
    TEST_ENTRY(panic_reboots_the_chip),
    TEST_ENTRY(power_cycle_gives_an_identical_fresh_chip),
    TEST_ENTRY(flash_writes_last_a_match_but_never_leak_into_the_next),
    TEST_ENTRY(output_flood_is_bounded_and_reproducible),
    TEST_ENTRY(qemu_runs_without_network_filesystem_or_spawn_access),
    TEST_ENTRY(semihosting_does_not_reach_the_host),
    TEST_ENTRY(bad_arguments_leave_the_emulator_running),
    TEST_ENTRY(dead_emulator_is_reported_not_hidden),
    TEST_ENTRY(host_watchdog_abandons_a_stuck_run),
    TEST_ENTRY(non_riscv_input_is_rejected),
    TEST_ENTRY(an_esptool_in_the_current_folder_is_never_run),
    TEST_ENTRY(ctrl_c_leaves_no_files_behind),
    TEST_ENTRY(what_the_firmware_prints_cannot_command_the_terminal),
};

int main(int argc, char **argv)
{
    char error[2048];

    /* Built once here, so forked tests share it. */
    flash_image();

    /* Without a working sandbox the tests still run; the isolation test skips. */
    if (s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof error) == S2W_EMU_OK) {
        sandbox = S2W_DEFAULT_BWRAP;
    } else {
        printf("note: running QEMU without the sandbox: %s\n", error);
    }
    return test_main(argc, argv, tests, (int)(sizeof tests / sizeof tests[0]));
}
