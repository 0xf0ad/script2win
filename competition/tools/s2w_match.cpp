/*
 * s2w-match: real ESP32-C3 firmware drives robots through a maze.
 *
 *   s2w-match --elf firmware/examples/explorer/build/explorer.elf --seed 7
 *
 * Builds a flash image from each ELF, boots one emulator per robot, plays
 * rounds until every robot has reached the station or --rounds have passed,
 * and prints the maze, the result and, on request, every round.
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
#include "s2w/match/match.h"

static const char usage[] =
    "usage: s2w-match --elf ROBOT.elf [--elf ROBOT2.elf] [options]\n"
    "  --seed N            maze, sensor noise and guest RNG seed (default 1)\n"
    "  --size WxH          maze sides from 3 to 255 (default 15x15)\n"
    "  --loops P           percent of extra walls removed, 0 to 100 (default 10)\n"
    "  --noise MM          distance sensor noise (default 10)\n"
    "  --move-rounds N     rounds per cell (default 4)\n"
    "  --turn-rounds N     rounds per quarter turn (default 2)\n"
    "  --rounds N          give up after N rounds (default 2000)\n"
    "  --budget N          ticks (instruction slots) per robot per round (default 100000)\n"
    "  --boot-ticks N      ticks to boot before round 1 (default 4000000)\n"
    "  --trace             print every round: the lines sent and the requests read\n"
    "  --console           print each robot's console (UART0)\n"
    "  --no-sandbox        run QEMU without bubblewrap (its seccomp filter stays on)\n"
    "  --qemu PATH  --rom-dir PATH  --bootloader PATH  --partition-table PATH\n"
    "  --esptool-python PATH   python that has esptool installed\n";

static const char *const action_names[] = {"forward", "backward", "turn left", "turn right",
                                           "stop"};
static const char *const result_names[] = {"none",    "ok",      "busy",       "bumped",
                                           "blocked", "invalid", "(pending)", "unavailable"};

typedef struct {
    std::vector<const char *> elves;
    const char *qemu;
    const char *rom_dir;
    const char *bootloader;
    const char *partition_table;
    const char *python;
    uint64_t seed;
    uint64_t rounds;
    uint64_t budget;
    uint64_t boot_ticks;
    S2wWorldConfig world;
    bool trace;
    bool console;
    bool sandbox;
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
    o->qemu = S2W_DEFAULT_QEMU;
    o->rom_dir = S2W_DEFAULT_ROM_DIR;
    o->bootloader = S2W_DEFAULT_BOOTLOADER;
    o->partition_table = S2W_DEFAULT_PARTITION_TABLE;
    o->python = S2W_DEFAULT_ESPTOOL_PYTHON;
    o->seed = 1;
    o->rounds = 2000;
    o->budget = 100000;
    o->boot_ticks = 4000000;
    s2w_world_config_init(&o->world);
    o->trace = false;
    o->console = false;
    o->sandbox = true;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;
        bool ok = true;

        if (!strcmp(a, "--trace"))        { o->trace = true;    continue; }
        if (!strcmp(a, "--console"))      { o->console = true;  continue; }
        if (!strcmp(a, "--no-sandbox"))   { o->sandbox = false; continue; }
        if (i + 1 >= argc)                return bad_usage();

        v = argv[++i];
        if      (!strcmp(a, "--elf"))              o->elves.push_back(v);
        else if (!strcmp(a, "--qemu"))             o->qemu = v;
        else if (!strcmp(a, "--rom-dir"))          o->rom_dir = v;
        else if (!strcmp(a, "--bootloader"))       o->bootloader = v;
        else if (!strcmp(a, "--partition-table"))  o->partition_table = v;
        else if (!strcmp(a, "--esptool-python"))   o->python = v;
        else if (!strcmp(a, "--seed"))             ok = parse_number(v, &o->seed);
        else if (!strcmp(a, "--rounds"))           ok = parse_number(v, &o->rounds) && o->rounds <= UINT32_MAX;
        else if (!strcmp(a, "--budget"))           ok = parse_number(v, &o->budget);
        else if (!strcmp(a, "--boot-ticks"))       ok = parse_number(v, &o->boot_ticks);
        else if (!strcmp(a, "--size"))             ok = sscanf(v, "%dx%d", &o->world.maze.width, &o->world.maze.height) == 2;
        else if (!strcmp(a, "--loops"))            ok = parse_int(v, &o->world.maze.loop_percent);
        else if (!strcmp(a, "--noise"))            ok = parse_int(v, &o->world.distance_noise_mm);
        else if (!strcmp(a, "--move-rounds"))      ok = parse_int(v, &o->world.move_rounds);
        else if (!strcmp(a, "--turn-rounds"))      ok = parse_int(v, &o->world.turn_rounds);
        else                                       return bad_usage();

        if (!ok) {
            fprintf(stderr, "s2w-match: bad value for %s: %s\n", a, v);
            return 2;
        }
    }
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
    if (q->ability)   printf(" ABILITY %" PRIu32, q->ability_value);
    if (q->move) {
        printf(" MOVE %s: %s", q->move_value <= S2W_STOP ? action_names[q->move_value] : "?",
               result_names[r->result]);
    }
    if (q->bad_lines)  printf(" (%" PRIu32 " bad lines)", q->bad_lines);
    printf("  [%" PRIu64 " instructions]\n", r->report->instructions);
}

static void print_picture(const S2wWorld *w) {
    std::vector<char> picture;

    s2w_world_render(w, &picture);
    fwrite(picture.data(), 1, picture.size(), stdout);
}

int main(int argc, char **argv) {
    static S2wMatchRound log; /* large: keep it off the stack */
    static LineBuffer consoles[S2W_MAX_ROBOTS];
    Options o;
    S2wMatchConfig config;
    S2wMatch *match;
    char flash[S2W_MAX_ROBOTS][PATH_MAX];
    char error[8192];
    const char *tmp = getenv("TMPDIR");
    int robots;
    int rc = parse_args(argc, argv, &o);

    if (rc != 0)   return rc;
    robots = (int)o.elves.size();

    if (o.sandbox && s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof error) != S2W_EMU_OK) {
        fprintf(stderr, "s2w-match: the sandbox is not available: %s\n"
                        "Install bubblewrap and allow unprivileged user namespaces "
                        "(see docs/building.md), or pass --no-sandbox.\n", error);
        return 1;
    }

    /* One flash image per robot, removed once the emulators have their copies. */
    if (tmp == NULL || tmp[0] == '\0')   tmp = "/tmp";
    s2w_match_config_init(&config);
    for (int i = 0; i < robots; i++) {
        S2wImageInputs image;

        snprintf(flash[i], sizeof flash[i], "%s/s2w-match-%d-%d.bin", tmp, (int)getpid(), i);
        image.app_elf = o.elves[i];
        image.bootloader = o.bootloader;
        image.partition_table = o.partition_table;
        image.python = o.python;
        if (s2w_build_flash_image(&image, flash[i], error, sizeof error) != 0) {
            fprintf(stderr, "s2w-match: %s: %s\n", o.elves[i], error);
            for (int j = 0; j <= i; j++)   unlink(flash[j]);
            return 1;
        }
        config.flash[i] = flash[i];
    }

    config.world = o.world;
    config.world.maze.seed = o.seed;
    config.robot_count = robots;
    config.round_ticks = o.budget;
    config.boot_ticks = o.boot_ticks;
    config.max_rounds = (uint32_t)o.rounds;
    config.emu.qemu = o.qemu;
    config.emu.rom_dir = o.rom_dir;
    config.emu.seed = o.seed;
    config.emu.bwrap = o.sandbox ? S2W_DEFAULT_BWRAP : NULL;
    match = s2w_match_open(&config, error, sizeof error);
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
               o.seed, w->maze.width, w->maze.height, config.world.maze.loop_percent,
               robots > 1 ? "s" : "",
               distance[w->maze.start[0].y * w->maze.width + w->maze.start[0].x]);
    }

    /* Boot, then rounds; an emulator failure voids the match. */
    rc = s2w_match_boot(match, &log);
    for (;;) {
        if (rc != S2W_MATCH_OK) {
            fprintf(stderr, "s2w-match: the match is void: %s\n", s2w_match_error(match));
            s2w_match_close(match);
            return 1;
        }
        for (int i = 0; i < robots; i++) {
            const S2wRobotRound *r = &log.robot[i];

            if (!r->ran)   continue;
            if (o.console)
                print_lines(log.round, i, &consoles[i], r->report->console, r->report->console_len);
            if (o.trace && log.round > 0)
                print_trace(log.round, i, r);
            if (log.round == 0 && !r->requests.hello)
                printf("robot %d: no HELLO after %" PRIu64 " boot ticks; it may still be "
                       "starting, or not use the SDK\n", i, o.boot_ticks);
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
            else
                printf("robot %d: not there after %" PRIu32 " rounds", i, w->round);
            printf(" (%" PRIu32 " cells travelled, %" PRIu32 " bumps)\n", r->moves, r->bumps);
            printf("  %" PRIu64 " instructions in rounds, %" PRIu64 " to boot; %" PRIu32
                   " readings, %" PRIu32 " moves asked for, %" PRIu32 " bad lines, %" PRIu32
                   " reboots\n", s.instructions, s.boot_instructions, s.senses, s.moves,
                   s.bad_lines, s.guest_resets);
        }
        if (robots == 2) {
            int64_t a = w->robot[0].finished_round;
            int64_t b = w->robot[1].finished_round;

            if (a == b)   puts(a < 0 ? "nobody arrived" : "a tie");
            else          printf("robot %d wins\n", (b < 0 || (a >= 0 && a < b)) ? 0 : 1);
        }
        print_picture(w);
    }
    s2w_match_close(match);
    return 0;
}
