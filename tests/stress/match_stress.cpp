/*
 * Plays the same match many times, several at once to load the host, and
 * counts the matches that differ from the first in any round.
 *
 *   match_stress [runs] [parallel matches] [seed] [race | sabotage | crowd]
 *
 * race (the default): the explorer races the wall follower (firmware/examples)
 * in a 9 x 9 maze with one path. sabotage: two saboteurs, in a 9 x 9 maze with
 * loops, using all four abilities on each other. crowd: eight robots, three
 * saboteurs among explorers and wall followers, in an 11 x 11 maze with loops.
 *
 * Each match runs its robots' emulators at the same time, so `parallel`
 * matches keep robots x parallel QEMU processes busy. What is compared: every
 * round's report digest for every robot (instructions, virtual time and all
 * output) and the final world. Exit status: 0 if every match was identical,
 * 1 if any differed, 2 if an emulator or the setup failed.
 */
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include "s2w/emu/flash_image.h"
#include "s2w/emu/stop.h"
#include "s2w/match/match.h"

/* One match: a digest per robot per round, then the world's. */
typedef std::vector<uint64_t> Fingerprint;

/* Set up before the worker threads start; read-only afterwards. */
static char flash[S2W_MAX_ROBOTS][PATH_MAX];
static S2wMatchConfig config;
static Fingerprint reference;
static int total_runs;

/* Shared between the worker threads, under `lock`. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int next_run;
static int diverged;
static int failed;

/* Plays the match once. False if an emulator failed, as they all do on Ctrl-C. */
static bool play_once(Fingerprint *out) {
    S2wMatchRound *log = (S2wMatchRound *)malloc(sizeof *log);
    char error[4096];
    S2wMatch *m;
    int rc;

    out->clear();
    m = s2w_match_open(&config, error, sizeof error);
    if (m == NULL || log == NULL) {
        printf("  the match did not start: %s\n", m == NULL ? error : "out of memory");
        free(log);
        return false;
    }
    rc = s2w_match_boot(m, log);
    while (rc == S2W_MATCH_OK) {
        for (int i = 0; i < config.robot_count; i++)
            out->push_back(log->robot[i].ran ? s2w_round_digest(log->robot[i].report) : 0);
        if (s2w_match_over(m))
            break;
        rc = s2w_match_round(m, log);
    }
    if (rc != S2W_MATCH_OK)
        printf("  the match failed: %s\n", s2w_match_error(m));
    /* A match goes on without the robot, but here that says nothing about determinism. */
    for (int i = 0; i < config.robot_count && rc == S2W_MATCH_OK; i++) {
        S2wMatchRobotStats s;

        s2w_match_robot_stats(m, i, &s);
        if (s.failed_round >= 0) {
            printf("  robot %d's emulator failed: %s\n", i, s2w_match_robot_error(m, i));
            rc = S2W_MATCH_FAILED;
        }
    }
    out->push_back(s2w_world_digest(s2w_match_world(m)));
    s2w_match_close(m);
    free(log);
    return rc == S2W_MATCH_OK;
}

