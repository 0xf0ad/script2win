/*
 * s2w-match: real ESP32-C3 firmware drives robots through a maze.
 *
 *   s2w-match --elf firmware/examples/explorer/build/explorer.elf --seed 7
 *
 * Builds a flash image from each ELF, boots one emulator per robot, plays
 * rounds until no robot can still arrive (each has reached the station or
 * run out of energy) or the round limit, and prints the maze, the result
 * and, on request, every round. Settings come from the defaults, then
 * --config, then the other options. --record writes a replay
 * (docs/replay.md).
 */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include "s2w/emu/flash_image.h"
#include "s2w/match/config.h"
#include "s2w/match/match.h"
#include "s2w/match/replay.h"

static const char usage[] =
    "usage: s2w-match --elf ROBOT.elf [--elf ROBOT2.elf ...] [options]\n"
    "       s2w-match [options] --print-config\n"
    "  --elf FILE          a robot's firmware; one per robot, up to 8, in slot order\n"
    "  --config FILE       match settings in TOML (see configs/default.toml)\n"
    "  --print-config      print the settings in effect as TOML, and stop\n"
    "  --seed N            maze, sensor noise and guest RNG seed (default 1)\n"
    "  --size WxH          maze sides from 3 to 255 (default 15x15)\n"
    "  --loops P           percent of extra walls removed, 0 to 100 (default 10)\n"
    "  --noise MM          distance sensor noise (default 10)\n"
    "  --move-rounds N     rounds per cell (default 4)\n"
    "  --turn-rounds N     rounds per quarter turn (default 2)\n"
    "  --rounds N          give up after N rounds (default 2000)\n"
    "  --budget N          ticks (instruction slots) per robot per round (default 100000)\n"
    "  --boot-ticks N      ticks to boot before round 1 (default 4000000)\n"
    "  --battery N         energy units in a full battery; 0 for none (default 100000000)\n"
    "  --no-abilities      switch the four abilities off: a pure race\n"
    "  --sequential        run the robots of a round one after another, not at once\n"
    "  --trace             print every round: the lines sent and the requests read\n"
    "  --console           print each robot's console (UART0)\n"
    "  --record FILE       write a replay of the match (JSON Lines; see docs/replay.md)\n"
    "  --record-console N  keep up to N bytes of each robot's console per round (default 2048)\n"
    "  --no-sandbox        run QEMU without bubblewrap (its seccomp filter stays on)\n"
    "  --qemu PATH  --rom-dir PATH  --bootloader PATH  --partition-table PATH\n"
    "  --esptool-python PATH   python that has esptool installed\n";

static const char *const action_names[] = {"forward", "backward", "turn left", "turn right",
                                           "stop"};
static const char *const result_names[] = {"none",      "ok",          "busy",     "bumped",
                                           "blocked",   "invalid",     "(pending)", "unavailable",
                                           "no energy", "cooldown",    "missed",   "out of range"};

typedef struct {
    std::vector<const char *> elves;
    const char *qemu;
    const char *rom_dir;
    const char *bootloader;
    const char *partition_table;
    const char *python;
    S2wMatchConfig match; /* the settings; paths and flash images are added later */
    bool print_config;
    bool trace;
    bool console;
    bool sandbox;
    const char *record;       /* NULL: no replay */
    uint32_t record_console;
} Options;

/* Collects one robot's console and prints it a complete line at a time. */
typedef struct {
    char data[512];
    size_t len;
} LineBuffer;

/* A whole non-negative decimal number. */
static bool parse_number(const char *text, uint64_t *value) {
    char *end;

    if (!isdigit((unsigned char)text[0]))   return false;
    errno = 0;
    *value = strtoull(text, &end, 10);
    return errno == 0 && *end == '\0';
}

static bool parse_int(const char *text, int *value) {
    uint64_t v;

    if (!parse_number(text, &v) || v > INT_MAX)   return false;
    *value = (int)v;
    return true;
}

static int bad_usage(void) {
    fputs(usage, stderr);
    return 2;
}

