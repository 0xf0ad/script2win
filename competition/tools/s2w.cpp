/*
 * s2w: the script2win tool. Plays a tournament, or a single match, and writes
 * the viewer.
 *
 *   s2w entrants.txt --out DIR                  play a tournament, or finish one
 *   s2w --out DIR [--out DIR2 ...]              finish the tournaments in them
 *   s2w --match --elf a.elf --elf b.elf         play one match
 *   s2w --viewer page.html                      write the viewer alone
 *
 * A tournament plays every pair of robots on --allerretour mazes, once from
 * each start, records and checks every match, ranks the robots and, with
 * --balence, reports how each ability was used. See docs/competition.md.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <vector>

#include "s2w/emu/flash_image.h"
#include "s2w/emu/stop.h"
#include "s2w/match/ability_stats.h"
#include "s2w/match/config.h"
#include "s2w/match/json.h"
#include "s2w/match/match.h"
#include "s2w/match/replay.h"
#include "s2w/match/tournament.h"
#include "s2w/match/viewer.h"

static const char usage[] =
    "usage: s2w ENTRANTS.txt --out DIR [options]    play a tournament, or finish one\n"
    "       s2w --out DIR [--out DIR ...] [--balence] [--jobs N]\n"
    "       s2w --match --elf ROBOT.elf [--elf ROBOT2.elf] [options]\n"
    "       s2w --viewer PAGE.html\n"
    "  ENTRANTS.txt       one robot per line: a name, then its firmware's path\n"
    "  --out DIR          where the replays, results and standings go; if DIR holds\n"
    "                     this tournament already, the matches it lacks are played.\n"
    "                     Without ENTRANTS.txt: finish the tournament in each DIR\n"
    "  --allerretour N    mazes each pair plays on, once from each start: 2 x N x pairs\n"
    "                     matches (default 5)\n"
    "  --balence          then report how each ability was used, and whether robots\n"
    "                     win clearly more often when they use one, over every DIR\n"
    "  --jobs N           matches played at once (default: half the processors)\n"
    "  --match            play a single match instead of a tournament\n"
    "  --elf FILE         a robot's firmware in the match: one or two (at most 8)\n"
    "  --record FILE      write the match's replay (JSON Lines; see docs/internals.md)\n"
    "  --html FILE        write the match's page: the viewer with the replay inside\n"
    "  --trace            print every round of the match: the lines sent, the requests read\n"
    "  --config FILE      match settings in TOML (default configs/default.toml)\n"
    "  --seed N           the match's maze seed, or the seed a tournament draws its\n"
    "                     mazes' seeds from (default: the time)\n"
    "  --viewer FILE      write the viewer alone; it opens replay files dropped on it\n"
    "  --esptool-python PATH  python that has esptool installed\n"
    "  --qemu PATH        the patched QEMU\n"
    "  --rom-dir PATH     its ROM files\n"
    "  --no-sandbox       run QEMU without bubblewrap (its seccomp filter stays on)\n";

/* Mazes per pair when --allerretour is not given, and at most. */
#define DEFAULT_ALLERRETOUR 5
#define MAX_ALLERRETOUR 1000
/* In one tournament: days of play, and as much as fits in memory. */
#define MAX_MATCHES 1000000

/* Bytes of each robot's console a replay keeps per round. */
#define CONSOLE_MAX 2048

/* How many points more a robot must win when using an ability to be called overused. */
#define BALANCE_MARGIN 0.10

typedef struct Options {
    const char *entrants;   /* ENTRANTS.txt; NULL: the tournaments already in each --out */
    std::vector<const char *> outs;
    int allerretour;        /* 0: not given */
    bool balance;
    int jobs;               /* 0: not given */
    bool match;
    std::vector<const char *> elves;
    const char *record;
    const char *html;
    bool trace;
    const char *config;     /* NULL: configs/default.toml, if it is there */
    bool seed_given;
    uint64_t seed;
    const char *viewer;
    bool sandbox;
    S2wHost host;
} Options;

/* Prints the usage to stderr; returns the exit status for a bad command line. */
static int bad_usage(void) {
    fputs(usage, stderr);
    return 2;
}

/* Says what is wrong with the command line; returns its exit status. */
static int refuse(const char *what) {
    fprintf(stderr, "s2w: %s (see s2w --help)\n", what);
    return 2;
}

/* A whole decimal number from 0 to `max`. */
static bool parse_number(const char *s, uint64_t max, uint64_t *out) {
    char *end;
    unsigned long long v;

    if (s[0] < '0' || s[0] > '9')
        return false;
    errno = 0;
    v = strtoull(s, &end, 10);
    if (errno != 0 || *end != '\0' || v > max)
        return false;
    *out = v;
    return true;
}

/*
 * Opens a new file at `path`. What is there is removed, not opened: it could be
 * a link to another file. Returns NULL, with errno set, if it cannot.
 */
static FILE *create_file(const char *path) {
    unlink(path);
    return fopen(path, "wbxe");
}