/* One thread: plays matches until none are left and compares each with the reference. */
static void *worker(void *arg) {
    Fingerprint mine;

    (void)arg;
    for (;;) {
        int run;
        size_t i;

        pthread_mutex_lock(&lock);
        run = next_run++;
        pthread_mutex_unlock(&lock);
        if (run >= total_runs || s2w_stop_asked())
            break;
        if (!play_once(&mine)) {
            pthread_mutex_lock(&lock);
            failed++;
            pthread_mutex_unlock(&lock);
            continue;
        }
        for (i = 0; i < mine.size() && i < reference.size(); i++)
            if (mine[i] != reference[i])
                break;
        if (i == mine.size() && i == reference.size())
            continue;
        printf("  match %d differs from round %zu (robot %zu)\n", run,
               i / config.robot_count, i % config.robot_count);
        pthread_mutex_lock(&lock);
        diverged++;
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

int main(int argc, char **argv) {
#define S2W_EXAMPLE(name) S2W_SOURCE_DIR "/firmware/examples/" name "/build/" name ".elf"
    static const char *const race[] = {S2W_EXAMPLE("explorer"), S2W_EXAMPLE("wall_follower")};
    static const char *const sabotage[] = {S2W_EXAMPLE("saboteur"), S2W_EXAMPLE("saboteur")};
    static const char *const crowd[] = {
        S2W_EXAMPLE("saboteur"),      S2W_EXAMPLE("explorer"), S2W_EXAMPLE("wall_follower"),
        S2W_EXAMPLE("saboteur"),      S2W_EXAMPLE("explorer"), S2W_EXAMPLE("wall_follower"),
        S2W_EXAMPLE("saboteur"),      S2W_EXAMPLE("explorer"),
    };
#undef S2W_EXAMPLE
    const char *pair = argc > 4 ? argv[4] : "race";
    const char *const *elves = strcmp(pair, "sabotage") == 0 ? sabotage
                               : strcmp(pair, "crowd") == 0  ? crowd
                                                             : race;
    int robots = elves == crowd ? 8 : 2;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    int jobs = argc > 2 ? atoi(argv[2]) : (int)(cpus > 1 ? cpus / 2 : 1);
    const char *tmp = getenv("TMPDIR");
    std::vector<pthread_t> threads;
    char error[8192];
    int status = 0;

    total_runs = argc > 1 ? atoi(argv[1]) : 24;
    if (total_runs < 1 || jobs < 1 ||
        (strcmp(pair, "race") != 0 && strcmp(pair, "sabotage") != 0 &&
         strcmp(pair, "crowd") != 0)) {
        fprintf(stderr, "usage: match_stress [runs] [parallel matches] [seed]"
                        " [race | sabotage | crowd]\n");
        return 2;
    }
    if (tmp == NULL || tmp[0] == '\0')
        tmp = "/tmp";

    s2w_match_config_init(&config);
    config.seed = argc > 3 ? strtoull(argv[3], NULL, 10) : 2;
    config.world.maze.width = elves == crowd ? 11 : 9;
    config.world.maze.height = elves == crowd ? 11 : 9;
    config.world.maze.loop_percent = elves == race ? 0 : 10;
    config.robot_count = robots;
    config.emu.qemu = S2W_DEFAULT_QEMU;
    config.emu.rom_dir = S2W_DEFAULT_ROM_DIR;
    config.emu.host_timeout_ms = 5 * 60 * 1000;
    if (s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof error) == S2W_EMU_OK)
        config.emu.bwrap = S2W_DEFAULT_BWRAP;
    else
        printf("note: running QEMU without the sandbox: %s\n", error);
    s2w_stop_catch(); /* a stress run stopped by Ctrl-C must not fill /tmp */
    for (int i = 0; i < robots; i++) {
        S2wImageInputs in;

        snprintf(flash[i], sizeof flash[i], "%s/s2w-match-stress-%d-%d.bin", tmp, (int)getpid(),
                 i);
        in.app_elf = elves[i];
        in.bootloader = S2W_DEFAULT_BOOTLOADER;
        in.partition_table = S2W_DEFAULT_PARTITION_TABLE;
        in.python = S2W_DEFAULT_ESPTOOL_PYTHON;
        if (s2w_build_flash_image(&in, flash[i], error, sizeof error) != 0) {
            fprintf(stderr, "match_stress: %s: %s\n", elves[i], error);
            return 2;
        }
        config.flash[i] = flash[i];
    }

    /* The reference: the robots of each round run one after the other, alone on the host. */
    config.sequential = true;
    if (!play_once(&reference)) {
        status = 2;
    } else {
        config.sequential = false;
        for (int j = 0; j < jobs; j++) {
            pthread_t thread;

            if (pthread_create(&thread, NULL, worker, NULL) != 0)
                break;
            threads.push_back(thread);
        }
        for (size_t j = 0; j < threads.size(); j++)
            pthread_join(threads[j], NULL);
        printf("%d of %d matches differed (%s, %zu at once, %zu rounds each, seed %" PRIu64 ")",
               diverged, total_runs, pair, threads.size(),
               (reference.size() - 1) / robots - 1,
               config.seed);
        if (failed > 0)
            printf(", %d failed", failed);
        printf("\n");
        if (failed > 0 || threads.empty())
            status = 2;
        else if (diverged > 0)
            status = 1;
    }
    for (int i = 0; i < robots; i++)
        unlink(flash[i]);
    s2w_stop_release();
    return status;
}