/* Returns 0, or the exit status after printing what is wrong. */
static int parse_args(int argc, char **argv, Options *o) {
    S2wMatchConfig *m = &o->match;
    char error[512];

    o->qemu = S2W_DEFAULT_QEMU;
    o->rom_dir = S2W_DEFAULT_ROM_DIR;
    o->bootloader = S2W_DEFAULT_BOOTLOADER;
    o->partition_table = S2W_DEFAULT_PARTITION_TABLE;
    o->python = S2W_DEFAULT_ESPTOOL_PYTHON;
    s2w_match_config_init(m);
    o->print_config = false;
    o->trace = false;
    o->console = false;
    o->sandbox = true;
    o->record = NULL;
    o->record_console = 2048;

    /* The file first, wherever it is given, so the other options override it. */
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--config") != 0)   continue;
        if (s2w_match_config_load(m, argv[i + 1], error, sizeof error) != 0) {
            fprintf(stderr, "s2w-match: %s\n", error);
            return 2;
        }
    }

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;
        uint64_t n = 0;
        bool ok = true;

        if (!strcmp(a, "--trace"))         { o->trace = true;         continue; }
        if (!strcmp(a, "--console"))       { o->console = true;       continue; }
        if (!strcmp(a, "--no-sandbox"))    { o->sandbox = false;      continue; }
        if (!strcmp(a, "--sequential"))    { m->sequential = true;    continue; }
        if (!strcmp(a, "--no-abilities")) {
            for (int k = S2W_SPEAKER; k < S2W_ABILITY_COUNT; k++)
                m->world.ability[k].enabled = false;
            continue;
        }
        if (!strcmp(a, "--print-config"))  { o->print_config = true;  continue; }
        if (i + 1 >= argc)                 return bad_usage();

        v = argv[++i];
        if      (!strcmp(a, "--config"))           continue; /* loaded above */
        else if (!strcmp(a, "--elf"))              o->elves.push_back(v);
        else if (!strcmp(a, "--qemu"))             o->qemu = v;
        else if (!strcmp(a, "--rom-dir"))          o->rom_dir = v;
        else if (!strcmp(a, "--bootloader"))       o->bootloader = v;
        else if (!strcmp(a, "--partition-table"))  o->partition_table = v;
        else if (!strcmp(a, "--esptool-python"))   o->python = v;
        else if (!strcmp(a, "--record"))           o->record = v;
        else if (!strcmp(a, "--record-console")) { ok = parse_number(v, &n) && n <= UINT32_MAX; o->record_console = (uint32_t)n; }
        else if (!strcmp(a, "--seed"))             ok = parse_number(v, &m->seed);
        else if (!strcmp(a, "--rounds"))         { ok = parse_number(v, &n) && n <= UINT32_MAX; m->max_rounds = (uint32_t)n; }
        else if (!strcmp(a, "--budget"))           ok = parse_number(v, &m->round_ticks);
        else if (!strcmp(a, "--boot-ticks"))       ok = parse_number(v, &m->boot_ticks);
        else if (!strcmp(a, "--battery"))        { ok = parse_number(v, &n) && n <= INT32_MAX; m->world.energy.battery = (int64_t)n; }
        else if (!strcmp(a, "--size"))             ok = sscanf(v, "%dx%d", &m->world.maze.width, &m->world.maze.height) == 2;
        else if (!strcmp(a, "--loops"))            ok = parse_int(v, &m->world.maze.loop_percent);
        else if (!strcmp(a, "--noise"))            ok = parse_int(v, &m->world.distance_noise_mm);
        else if (!strcmp(a, "--move-rounds"))      ok = parse_int(v, &m->world.move_rounds);
        else if (!strcmp(a, "--turn-rounds"))      ok = parse_int(v, &m->world.turn_rounds);
        else                                       return bad_usage();

        if (!ok) {
            fprintf(stderr, "s2w-match: bad value for %s: %s\n", a, v);
            return 2;
        }
    }
    if (o->print_config)   return 0;
    if (o->elves.empty() || o->elves.size() > S2W_MAX_ROBOTS)   return bad_usage();
    return 0;
}

/* Prints each complete line of `text`, tagged; a partial line waits in `b`. */
static void print_lines(uint32_t round, int robot, LineBuffer *b, const char *text, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = text[i];

        if (c == '\n' || b->len == sizeof b->data - 1) {
            b->data[b->len] = '\0';
            printf("[round %" PRIu32 "] robot %d console: %s\n", round, robot, b->data);
            b->len = 0;
            if (c == '\n')   continue;
        }
        if (c != '\r')   b->data[b->len++] = c;
    }
}

