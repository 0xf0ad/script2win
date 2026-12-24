/*
 * Runs one schedule-sensitive workload many times, in parallel to load the
 * host, and counts how often the result differs from the first run.
 *
 *   determinism_stress [runs] [parallel jobs] [rounds per run]
 *
 * A single passing test does not show much for a race that fires one time in
 * fifty; this is the tool for measuring that rate. Exit status: 0 if every run
 * matched, 1 if any diverged, 2 if the emulator failed.
 */
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include "s2w/emu/emulator.h"
#include "s2w/emu/flash_image.h"
#include "s2w/emu/stop.h"

#define BUDGET 100000
#define WORKLOAD_ROUND 30 /* comfortably after boot for the probe firmware */

/* What a run keeps of each round: the digest decides, the rest explains. */
typedef struct {
    uint64_t instructions;
    uint64_t vtime_ns;
    uint64_t digest;
    uint32_t guest_resets;
} Summary;

/* Set up before the worker threads start; read-only afterwards. */
static char flash[PATH_MAX];
static int total_runs;
static int rounds;
static const char *workload;
static std::vector<Summary> reference;
static const char *sandbox; /* bwrap, or NULL where it cannot work */

/* Shared between the worker threads, under `lock`. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int next_run;
static int diverged;
static int failed;

/* Runs the workload once, one summary per round. False if the emulator failed. */
static bool run_once(Summary *out)
{
    S2wRound *round = (S2wRound *)malloc(sizeof *round);
    char error[4096];
    S2wEmuConfig c;
    S2wEmu *emu;
    bool ok = true;

    if (round == NULL) {
        printf("  out of memory\n");
        return false;
    }
    s2w_emu_config_init(&c);
    c.qemu = S2W_DEFAULT_QEMU;
    c.rom_dir = S2W_DEFAULT_ROM_DIR;
    c.flash = flash;
    c.seed = 1;
    c.bwrap = sandbox;
    c.host_timeout_ms = 5 * 60 * 1000;
    emu = s2w_emu_open(&c, error, sizeof error);
    if (emu == NULL) {
        printf("  emulator failed to start: %s\n", error);
        free(round);
        return false;
    }
    for (int i = 0; i < rounds; i++) {
        const char *input = i + 1 == WORKLOAD_ROUND ? workload : "";

        if (s2w_emu_run(emu, BUDGET, input, strlen(input), round) != S2W_EMU_OK) {
            printf("  emulator failed in round %d: %s\n", i + 1, s2w_emu_error(emu));
            ok = false;
            break;
        }
        out[i].instructions = round->instructions;
        out[i].vtime_ns = round->vtime_ns;
        out[i].digest = s2w_round_digest(round);
        out[i].guest_resets = round->guest_resets;
    }
    s2w_emu_close(emu);
    free(round);
    return ok;
}

/*
 * One thread: takes run numbers until none are left, compares each run with
 * the reference, and prints the first round that differs.
 */
static void *worker(void *arg)
{
    std::vector<Summary> mine((size_t)rounds);

    (void)arg;
    for (;;) {
        int run;

        pthread_mutex_lock(&lock);
        run = next_run++;
        pthread_mutex_unlock(&lock);
        if (run >= total_runs || s2w_stop_asked()) {
            break;
        }
        if (!run_once(mine.data())) {
            pthread_mutex_lock(&lock);
            failed++;
            pthread_mutex_unlock(&lock);
            continue;
        }
        for (int i = 0; i < rounds; i++) {
            const Summary *a = &mine[i];
            const Summary *b = &reference[i];

            if (a->digest == b->digest) {
                continue;
            }
            printf("  diverged at round %d: instructions %" PRIu64 "/%" PRIu64
                   ", vtime %" PRIu64 "/%" PRIu64 ", resets %" PRIu32 "/%" PRIu32 "\n",
                   i + 1, a->instructions, b->instructions, a->vtime_ns, b->vtime_ns,
                   a->guest_resets, b->guest_resets);
            pthread_mutex_lock(&lock);
            diverged++;
            pthread_mutex_unlock(&lock);
            break;
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    static const char *const workloads[] = {"CHAOS\n", "SLEEP 20\n", NULL};
    std::vector<pthread_t> threads;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    int jobs = argc > 2 ? atoi(argv[2]) : (int)cpus;
    const char *tmp = getenv("TMPDIR");
    char error[8192];
    S2wImageInputs in;
    int status = 0;

    total_runs = argc > 1 ? atoi(argv[1]) : 50;
    rounds = argc > 3 ? atoi(argv[3]) : 130;
    if (total_runs < 1 || jobs < 1 || rounds < WORKLOAD_ROUND) {
        fprintf(stderr, "usage: determinism_stress [runs] [jobs] [rounds >= %d]\n",
                WORKLOAD_ROUND);
        return 2;
    }

    if (tmp == NULL || tmp[0] == '\0') {
        tmp = "/tmp";
    }
    snprintf(flash, sizeof flash, "%s/s2w-stress-%d.bin", tmp, (int)getpid());
    in.app_elf = S2W_PROBE_BUILD "/m1_probe.elf";
    in.bootloader = S2W_PROBE_BUILD "/bootloader/bootloader.bin";
    in.partition_table = S2W_PROBE_BUILD "/partition_table/partition-table.bin";
    in.python = S2W_DEFAULT_ESPTOOL_PYTHON;
    s2w_stop_catch(); /* a stress run stopped by Ctrl-C must not fill /tmp */
    if (s2w_build_flash_image(&in, flash, error, sizeof error) != 0) {
        fprintf(stderr, "determinism_stress: %s\n", error);
        return 2;
    }
    reference.resize((size_t)rounds);
    if (s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof error) == S2W_EMU_OK) {
        sandbox = S2W_DEFAULT_BWRAP;
    } else {
        printf("note: running QEMU without the sandbox: %s\n", error);
    }

    /* Per workload: one reference run, then `total_runs` compared with it. */
    for (int w = 0; workloads[w] != NULL && !s2w_stop_asked(); w++) {
        int started;

        workload = workloads[w];
        next_run = 0;
        diverged = 0;
        failed = 0;
        if (!run_once(reference.data())) {
            status = 2;
            break;
        }
        threads.clear();
        for (int j = 0; j < jobs; j++) {
            pthread_t thread;

            if (pthread_create(&thread, NULL, worker, NULL) != 0) {
                break;
            }
            threads.push_back(thread);
        }
        for (size_t j = 0; j < threads.size(); j++) {
            pthread_join(threads[j], NULL);
        }
        started = (int)threads.size();
        printf("%.*s: %d of %d runs diverged (%d in parallel, %d rounds)",
               (int)strlen(workload) - 1, workload, diverged, total_runs, started, rounds);
        if (failed > 0) {
            printf(", %d runs failed", failed);
        }
        printf("\n");
        fflush(stdout);
        if (failed > 0 || started == 0) {
            status = 2;
        } else if (diverged > 0 && status == 0) {
            status = 1;
        }
    }
    unlink(flash);
    s2w_stop_release();
    return status;
}