/* Whether `path` is a symbolic link. */
static bool is_link(const char *path) {
    struct stat st;

    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

/* Writes `path` whole or not at all: through PATH.part, renamed. Returns 0 or -1. */
static int write_file(const char *path, const char *data, size_t len) {
    char tmp[PATH_MAX + 8];
    FILE *f;
    bool ok;

    snprintf(tmp, sizeof tmp, "%s.part", path);
    f = create_file(tmp);
    if (f == NULL) {
        fprintf(stderr, "s2w: cannot write %s: %s\n", tmp, strerror(errno));
        return -1;
    }
    ok = len == 0 || fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) {
        fprintf(stderr, "s2w: cannot write %s\n", path);
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Creates the folder `path` unless it is there. Returns 0 or -1. */
static int make_dir(const char *path) {
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        fprintf(stderr, "s2w: cannot create %s: %s\n", path, strerror(errno));
        return -1;
    }
    return 0;
}

/* Reads `f` to its end into `text`. Returns 0, or -1 on a read error. */
static int read_open_file(FILE *f, std::vector<char> *text) {
    char buf[65536];
    size_t n;

    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        text->insert(text->end(), buf, buf + n);
    return ferror(f) ? -1 : 0;
}

/*
 * Starts `config` from --config, or from configs/default.toml if that file is
 * there, or else from the built-in defaults. Returns 0 or -1.
 */
static int load_config(const char *path, S2wMatchConfig *config) {
    std::vector<char> text;
    char error[1024];
    FILE *f;
    int rc;

    s2w_match_config_init(config);
    if (path != NULL) {
        rc = s2w_match_config_load(config, path, error, sizeof error);
    } else {
        /* Opened once, not looked for and then opened: it could change in between. */
        f = fopen(S2W_DEFAULT_CONFIG, "rbe");
        if (f == NULL)
            return 0;
        rc = read_open_file(f, &text);
        fclose(f);
        if (rc != 0)
            snprintf(error, sizeof error, "%s: cannot read the file", S2W_DEFAULT_CONFIG);
        else
            rc = s2w_match_config_parse(config, text.data(), text.size(), S2W_DEFAULT_CONFIG,
                                        error, sizeof error);
    }
    if (rc != 0) {
        fprintf(stderr, "s2w: %s\n", error);
        return -1;
    }
    return 0;
}

/* Checks that QEMU can run in bubblewrap, unless --no-sandbox. Returns 0 or -1. */
static int check_sandbox(const Options *o) {
    char error[4096];

    if (!o->sandbox || s2w_emu_check_sandbox(o->host.bwrap, error, sizeof error) == S2W_EMU_OK)
        return 0;
    fprintf(stderr, "s2w: the sandbox is not available: %s\n"
                    "Install bubblewrap and allow unprivileged user namespaces "
                    "(see README.md), or pass --no-sandbox.\n", error);
    return -1;
}

/* ---- a single match ---------------------------------------------------------- */

static const char *const action_names[] = {"forward", "backward", "turn left", "turn right",
                                           "stop"};
static const char *const result_names[] = {"none",      "ok",          "busy",     "bumped",
                                           "blocked",   "invalid",     "(pending)", "unavailable",
                                           "no energy", "cooldown",    "missed",   "out of range"};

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
    if (e->battery < 0)
        printf("  energy: no battery;");
    else if (e->empty_round >= 0)
        printf("  energy: ran out in round %" PRId64 ";", e->empty_round);
    else
        printf("  energy: %" PRId64 " of %" PRId64 " left;", e->battery, full);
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
 * Keeps a replay line: appends it to --record and flushes it, so that a reader
 * following the file while the match runs (s2w-webots --follow) gets each line
 * as soon as its round is played, and keeps it in `all` for --html. False (and
 * a message) if the file cannot be written.
 */
static bool record(FILE *f, const char *path, const std::vector<char> *line,
                   std::vector<char> *all, bool keep) {
    if (keep)
        all->insert(all->end(), line->begin(), line->end());
    if (f == NULL || (fwrite(line->data(), 1, line->size(), f) == line->size() && fflush(f) == 0))
        return true;
    fprintf(stderr, "s2w: cannot write %s\n", path);
    return false;
}

/* Who won, and why, in a line. */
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

/* The maze and the robots in it, as text. */
static void print_picture(const S2wWorld *w) {
    std::vector<char> picture;

    s2w_world_render(w, &picture);
    fwrite(picture.data(), 1, picture.size(), stdout);
}

/* How each robot did, after the last round. */
static void print_summary(S2wMatch *match, const S2wMatchConfig *config) {
    const S2wWorld *w = s2w_match_world(match);

    for (int i = 0; i < w->robot_count; i++) {
        const S2wRobot *r = &w->robot[i];
        S2wMatchRobotStats s;

        s2w_match_robot_stats(match, i, &s);
        if (r->finished_round >= 0)
            printf("robot %d: reached the station in round %" PRId64, i, r->finished_round);
        else if (s.failed_round >= 0)
            printf("robot %d: out since round %" PRId64 ", when its emulator failed", i,
                   s.failed_round);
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
    if (w->robot_count > 1)   print_outcome(w);
    print_picture(w);
}

/* What one round showed: abilities used, robots shutting down, and, after the boot, trouble. */
static void print_round(S2wMatch *match, const S2wMatchRound *log, const S2wMatchConfig *config,
                        bool trace) {
    const S2wWorld *w = s2w_match_world(match);

    for (int i = 0; i < w->robot_count; i++) {
        const S2wRobotRound *r = &log->robot[i];
        S2wMatchRobotStats s;

        s2w_match_robot_stats(match, i, &s);
        if (r->ran && trace && log->round > 0)
            print_trace(log->round, i, r);
        if (log->round > 0)
            print_ability(log->round, i, r, w);
        if (w->robot[i].energy.empty_round == (int64_t)log->round && log->round > 0)
            printf("[round %" PRIu32 "] robot %d is out of energy and shuts down\n", log->round,
                   i);
        if (s.failed_round == (int64_t)log->round)
            printf("[round %" PRIu32 "] robot %d is out, its emulator failed: %s\n", log->round, i,
                   s2w_match_robot_error(match, i));
        if (log->round > 0 || s.failed_round == 0)
            continue;
        if (!r->requests.hello)
            printf("robot %d: no HELLO after %" PRIu64 " boot ticks; it may still be "
                   "starting, or not use the SDK\n", i, config->boot_ticks);
        else if (s.protocol != S2W_LINK_VERSION)
            printf("robot %d: its SDK speaks protocol %" PRIu32 ", this host %d; rebuild "
                   "it against firmware/sdk\n", i, s.protocol, S2W_LINK_VERSION);
        if (w->robot[i].energy.empty_round >= 0)
            printf("robot %d: the boot used up the whole battery\n", i);
    }
}

/*
 * Builds a flash image from each ELF, each under a name no one can guess
 * (mkstemp()), so that esptool, which writes it by name, cannot be sent
 * through a link planted in the temporary folder. Returns 0, or -1 with the
 * images made so far removed.
 */
static int make_flash_images(const Options *o, char (*flash)[PATH_MAX]) {
    char error[8192];

    for (size_t i = 0; i < o->elves.size(); i++) {
        S2wImageInputs image;
        int fd;

        snprintf(flash[i], PATH_MAX, "%s/s2w-flash-XXXXXX", o->host.tmp_dir);
        fd = mkstemp(flash[i]);
        if (fd < 0) {
            fprintf(stderr, "s2w: cannot create a file in %s: %s\n", o->host.tmp_dir,
                    strerror(errno));
            for (size_t j = 0; j < i; j++)   unlink(flash[j]);
            return -1;
        }
        close(fd);
        image.app_elf = o->elves[i];
        image.bootloader = o->host.bootloader;
        image.partition_table = o->host.partition_table;
        image.python = o->host.python;
        if (s2w_build_flash_image(&image, flash[i], error, sizeof error) != 0) {
            fprintf(stderr, "s2w: %s: %s\n", o->elves[i], error);
            for (size_t j = 0; j <= i; j++)   unlink(flash[j]);
            return -1;
        }
    }
    return 0;
}

/*
 * Plays one match and prints the maze, what happened and the result; --record
 * and --html keep it. Returns the exit status: 0, or 1 if the match is void or
 * could not be recorded.
 */
static int play_match(const Options *o) {
    static S2wMatchRound log; /* large: keep it off the stack */
    static S2wEntrant entrants[S2W_MAX_ROBOTS];
    static char flash[S2W_MAX_ROBOTS][PATH_MAX];
    S2wMatchConfig config;
    std::vector<char> line;
    std::vector<char> all;    /* every line, for --html */
    std::vector<char> page;
    FILE *replay = NULL;
    S2wMatch *match;
    char error[8192];
    bool keep = o->html != NULL;
    bool recording = o->record != NULL || keep;
    int robots = (int)o->elves.size();
    int rc;

    if (load_config(o->config, &config) != 0)
        return 2;
    config.seed = o->seed_given ? o->seed : (uint64_t)time(NULL);
    if (check_sandbox(o) != 0)
        return 1;
    for (int i = 0; i < robots && recording; i++)
        if (s2w_entrant_init(&entrants[i], NULL, o->elves[i], NULL, error, sizeof error) != 0) {
            fprintf(stderr, "s2w: %s\n", error);
            return 1;
        }

    /* One flash image per robot, removed once the emulators have their copies. */
    s2w_stop_catch(); /* main() releases it */
    if (make_flash_images(o, flash) != 0)
        return 1;
    for (int i = 0; i < robots; i++)
        config.flash[i] = flash[i];
    config.robot_count = robots;
    config.emu.qemu = o->host.qemu;
    config.emu.rom_dir = o->host.rom_dir;
    config.emu.bwrap = o->host.bwrap;
    match = s2w_match_open(&config, error, sizeof error);
    for (int i = 0; i < robots; i++)   unlink(flash[i]);
    if (match == NULL) {
        fprintf(stderr, "s2w: %s\n", s2w_stop_asked() ? "stopped" : error);
        return 1;
    }

    {
        const S2wWorld *w = s2w_match_world(match);
        std::vector<int> distance;

        print_picture(w);
        s2w_maze_distances(&w->maze, w->maze.station.x, w->maze.station.y, &distance);
        printf("seed %" PRIu64 ", %dx%d, loops %d%%: shortest path from the start%s is %d cells\n",
               config.seed, w->maze.width, w->maze.height, config.world.maze.loop_percent,
               robots > 1 ? "s" : "",
               distance[w->maze.start[0].y * w->maze.width + w->maze.start[0].x]);
    }

    if (o->record != NULL) {
        replay = fopen(o->record, "wb");
        if (replay == NULL) {
            fprintf(stderr, "s2w: cannot write %s: %s\n", o->record, strerror(errno));
            s2w_match_close(match);
            return 1;
        }
    }
    if (recording) {
        s2w_replay_header(match, entrants, CONSOLE_MAX, &line);
        if (!record(replay, o->record, &line, &all, keep)) {
            if (replay != NULL)
                fclose(replay);
            s2w_match_close(match);
            return 1;
        }
    }

    /* Boot, then rounds; the match is void if every robot's emulator fails at once. */
    rc = s2w_match_boot(match, &log);
    for (;;) {
        bool stop = s2w_stop_asked();

        if (rc == S2W_MATCH_OK && recording && !stop) {
            s2w_replay_round(match, &log, CONSOLE_MAX, &line);
            if (!record(replay, o->record, &line, &all, keep))
                rc = S2W_MATCH_BAD_ARGUMENT;
        }
        if (rc != S2W_MATCH_OK || stop) {
            if (stop)
                fprintf(stderr, "s2w: stopped\n");
            else if (rc == S2W_MATCH_FAILED)
                fprintf(stderr, "s2w: the match is void: %s\n", s2w_match_error(match));
            if (replay != NULL) {
                fclose(replay);
                fprintf(stderr, "s2w: %s is incomplete\n", o->record);
            }
            s2w_match_close(match);
            return 1;
        }
        print_round(match, &log, &config, o->trace);
        if (s2w_match_over(match))
            break;
        rc = s2w_match_round(match, &log);
    }

    print_summary(match, &config);
    rc = 0;
    if (recording) {
        s2w_replay_end(match, &line);
        if (!record(replay, o->record, &line, &all, keep))
            rc = 1;
    }
    s2w_match_close(match);
    if (replay != NULL) {
        if (fclose(replay) != 0 && rc == 0) {
            fprintf(stderr, "s2w: cannot write %s\n", o->record);
            rc = 1;
        }
        if (rc == 0)
            printf("replay: %s\n", o->record);
    }
    if (keep && rc == 0) {
        if (s2w_viewer_page(S2W_VIEWER_REPLAY, all.data(), all.size(), &page, error,
                            sizeof error) != 0) {
            fprintf(stderr, "s2w: %s\n", error);
            return 1;
        }
        if (write_file(o->html, page.data(), page.size()) != 0)
            return 1;
        printf("page: %s\n", o->html);
    }
    return rc;
}

/* ---- a tournament -------------------------------------------------------------- */

typedef struct Tournament {
    char dir[PATH_MAX];
    std::vector<S2wEntrant> entrants; /* the copies in DIR/firmware */
    std::vector<uint64_t> seeds;
    uint32_t console_max;
    std::vector<char> settings;       /* DIR/settings.toml */
    S2wMatchConfig config;
    std::vector<S2wFixture> schedule;
} Tournament;

/* Whether so many robots on so many mazes would play more than MAX_MATCHES. */
static bool too_many_matches(size_t robots, size_t mazes) {
    return (uint64_t)robots * (robots - 1) > MAX_MATCHES / mazes;
}

/* The match's replay, relative to DIR: the same name each time the match is played. */
static void replay_name(const Tournament *t, const S2wFixture *f, char *out, size_t size) {
    snprintf(out, size, "matches/%04d-%s-%s-s%" PRIu64 ".jsonl", f->number,
             t->entrants[(size_t)f->robot[0]].name, t->entrants[(size_t)f->robot[1]].name,
             f->seed);
}

/* What tournament.txt says: what a tournament resumed must match. */
static void describe(const Tournament *t, std::vector<char> *out) {
    char line[256];

    out->clear();
    snprintf(line, sizeof line,
             "# A script2win tournament (docs/competition.md). s2w checks this\n"
             "# file before it adds matches; do not edit it.\n"
             "console_max = %u\n", t->console_max);
    out->insert(out->end(), line, line + strlen(line));
    for (size_t i = 0; i < t->seeds.size(); i++) {
        snprintf(line, sizeof line, "seed = %" PRIu64 "\n", t->seeds[i]);
        out->insert(out->end(), line, line + strlen(line));
    }
    for (size_t i = 0; i < t->entrants.size(); i++) {
        snprintf(line, sizeof line, "entrant %s %s\n", t->entrants[i].name,
                 t->entrants[i].sha256);
        out->insert(out->end(), line, line + strlen(line));
    }
}

/*
 * Reads DIR/tournament.txt and settings.toml. Before seeds were drawn, the
 * file gave their number and the first of them, `seeds` and `first_seed`.
 * The folder may be someone else's, so no number in it is taken on trust.
 */
static int read_description(Tournament *t, char *error, size_t error_size) {
    std::vector<char> text;
    char path[PATH_MAX + 32];
    const char *p;
    uint64_t first_seed = 0;
    uint64_t count = 0;

    snprintf(path, sizeof path, "%s/tournament.txt", t->dir);
    if (s2w_read_file(path, &text, error, error_size) != 0)
        return -1;
    text.push_back('\0');
    t->seeds.clear();
    t->console_max = 0;
    t->entrants.clear();
    for (p = text.data(); *p != '\0'; p = strchr(p, '\n') != NULL ? strchr(p, '\n') + 1 : "") {
        char name[S2W_NAME_MAX + 2];
        char sha[66];
        uint64_t v;
        S2wEntrant e;

        if (sscanf(p, "seed = %" SCNu64, &v) == 1) {
            t->seeds.push_back(v);
        } else if (sscanf(p, "seeds = %" SCNu64, &v) == 1) {
            count = v;
        } else if (sscanf(p, "first_seed = %" SCNu64, &v) == 1) {
            first_seed = v;
        } else if (sscanf(p, "console_max = %" SCNu64, &v) == 1) {
            t->console_max = (uint32_t)v;
        } else if (sscanf(p, "entrant %33s %65s", name, sha) == 2) {
            if (!s2w_entrant_name_ok(name) || strlen(sha) != 64) {
                snprintf(error, error_size, "%.900s: a bad entrant line", path);
                return -1;
            }
            memset(&e, 0, sizeof e);
            memcpy(e.name, name, strlen(name) + 1);
            memcpy(e.sha256, sha, sizeof e.sha256);
            snprintf(e.record_as, sizeof e.record_as, "../firmware/%s.elf", name);
            if (snprintf(e.path, sizeof e.path, "%s/firmware/%s.elf", t->dir, name) >=
                (int)sizeof e.path) {
                snprintf(error, error_size, "the path to %.900s is too long", t->dir);
                return -1;
            }
            t->entrants.push_back(e);
        }
    }
    if (count > MAX_ALLERRETOUR) {
        snprintf(error, error_size, "%.900s: more than %d seeds", path, MAX_ALLERRETOUR);
        return -1;
    }
    for (uint64_t i = 0; i < count; i++)
        t->seeds.push_back(first_seed + i);
    if (t->seeds.empty() || t->entrants.size() < 2) {
        snprintf(error, error_size, "%.900s is incomplete", path);
        return -1;
    }
    if (too_many_matches(t->entrants.size(), t->seeds.size())) {
        snprintf(error, error_size, "%.900s: more than %d matches", path, MAX_MATCHES);
        return -1;
    }
    snprintf(path, sizeof path, "%s/settings.toml", t->dir);
    if (s2w_read_file(path, &t->settings, error, error_size) != 0)
        return -1;
    s2w_match_config_init(&t->config);
    if (s2w_match_config_parse(&t->config, t->settings.data(), t->settings.size(), path, error,
                               error_size) != 0)
        return -1;
    s2w_tournament_schedule((int)t->entrants.size(), &t->seeds, &t->schedule);
    return 0;
}

/* Whether a results line was written under the old rule, when the nearer robot won. */
static bool old_rule(const char *line, size_t len) {
    char reason[64];

    return s2w_json_get_string(s2w_json_member(s2w_json_span(line, len), "reason"), reason,
                               sizeof reason) &&
           (strcmp(reason, "nearer the station") == 0 || strcmp(reason, "equally near") == 0);
}

/*
 * Reads DIR/results.jsonl into `out`, checking each line against the schedule.
 * A line cut short by a crash is dropped, and with `repair` cut from the file,
 * so that its match is played again; a link there is then replaced by a file, so
 * that results are not added to another one. Returns 0 or -1.
 */
static int read_results(const Tournament *t, std::vector<S2wMatchResult> *out, bool repair) {
    std::vector<char> text;
    char path[PATH_MAX + 32];
    char replay[sizeof ((S2wMatchResult *)0)->replay];
    size_t at = 0, size;
    int line = 0;
    FILE *f;
    int rc = 0;

    out->clear();
    snprintf(path, sizeof path, "%s/results.jsonl", t->dir);
    f = fopen(path, "rbe");
    if (f == NULL && errno != ENOENT) {
        fprintf(stderr, "s2w: cannot read %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (f != NULL) {
        rc = read_open_file(f, &text);
        fclose(f);
    }
    if (rc != 0) {
        fprintf(stderr, "s2w: error reading %s\n", path);
        return -1;
    }
    size = text.size();
    while (!text.empty() && text.back() != '\n')
        text.pop_back();
    while (at < text.size()) {
        const char *p = text.data() + at;
        const char *end = (const char *)memchr(p, '\n', text.size() - at);
        S2wMatchResult r;
        const S2wFixture *f;

        at = (size_t)(end - text.data()) + 1;
        line++;
        if (!s2w_result_parse(p, (size_t)(end - p), &r) || r.number < 1 ||
            r.number > (int)t->schedule.size()) {
            if (old_rule(p, (size_t)(end - p)))
                fprintf(stderr, "s2w: %s:%d: a result under the old rule, in which the robot "
                        "nearer the station won when nobody arrived; play the tournament "
                        "again in a new folder\n", path, line);
            else
                fprintf(stderr, "s2w: %s:%d: not a result of this tournament\n", path, line);
            return -1;
        }
        f = &t->schedule[(size_t)r.number - 1];
        if (r.seed != f->seed || strcmp(r.robot[0], t->entrants[(size_t)f->robot[0]].name) != 0 ||
            strcmp(r.robot[1], t->entrants[(size_t)f->robot[1]].name) != 0) {
            fprintf(stderr, "s2w: %s:%d: match %d is not the one scheduled\n", path, line,
                    r.number);
            return -1;
        }
        /* It becomes a link on the page and a file to read: only the name play() gives. */
        replay_name(t, f, replay, sizeof replay);
        if (strcmp(r.replay, replay) != 0) {
            fprintf(stderr, "s2w: %s:%d: match %d's replay is not %s\n", path, line, r.number,
                    replay);
            return -1;
        }
        for (size_t k = 0; k < out->size(); k++)
            if ((*out)[k].number == r.number) {
                fprintf(stderr, "s2w: %s:%d: match %d is there twice\n", path, line, r.number);
                return -1;
            }
        out->push_back(r);
    }
    /* Written anew, once every line is known to be a result, and never changed in place. */
    if (repair && (text.size() != size || is_link(path)))
        return write_file(path, text.data(), text.size());
    return 0;
}

/* For qsort(): results in schedule order. */
static int by_number(const void *a, const void *b) {
    return ((const S2wMatchResult *)a)->number - ((const S2wMatchResult *)b)->number;
}

/*
 * Writes standings.txt and index.html from results.jsonl, and prints the
 * standings. Returns 0 when every match is played, 1 when some are not, -1 on
 * an error.
 */
static int finish(const Tournament *t, const char *const *errors) {
    std::vector<S2wMatchResult> results;
    std::vector<S2wStanding> standings;
    std::vector<const char *> names;
    std::vector<char> text;
    std::vector<char> json;
    std::vector<char> page;
    std::vector<char> settings(t->settings);
    S2wTournamentPage p;
    char path[PATH_MAX + 32];
    char error[256];

    if (read_results(t, &results, false) != 0)
        return -1;
    if (!results.empty())
        qsort(results.data(), results.size(), sizeof(S2wMatchResult), by_number);
    for (size_t i = 0; i < t->entrants.size(); i++)
        names.push_back(t->entrants[i].name);
    s2w_standings(names.data(), (int)names.size(), &results, &standings);
    s2w_standings_text(&standings, &text);
    snprintf(path, sizeof path, "%s/standings.txt", t->dir);
    if (write_file(path, text.data(), text.size()) != 0)
        return -1;

    settings.push_back('\0');
    p.settings = settings.data();
    p.entrants = t->entrants.data();
    p.count = (int)t->entrants.size();
    p.seeds = &t->seeds;
    p.schedule = &t->schedule;
    p.results = &results;
    p.standings = &standings;
    p.errors = errors;
    s2w_tournament_json(&p, &json);
    if (s2w_viewer_page(S2W_VIEWER_TOURNAMENT, json.data(), json.size(), &page, error,
                        sizeof error) != 0) {
        fprintf(stderr, "s2w: %s\n", error);
        return -1;
    }
    snprintf(path, sizeof path, "%s/index.html", t->dir);
    if (write_file(path, page.data(), page.size()) != 0)
        return -1;
    printf("\n%zu of %zu matches played\n\n", results.size(), t->schedule.size());
    fwrite(text.data(), 1, text.size(), stdout);
    printf("\n%s/index.html\n", t->dir);
    return results.size() == t->schedule.size() ? 0 : 1;
}

/*
 * Copies a robot's firmware into DIR/firmware, unless it is there, and checks
 * that the copy is the same firmware. Returns 0, or -1 with `error` set.
 */
static int copy_firmware(Tournament *t, const S2wEntrant *from, char *error, size_t error_size) {
    std::vector<char> elf;
    S2wEntrant e;
    char path[PATH_MAX + 64];
    char record_as[64];

    snprintf(path, sizeof path, "%s/firmware/%s.elf", t->dir, from->name);
    snprintf(record_as, sizeof record_as, "../firmware/%s.elf", from->name);
    if (access(path, F_OK) != 0) {
        if (s2w_read_file(from->path, &elf, error, error_size) != 0 ||
            write_file(path, elf.data(), elf.size()) != 0)
            return -1;
    }
    if (s2w_entrant_init(&e, from->name, path, record_as, error, error_size) != 0)
        return -1;
    if (strcmp(e.sha256, from->sha256) != 0) {
        snprintf(error, error_size, "%.1500s is not %s's firmware (%.1500s): it changed since the "
                 "tournament started", path, from->name, from->path);
        return -1;
    }
    t->entrants.push_back(e);
    return 0;
}

/* splitmix64: the next of a sequence of well-mixed numbers that starts from *state. */
static uint64_t next_random(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ull);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/*
 * Draws `count` different seeds from `from`: the same `from` gives the same
 * seeds. They are 32-bit, far more mazes than anyone will play, to keep the
 * replays' names short and the seeds easy to copy.
 */
static void draw_seeds(uint64_t from, size_t count, std::vector<uint64_t> *out) {
    uint64_t state = from;

    out->clear();
    while (out->size() < count) {
        uint64_t seed = next_random(&state) >> 32;
        bool drawn = false;

        for (size_t i = 0; i < out->size() && !drawn; i++)
            drawn = (*out)[i] == seed;
        if (!drawn)
            out->push_back(seed);
    }
}

/*
 * Creates DIR for the robots in ENTRANTS.txt, or checks that it holds this
 * tournament. Seeds are drawn once: a tournament that is there already goes on
 * with its own unless --seed or another --allerretour is given.
 */
static int set_up(const Options *o, Tournament *t) {
    std::vector<S2wEntrant> entrants;
    std::vector<char> description;
    std::vector<char> old_description;
    Tournament old;
    bool resuming;
    uint64_t from = 0;
    bool drawn = false;
    size_t count = o->allerretour > 0 ? (size_t)o->allerretour : DEFAULT_ALLERRETOUR;
    char path[PATH_MAX + 32];
    char error[4096];

    if (s2w_entrants_load(o->entrants, &entrants, error, sizeof error) != 0) {
        fprintf(stderr, "s2w: %s\n", error);
        return -1;
    }
    if (entrants.size() < 2) {
        fprintf(stderr, "s2w: %s: a tournament needs at least two robots\n", o->entrants);
        return -1;
    }
    snprintf(t->dir, sizeof t->dir, "%s", o->outs[0]);
    while (strlen(t->dir) > 1 && t->dir[strlen(t->dir) - 1] == '/')
        t->dir[strlen(t->dir) - 1] = '\0';
    snprintf(path, sizeof path, "%s/tournament.txt", t->dir);
    resuming = access(path, F_OK) == 0;
    if (resuming) {
        memcpy(old.dir, t->dir, sizeof old.dir);
        if (read_description(&old, error, sizeof error) != 0) {
            fprintf(stderr, "s2w: %s\n", error);
            return -1;
        }
    }
    if (resuming && !o->seed_given && (o->allerretour == 0 || old.seeds.size() == count)) {
        t->seeds = old.seeds;
    } else {
        from = o->seed_given ? o->seed : (uint64_t)time(NULL);
        draw_seeds(from, count, &t->seeds);
        drawn = true;
    }
    if (too_many_matches(entrants.size(), t->seeds.size())) {
        fprintf(stderr, "s2w: %zu robots on %zu mazes make more than %d matches\n",
                entrants.size(), t->seeds.size(), MAX_MATCHES);
        return -1;
    }
    t->console_max = CONSOLE_MAX;
    if (load_config(o->config, &t->config) != 0)
        return -1;
    t->config.seed = t->seeds[0];
    s2w_match_config_format(&t->config, &t->settings);

    if (make_dir(t->dir) != 0)
        return -1;
    snprintf(path, sizeof path, "%s/firmware", t->dir);
    if (make_dir(path) != 0)
        return -1;
    snprintf(path, sizeof path, "%s/matches", t->dir);
    if (make_dir(path) != 0)
        return -1;
    t->entrants.clear();
    for (size_t i = 0; i < entrants.size(); i++)
        if (copy_firmware(t, &entrants[i], error, sizeof error) != 0) {
            fprintf(stderr, "s2w: %s\n", error);
            return -1;
        }

    /* A new tournament writes what it is; an old one must be the same. */
    describe(t, &description);
    if (resuming) {
        describe(&old, &old_description);
        if (old_description != description || old.settings != t->settings) {
            fprintf(stderr, "s2w: %s holds a different tournament (other robots, firmware, "
                    "seeds or settings); use another --out\n", t->dir);
            return -1;
        }
    } else {
        snprintf(path, sizeof path, "%s/settings.toml", t->dir);
        if (write_file(path, t->settings.data(), t->settings.size()) != 0)
            return -1;
        snprintf(path, sizeof path, "# The seeds were drawn with --seed %" PRIu64 ".\n", from);
        if (drawn)
            description.insert(description.end(), path, path + strlen(path));
        snprintf(path, sizeof path, "%s/tournament.txt", t->dir);
        if (write_file(path, description.data(), description.size()) != 0)
            return -1;
        printf("mazes drawn with --seed %" PRIu64 "\n", from);
    }
    s2w_tournament_schedule((int)t->entrants.size(), &t->seeds, &t->schedule);
    return 0;
}

/*
 * Takes up the tournament already in `dir`, with its own robots, seeds and
 * settings, after checking that its copies of the firmware are unchanged.
 */
static int take_up(const char *dir, Tournament *t) {
    char error[4096];

    snprintf(t->dir, sizeof t->dir, "%s", dir);
    while (strlen(t->dir) > 1 && t->dir[strlen(t->dir) - 1] == '/')
        t->dir[strlen(t->dir) - 1] = '\0';
    if (read_description(t, error, sizeof error) != 0) {
        fprintf(stderr, "s2w: %s\n", error);
        return -1;
    }
    for (size_t i = 0; i < t->entrants.size(); i++) {
        S2wEntrant *e = &t->entrants[i];
        S2wEntrant now;

        if (s2w_entrant_init(&now, e->name, e->path, e->record_as, error, sizeof error) != 0) {
            fprintf(stderr, "s2w: %s\n", error);
            return -1;
        }
        if (strcmp(now.sha256, e->sha256) != 0) {
            fprintf(stderr, "s2w: %s changed since the tournament started\n", e->path);
            return -1;
        }
    }
    return 0;
}

enum { PENDING, PLAYED, VOID };

typedef struct Job {
    const S2wFixture *fixture;
    int state;
    S2wMatchResult result;
    int64_t failed[2]; /* the round each robot's emulator failed in, or -1 */
    char error[600];
} Job;

typedef struct Run {
    const Options *options;
    const Tournament *t;
    pthread_mutex_t lock;
    std::vector<Job> jobs;
    size_t next;      /* the next job to start */
    size_t written;   /* jobs before this are in results.jsonl (or void) */
    size_t done;
    FILE *results;
    bool failed;      /* results.jsonl could not be written */
} Run;

/*
 * Records, checks and pages one match. Fills job->result or job->error and
 * returns PLAYED or VOID, for the caller to store in job->state under the lock.
 */
static int play(Run *run, Job *job) {
    const Tournament *t = run->t;
    const S2wFixture *f = job->fixture;
    S2wMatchConfig config = t->config;
    S2wEntrant robots[2];
    S2wReplayResult rr;
    S2wVerifyResult vr;
    std::vector<char> replay;
    std::vector<char> page;
    char path[PATH_MAX + 128];
    char part[PATH_MAX + 136];
    char html[PATH_MAX + 128];
    char error[4096];
    FILE *out;
    int rc;

    robots[0] = t->entrants[(size_t)f->robot[0]];
    robots[1] = t->entrants[(size_t)f->robot[1]];
    replay_name(t, f, job->result.replay, sizeof job->result.replay);
    snprintf(path, sizeof path, "%s/%s", t->dir, job->result.replay);
    snprintf(part, sizeof part, "%s.part", path);
    config.seed = f->seed;
    config.robot_count = 2;

    out = create_file(part);
    if (out == NULL) {
        snprintf(job->error, sizeof job->error, "cannot write %.400s: %s", part, strerror(errno));
        return VOID;
    }
    rc = s2w_replay_record(&config, &run->options->host, robots, t->console_max,
                           s2w_replay_write_line, out, &rr, error, sizeof error);
    if (fclose(out) != 0 && rc == S2W_MATCH_OK) {
        rc = S2W_REPLAY_STOPPED;
        snprintf(error, sizeof error, "cannot write %.3000s", part);
    }
    if (rc == S2W_MATCH_OK && rename(part, path) != 0) {
        rc = S2W_REPLAY_STOPPED;
        snprintf(error, sizeof error, "cannot rename %.3000s: %s", part, strerror(errno));
    }
    if (rc != S2W_MATCH_OK) {
        unlink(part);
        snprintf(job->error, sizeof job->error, "%.590s", error);
        return VOID;
    }

    /* Played again, it must come out the same. */
    if (s2w_replay_verify(path, &run->options->host, &vr, error, sizeof error) != 0) {
        snprintf(job->error, sizeof job->error, "could not be played again: %.550s", error);
        return VOID;
    }
    if (!vr.same) {
        /* Keep the replay for diagnosis: playing the match again would overwrite it. */
        char kept[PATH_MAX + 144];
        const char *name = job->result.replay;
        int stem = (int)strlen(name) - 6;

        snprintf(kept, sizeof kept, "%.*s-diverged.jsonl", (int)(strlen(path) - 6), path);
        if (rename(path, kept) == 0)
            snprintf(job->error, sizeof job->error, "played again, it differs from line "
                     "%zu: %.360s (its replay is kept as %.*s-diverged.jsonl)", vr.line,
                     vr.detail, stem, name);
        else
            snprintf(job->error, sizeof job->error, "played again, it differs from line "
                     "%zu: %.500s", vr.line, vr.detail);
        return VOID;
    }
    snprintf(html, sizeof html, "%.*s.html", (int)(strlen(path) - 6), path);
    if (s2w_read_file(path, &replay, error, sizeof error) != 0 ||
        s2w_viewer_page(S2W_VIEWER_REPLAY, replay.data(), replay.size(), &page, error,
                        sizeof error) != 0 ||
        write_file(html, page.data(), page.size()) != 0) {
        snprintf(job->error, sizeof job->error, "no page: %.580s", error);
        return VOID;
    }

    job->result.number = f->number;
    job->result.seed = f->seed;
    for (int i = 0; i < 2; i++) {
        const S2wEnergy *e = &rr.end[i].energy;

        memcpy(job->result.robot[i], robots[i].name, sizeof job->result.robot[i]);
        job->result.finished[i] = rr.end[i].finished_round;
        job->result.path_left[i] = rr.outcome.path_left[i];
        job->result.energy_used[i] = e->cpu + e->motor + e->sensors + e->abilities;
        job->failed[i] = rr.stats[i].failed_round;
    }
    job->result.rounds = rr.rounds;
    job->result.winner = rr.outcome.winner;
    job->result.reason = rr.outcome.reason;
    job->result.world_digest = rr.world_digest;
    return PLAYED;
}

/* Prints how one match ended, as it ends. Call with the lock held. */
static void report(const Run *run, const Job *job) {
    const S2wFixture *f = job->fixture;
    const char *a = run->t->entrants[(size_t)f->robot[0]].name;
    const char *b = run->t->entrants[(size_t)f->robot[1]].name;

    printf("[%zu/%zu] match %d, %s against %s, seed %" PRIu64 ": ", run->done, run->jobs.size(),
           f->number, a, b, f->seed);
    if (job->state == VOID)
        printf("void: %s", job->error);
    else if (job->result.winner >= 0)
        printf("%s won (%s), %u rounds", job->result.robot[job->result.winner],
               s2w_outcome_reason_name(job->result.reason), job->result.rounds);
    else
        printf("a draw (%s), %u rounds", s2w_outcome_reason_name(job->result.reason),
               job->result.rounds);
    for (int i = 0; i < 2 && job->state == PLAYED; i++)
        if (job->failed[i] >= 0)
            printf("; %s is out, its emulator failed in round %" PRId64 " both times",
                   job->result.robot[i], job->failed[i]);
    printf("\n");
    fflush(stdout);
}

/* Appends finished jobs to results.jsonl in schedule order. Call with the lock held. */
static void write_ready(Run *run) {
    std::vector<char> line;

    while (run->written < run->jobs.size() && run->jobs[run->written].state != PENDING) {
        const Job *job = &run->jobs[run->written++];

        if (job->state != PLAYED || run->failed)
            continue;
        s2w_result_line(&job->result, &line);
        if (fwrite(line.data(), 1, line.size(), run->results) != line.size() ||
            fflush(run->results) != 0) {
            fprintf(stderr, "s2w: cannot write results.jsonl: %s\n", strerror(errno));
            run->failed = true;
        }
    }
}

/* A worker thread: plays the next match left until none is. */
static void *worker(void *context) {
    Run *run = (Run *)context;

    for (;;) {
        Job *job;
        int state;

        pthread_mutex_lock(&run->lock);
        if (run->next >= run->jobs.size() || run->failed || s2w_stop_asked()) {
            pthread_mutex_unlock(&run->lock);
            return NULL;
        }
        job = &run->jobs[run->next++];
        pthread_mutex_unlock(&run->lock);

        state = play(run, job);
        if (state != PLAYED && s2w_stop_asked())
            return NULL; /* cut short, not void: it is still to be played */

        pthread_mutex_lock(&run->lock);
        job->state = state;
        run->done++;
        report(run, job);
        write_ready(run);
        pthread_mutex_unlock(&run->lock);
    }
}

/*
 * Stack for each worker. Playing a match takes more than the 128 KiB a new
 * thread gets by default with musl (Alpine); glibc's default is the stack size
 * limit, usually 8 MiB, so ask for that everywhere.
 */
#define WORKER_STACK_SIZE ((size_t)8 << 20)

/*
 * Plays the matches results.jsonl lacks, --jobs at a time, then ranks the
 * robots. Returns the exit status: 0 when every match is played, 1 when some
 * are void, 2 on an error.
 */
static int play_all(const Options *o, Tournament *t) {
    std::vector<S2wMatchResult> done;
    std::vector<const char *> errors(t->schedule.size(), NULL);
    std::vector<pthread_t> threads;
    pthread_attr_t attr;
    char path[PATH_MAX + 32];
    Run run;
    int voids = 0;
    int rc, fd;

    if (read_results(t, &done, true) != 0)
        return 2;
    run.options = o;
    run.t = t;
    run.next = 0;
    run.written = 0;
    run.done = 0;
    run.failed = false;
    for (size_t i = 0; i < t->schedule.size(); i++) {
        bool played = false;
        Job job;

        for (size_t k = 0; k < done.size() && !played; k++)
            played = done[k].number == t->schedule[i].number;
        if (played)
            continue;
        memset(&job, 0, sizeof job);
        job.fixture = &t->schedule[i];
        job.state = PENDING;
        run.jobs.push_back(job);
    }
    printf("%zu robots, %zu matches: %zu played already, %zu to play, %d at a time\n",
           t->entrants.size(), t->schedule.size(), done.size(), run.jobs.size(), o->jobs);
    fflush(stdout);
    if (!run.jobs.empty() && check_sandbox(o) != 0)
        return 2;

    snprintf(path, sizeof path, "%s/results.jsonl", t->dir);
    /* read_results() replaced a link; one put there since is refused, not followed. */
    fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0666);
    run.results = fd < 0 ? NULL : fdopen(fd, "ab");
    if (run.results == NULL) {
        fprintf(stderr, "s2w: cannot write %s: %s\n", path, strerror(errno));
        return 2;
    }
    pthread_mutex_init(&run.lock, NULL);
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, WORKER_STACK_SIZE);
    s2w_stop_catch();
    for (int i = 0; i < o->jobs && (size_t)i < run.jobs.size(); i++) {
        pthread_t thread;

        if (pthread_create(&thread, &attr, worker, &run) != 0) {
            fprintf(stderr, "s2w: cannot start a thread\n");
            break;
        }
        threads.push_back(thread);
    }
    pthread_attr_destroy(&attr);
    if (threads.empty() && !run.jobs.empty())
        run.failed = true;
    for (size_t i = 0; i < threads.size(); i++)
        pthread_join(threads[i], NULL);
    pthread_mutex_destroy(&run.lock);
    if (fclose(run.results) != 0)
        run.failed = true;
    if (s2w_stop_asked())
        fprintf(stderr, "s2w: stopped; run the same command again to go on\n");
    s2w_stop_release(); /* if stopped, the program ends here */
    if (run.failed)
        return 2;

    for (size_t i = 0; i < run.jobs.size(); i++)
        if (run.jobs[i].state == VOID) {
            errors[(size_t)run.jobs[i].fixture->number - 1] = run.jobs[i].error;
            voids++;
        }
    if (voids > 0)
        fprintf(stderr, "s2w: %d %s void; run the same command again to play %s\n", voids,
                voids == 1 ? "match is" : "matches are", voids == 1 ? "it" : "them");
    rc = finish(t, errors.data());
    return rc < 0 ? 2 : rc;
}

/*
 * --balence: reads the replays of the matches played in every tournament
 * given and prints how each ability was used and whether robots won clearly
 * more often when they used it (docs/competition.md). A match found in
 * two folders, copies of each other, counts once. Returns 0, or -1 if a replay
 * could not be read.
 */
static int balance(const std::vector<Tournament> *tournaments) {
    std::vector<S2wMatchResult> results;
    std::vector<S2wAbilityEntry> entries;
    std::vector<S2wAbilityEntry> one;
    std::vector<uint64_t> keys;
    std::vector<S2wAbilityRobot> robots;
    std::vector<char> report;
    S2wAbilitySummary summary;
    size_t read = 0;
    size_t again = 0;
    size_t left_out = 0;

    for (size_t k = 0; k < tournaments->size(); k++) {
        const Tournament *t = &(*tournaments)[k];

        if (read_results(t, &results, false) != 0)
            return -1;
        for (size_t i = 0; i < results.size(); i++) {
            char path[PATH_MAX + 160];
            char error[4096];
            uint64_t key;
            bool seen = false;

            snprintf(path, sizeof path, "%s/%s", t->dir, results[i].replay);
            one.clear();
            if (s2w_ability_read_replay(path, &one, &key, error, sizeof error) !=
                S2W_ABILITY_READ_OK) {
                fprintf(stderr, "s2w: %s\n", error);
                left_out++;
                continue;
            }
            for (size_t m = 0; m < keys.size() && !seen; m++)
                seen = keys[m] == key;
            if (seen) {
                again++;
                continue;
            }
            keys.push_back(key);
            entries.insert(entries.end(), one.begin(), one.end());
            read++;
        }
    }
    printf("\nAbilities: ");
    if (read == 0) {
        printf("no match to report on.\n");
        return left_out == 0 ? 0 : -1;
    }
    printf("%zu match%s", read, read == 1 ? "" : "es");
    if (tournaments->size() > 1)
        printf(" from %zu tournaments", tournaments->size());
    if (again > 0)
        printf(", and %zu read again and counted once", again);
    if (left_out > 0)
        printf("; %zu left out, unreadable", left_out);
    printf(".\n");
    s2w_ability_summarise(&entries, BALANCE_MARGIN, &summary, &robots);
    s2w_ability_report(&summary, &robots, &report);
    fwrite(report.data(), 1, report.size(), stdout);
    return left_out == 0 ? 0 : -1;
}

/*
 * Plays the tournament, or finishes each one given, and reports on the
 * abilities if asked. Returns the worst exit status of the tournaments: 2 if
 * one could not be played, 1 if one has matches not played or a replay could
 * not be read for the report.
 */
static int play_tournament(Options *o) {
    std::vector<Tournament> tournaments(o->outs.size());
    std::vector<Tournament> finished;
    int rc = 0;

    if (o->jobs == 0) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);

        o->jobs = cpus > 1 ? (int)(cpus / 2) : 1;
    }
    /* Every folder is checked before any match is played. */
    if (o->entrants != NULL && set_up(o, &tournaments[0]) != 0)
        return 2;
    for (size_t i = 0; i < o->outs.size() && o->entrants == NULL; i++)
        if (take_up(o->outs[i], &tournaments[i]) != 0)
            return 2;
    for (size_t i = 0; i < tournaments.size(); i++) {
        int one;

        if (tournaments.size() > 1)
            printf("%s%s:\n", i > 0 ? "\n" : "", tournaments[i].dir);
        one = play_all(o, &tournaments[i]);
        if (one != 2)
            finished.push_back(tournaments[i]);
        if (one > rc)
            rc = one;
    }
    if (o->balance && !finished.empty() && balance(&finished) != 0 && rc == 0)
        rc = 1;
    return rc;
}