/* One robot's round under --trace: what it was sent, what it asked for, what happened. */
static void print_trace(uint32_t round, int robot, const S2wRobotRound *r) {
    const S2wRequests *q = &r->requests;
    const char *p = r->input;
    const char *end = r->input + r->input_len;

    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        int n = (int)((nl != NULL ? nl : end) - p);

        printf("[round %" PRIu32 "] robot %d <- %.*s\n", round, robot, n, p);
        p += n + 1;
    }
    printf("[round %" PRIu32 "] robot %d ->", round, robot);
    if (q->hello)     printf(" HELLO %" PRIu32, q->hello_version);
    if (q->sense)     printf(" SENSE");
    if (q->ability) {
        const char *name = s2w_ability_name(q->ability_value <= 4 ? (int)q->ability_value : -1);

        printf(" ABILITY %s: %s", name != NULL ? name : "?", result_names[r->ability_result]);
    }
    if (q->move) {
        printf(" MOVE %s: %s", q->move_value <= S2W_STOP ? action_names[q->move_value] : "?",
               result_names[r->result]);
    }
    if (q->bad_lines)  printf(" (%" PRIu32 " bad lines)", q->bad_lines);
    printf("  [%" PRIu64 " instructions of %" PRIu64 ", battery %" PRId64 "]\n",
           r->report->instructions, r->ticks, r->battery);
}

/* An ability the world accepted, as it happened. */
static void print_ability(uint32_t round, int robot, const S2wRobotRound *r, const S2wWorld *w) {
    int ability = (int)r->requests.ability_value;
    const S2wHackReport *h = &w->robot[robot].hack;

    if (!r->requests.ability || (r->ability_result != S2W_RESULT_OK &&
                                 r->ability_result != S2W_RESULT_MISSED))
        return;
    printf("[round %" PRIu32 "] robot %d uses its %s", round, robot, s2w_ability_name(ability));
    if (r->ability_result == S2W_RESULT_MISSED)
        printf(": nobody within reach");
    else if (ability == S2W_HACKER && h->found)
        printf(": the nearest other robot is %d cells ahead, %d to the right", h->ahead,
               h->right);
    else if (ability == S2W_HACKER)
        printf(": no other robot in the maze");
    printf("\n");
}

/* One robot's energy, in a line. */
static void print_energy(const S2wEnergy *e, int64_t full) {
    if (e->battery < 0)            printf("  energy: no battery;");
    else if (e->empty_round >= 0)  printf("  energy: ran out in round %" PRId64 ";", e->empty_round);
    else                           printf("  energy: %" PRId64 " of %" PRId64 " left;", e->battery, full);
    printf(" used %" PRId64 " computing, %" PRId64 " moving, %" PRId64 " sensing, %" PRId64
           " on abilities\n", e->cpu, e->motor, e->sensors, e->abilities);
}

/* What one robot did to the other, in a line; nothing if it used no ability. */
static void print_abilities(const S2wRobot *r) {
    bool any = false;

    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        if (r->used[a] == 0)   continue;
        printf("%s %s %" PRIu32 "x (%" PRIu32 " %s)", any ? "," : "  abilities:",
               s2w_ability_name(a), r->used[a], r->landed[a],
               a == S2W_JAMMER ? "readings jammed" : a == S2W_HACKER ? "found" : "landed");
        any = true;
    }
    if (any)   printf("\n");
}

/*
 * Appends a replay line and flushes it, so that a reader following the file
 * while the match runs (s2w-webots --follow) gets each line as soon as its
 * round is played; false (and a message) if the file cannot be written.
 */
static bool record(FILE *f, const std::vector<char> *line, const char *path) {
    if (f == NULL || (fwrite(line->data(), 1, line->size(), f) == line->size() && fflush(f) == 0))
        return true;
    fprintf(stderr, "s2w-match: cannot write %s\n", path);
    return false;
}

static void print_outcome(const S2wWorld *w) {
    S2wOutcome o;

    s2w_match_outcome(w, &o);
    if (o.winner >= 0)
        printf("robot %d wins (%s", o.winner, s2w_outcome_reason_name(o.reason));
    else
        printf("a draw (%s", s2w_outcome_reason_name(o.reason));
    if (o.reason == S2W_OUTCOME_NOBODY_ARRIVED) {
        printf(":");
        for (int i = 0; i < w->robot_count; i++)
            printf(" %d%s", o.path_left[i], i + 2 < w->robot_count ? ","
                                           : i + 2 == w->robot_count ? " and" : "");
        printf(" cells left");
    }
    printf(")\n");
}