/* ---- the command line ----------------------------------------------------------- */

/* --viewer: the viewer alone, which opens replay files dropped on it. */
static int write_viewer(const char *path) {
    std::vector<char> page;
    char error[256];

    if (s2w_viewer_page(S2W_VIEWER_EMPTY, NULL, 0, &page, error, sizeof error) != 0) {
        fprintf(stderr, "s2w: %s\n", error);
        return 2;
    }
    if (write_file(path, page.data(), page.size()) != 0)
        return 2;
    printf("%s\n", path);
    return 0;
}

/* Reads the command line into `o`. Returns 0, or the exit status after saying what is wrong. */
static int parse_args(int argc, char **argv, Options *o) {
    const char *tmp = getenv("TMPDIR");

    o->entrants = NULL;
    o->allerretour = 0;
    o->balance = false;
    o->jobs = 0;
    o->match = false;
    o->record = NULL;
    o->html = NULL;
    o->trace = false;
    o->config = NULL;
    o->seed_given = false;
    o->seed = 0;
    o->viewer = NULL;
    o->sandbox = true;
    o->host.qemu = S2W_DEFAULT_QEMU;
    o->host.rom_dir = S2W_DEFAULT_ROM_DIR;
    o->host.bootloader = S2W_DEFAULT_BOOTLOADER;
    o->host.partition_table = S2W_DEFAULT_PARTITION_TABLE;
    o->host.python = S2W_DEFAULT_ESPTOOL_PYTHON;
    o->host.bwrap = S2W_DEFAULT_BWRAP;
    o->host.tmp_dir = tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp";

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;
        uint64_t n = 0;
        bool ok = true;

        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            fputs(usage, stdout);
            exit(0);
        }
        if (!strcmp(a, "--match"))        { o->match = true;    continue; }
        if (!strcmp(a, "--balence"))      { o->balance = true;  continue; }
        if (!strcmp(a, "--trace"))        { o->trace = true;    continue; }
        if (!strcmp(a, "--no-sandbox"))   { o->sandbox = false; continue; }
        if (a[0] != '-') {
            if (o->entrants != NULL)
                return refuse("one entrants file only");
            o->entrants = a;
            continue;
        }
        if (strncmp(a, "--", 2) != 0 || strchr(a, '=') != NULL ||
            (strcmp(a, "--out") && strcmp(a, "--allerretour") && strcmp(a, "--jobs") &&
             strcmp(a, "--elf") && strcmp(a, "--record") && strcmp(a, "--html") &&
             strcmp(a, "--config") && strcmp(a, "--seed") && strcmp(a, "--viewer") &&
             strcmp(a, "--esptool-python") && strcmp(a, "--qemu") && strcmp(a, "--rom-dir"))) {
            fprintf(stderr, "s2w: unknown option %s\n", a);
            return bad_usage();
        }
        if (i + 1 >= argc) {
            fprintf(stderr, "s2w: %s needs a value\n", a);
            return 2;
        }
        v = argv[++i];
        if      (!strcmp(a, "--out"))              o->outs.push_back(v);
        else if (!strcmp(a, "--elf"))              o->elves.push_back(v);
        else if (!strcmp(a, "--record"))           o->record = v;
        else if (!strcmp(a, "--html"))             o->html = v;
        else if (!strcmp(a, "--config"))           o->config = v;
        else if (!strcmp(a, "--viewer"))           o->viewer = v;
        else if (!strcmp(a, "--esptool-python"))   o->host.python = v;
        else if (!strcmp(a, "--qemu"))             o->host.qemu = v;
        else if (!strcmp(a, "--rom-dir"))          o->host.rom_dir = v;
        else if (!strcmp(a, "--seed")) {
            ok = parse_number(v, UINT64_MAX, &o->seed);
            o->seed_given = true;
        } else if (!strcmp(a, "--allerretour")) {
            ok = parse_number(v, MAX_ALLERRETOUR, &n) && n > 0;
            o->allerretour = (int)n;
        } else {
            ok = parse_number(v, 256, &n) && n > 0;
            o->jobs = (int)n;
        }
        if (!ok) {
            fprintf(stderr, "s2w: bad value for %s: %s\n", a, v);
            return 2;
        }
    }
    if (!o->sandbox)
        o->host.bwrap = NULL;

    /* One thing to do, and only the options that go with it. */
    if (o->viewer != NULL) {
        if (o->match || !o->outs.empty() || o->entrants != NULL || !o->elves.empty() ||
            o->record != NULL || o->html != NULL || o->trace || o->balance ||
            o->allerretour > 0 || o->jobs > 0 || o->config != NULL || o->seed_given)
            return refuse("--viewer writes the viewer and nothing else");
        return 0;
    }
    if (o->match) {
        if (!o->outs.empty() || o->entrants != NULL || o->balance || o->allerretour > 0 ||
            o->jobs > 0)
            return refuse("--match plays one match: no entrants file, --out, --allerretour, "
                          "--balence or --jobs");
        if (o->elves.empty() || o->elves.size() > S2W_MAX_ROBOTS)
            return refuse("--match needs --elf once per robot, one to eight times");
        return 0;
    }
    if (!o->elves.empty() || o->record != NULL || o->html != NULL || o->trace)
        return refuse("--elf, --record, --html and --trace go with --match");
    if (o->outs.empty()) {
        if (o->entrants == NULL)
            return bad_usage();
        return refuse("a tournament needs --out DIR");
    }
    if (o->entrants != NULL && o->outs.size() > 1)
        return refuse("one --out for a new tournament; several only without an entrants file");
    if (o->entrants == NULL && (o->config != NULL || o->seed_given || o->allerretour > 0))
        return refuse("without an entrants file, --out DIR goes on with the tournament in "
                      "DIR, on its own settings and seeds: no --config, --seed or "
                      "--allerretour");
    return 0;
}

/* The tool: one of a tournament, a single match or the viewer. */
int main(int argc, char **argv) {
    static Options o;
    int rc = parse_args(argc, argv, &o);

    if (rc != 0)
        return rc;
    if (o.viewer != NULL)
        return write_viewer(o.viewer);
    if (o.match) {
        rc = play_match(&o);
        s2w_stop_release();
        return rc;
    }
    return play_tournament(&o);
}