static void print_picture(const S2wWorld *w) {
    std::vector<char> picture;

    s2w_world_render(w, &picture);
    fwrite(picture.data(), 1, picture.size(), stdout);
}

int main(int argc, char **argv) {
    static S2wMatchRound log; /* large: keep it off the stack */
    static LineBuffer consoles[S2W_MAX_ROBOTS];
    static Options o;
    static S2wEntrant entrants[S2W_MAX_ROBOTS];
    S2wMatchConfig *config = &o.match;
    std::vector<char> line;
    FILE *replay = NULL;
    S2wMatch *match;
    char flash[S2W_MAX_ROBOTS][PATH_MAX];
    char error[8192];
    const char *tmp = getenv("TMPDIR");
    int robots;
    int rc = parse_args(argc, argv, &o);

    if (rc != 0)   return rc;
    if (o.print_config) {
        s2w_match_config_write(config, stdout);
        return 0;
    }
    robots = (int)o.elves.size();

    if (o.sandbox && s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof error) != S2W_EMU_OK) {
        fprintf(stderr, "s2w-match: the sandbox is not available: %s\n"
                        "Install bubblewrap and allow unprivileged user namespaces "
                        "(see docs/building.md), or pass --no-sandbox.\n", error);
        return 1;
    }

    for (int i = 0; i < robots && o.record != NULL; i++)
        if (s2w_entrant_init(&entrants[i], NULL, o.elves[i], NULL, error, sizeof error) != 0) {
            fprintf(stderr, "s2w-match: %s\n", error);
            return 1;
        }

    /*
     * One flash image per robot, removed once the emulators have their copies.
     * mkstemp() makes each under a name no one can guess, so esptool, which
     * writes it by name, cannot be sent through a link planted in /tmp.
     */
    if (tmp == NULL || tmp[0] == '\0')   tmp = "/tmp";
    for (int i = 0; i < robots; i++) {
        S2wImageInputs image;
        int fd;

        snprintf(flash[i], sizeof flash[i], "%s/s2w-match-XXXXXX", tmp);
        fd = mkstemp(flash[i]);
        if (fd < 0) {
            fprintf(stderr, "s2w-match: cannot create a file in %s: %s\n", tmp, strerror(errno));
            for (int j = 0; j < i; j++)   unlink(flash[j]);
            return 1;
        }
        close(fd);
        image.app_elf = o.elves[i];
        image.bootloader = o.bootloader;
        image.partition_table = o.partition_table;
        image.python = o.python;
        if (s2w_build_flash_image(&image, flash[i], error, sizeof error) != 0) {
            fprintf(stderr, "s2w-match: %s: %s\n", o.elves[i], error);
            for (int j = 0; j <= i; j++)   unlink(flash[j]);
            return 1;
        }
        config->flash[i] = flash[i];
    }

    config->robot_count = robots;
    config->emu.qemu = o.qemu;
    config->emu.rom_dir = o.rom_dir;
    config->emu.bwrap = o.sandbox ? S2W_DEFAULT_BWRAP : NULL;
    match = s2w_match_open(config, error, sizeof error);
    for (int i = 0; i < robots; i++)   unlink(flash[i]);
    if (match == NULL) {
        fprintf(stderr, "s2w-match: %s\n", error);
        return 1;
    }

    {
        const S2wWorld *w = s2w_match_world(match);
        std::vector<int> distance;

        print_picture(w);
        s2w_maze_distances(&w->maze, w->maze.station.x, w->maze.station.y, &distance);
        printf("seed %" PRIu64 ", %dx%d, loops %d%%: shortest path from the start%s is %d cells\n",
               config->seed, w->maze.width, w->maze.height, config->world.maze.loop_percent,
               robots > 1 ? "s" : "",
               distance[w->maze.start[0].y * w->maze.width + w->maze.start[0].x]);
    }

    if (o.record != NULL) {
        replay = fopen(o.record, "wb");
        if (replay == NULL) {
            fprintf(stderr, "s2w-match: cannot write %s: %s\n", o.record, strerror(errno));
            s2w_match_close(match);
            return 1;
        }
        s2w_replay_header(match, entrants, o.record_console, &line);
        if (!record(replay, &line, o.record)) {
            fclose(replay);
            s2w_match_close(match);
            return 1;
        }
    }

    /* Boot, then rounds; an emulator failure voids the match. */
    rc = s2w_match_boot(match, &log);
    for (;;) {
        const S2wWorld *w = s2w_match_world(match);

        if (rc == S2W_MATCH_OK && replay != NULL) {
            s2w_replay_round(match, &log, o.record_console, &line);
            if (!record(replay, &line, o.record))   rc = S2W_MATCH_BAD_ARGUMENT;
        }
        if (rc != S2W_MATCH_OK) {
            if (rc == S2W_MATCH_FAILED)
                fprintf(stderr, "s2w-match: the match is void: %s\n", s2w_match_error(match));
            if (replay != NULL) {
                fclose(replay);
                fprintf(stderr, "s2w-match: %s is incomplete\n", o.record);
            }
            s2w_match_close(match);
            return 1;
        }
        for (int i = 0; i < robots; i++) {
            const S2wRobotRound *r = &log.robot[i];
            S2wMatchRobotStats s;

            if (r->ran && o.console)
                print_lines(log.round, i, &consoles[i], r->report->console, r->report->console_len);
            if (r->ran && o.trace && log.round > 0)
                print_trace(log.round, i, r);
            if (log.round > 0)
                print_ability(log.round, i, r, w);
            if (w->robot[i].energy.empty_round == (int64_t)log.round && log.round > 0)
                printf("[round %" PRIu32 "] robot %d is out of energy and shuts down\n", log.round, i);
            if (log.round > 0)
                continue;
            s2w_match_robot_stats(match, i, &s);
            if (!r->requests.hello)
                printf("robot %d: no HELLO after %" PRIu64 " boot ticks; it may still be "
                       "starting, or not use the SDK\n", i, config->boot_ticks);
            else if (s.protocol != S2W_LINK_VERSION)
                printf("robot %d: its SDK speaks protocol %" PRIu32 ", this host %d; rebuild "
                       "it against firmware/sdk\n", i, s.protocol, S2W_LINK_VERSION);
            if (w->robot[i].energy.empty_round >= 0)
                printf("robot %d: the boot used up the whole battery\n", i);
        }
        if (s2w_match_over(match))   break;
        rc = s2w_match_round(match, &log);
    }

    {
        const S2wWorld *w = s2w_match_world(match);

        for (int i = 0; i < robots; i++) {
            const S2wRobot *r = &w->robot[i];
            S2wMatchRobotStats s;

            s2w_match_robot_stats(match, i, &s);
            if (r->finished_round >= 0)
                printf("robot %d: reached the station in round %" PRId64, i, r->finished_round);
            else if (r->energy.empty_round >= 0)
                printf("robot %d: stranded without energy", i);
            else
                printf("robot %d: not there after %" PRIu32 " rounds", i, w->round);
            printf(" (%" PRIu32 " cells travelled, %" PRIu32 " turns, %" PRIu32 " bumps)\n",
                   r->moves, r->turns, r->bumps);
            print_energy(&r->energy, config->world.energy.battery);
            print_abilities(r);
            printf("  %" PRIu64 " instructions in %" PRIu32 " rounds (at most %" PRIu64
                   " in one; %" PRIu32 " rounds used the whole budget), %" PRIu64 " to boot\n",
                   s.instructions, s.rounds_run, s.peak_instructions, s.busy_rounds,
                   s.boot_instructions);
            printf("  %" PRIu32 " readings, %" PRIu32 " moves and %" PRIu32 " abilities asked "
                   "for, %" PRIu32 " bad lines, %" PRIu32 " reboots\n", s.senses, s.moves,
                   s.abilities, s.bad_lines, s.guest_resets);
        }
        if (robots > 1)   print_outcome(w);
        print_picture(w);
        if (replay != NULL) {
            s2w_replay_end(match, &line);
            rc = record(replay, &line, o.record) ? 0 : 1;
            if (fclose(replay) != 0 && rc == 0) {
                fprintf(stderr, "s2w-match: cannot write %s\n", o.record);
                rc = 1;
            }
            if (rc == 0)   printf("replay: %s\n", o.record);
        }
    }
    s2w_match_close(match);
    return rc;
}
