/*
 * Recording matches, and playing them again to check them (docs/internals.md).
 *
 * A replay is a JSON Lines file:
 *
 *   {"format":"s2w-replay","version":1,...}   header: settings, robots, maze
 *   {"round":0,"robots":[[...],[...]],...}    the boot phase
 *   {"round":1,...}                           one line per round
 *   {"end":true,"winner":0,...}               the outcome and counters
 *
 * Each round line holds one row of numbers per robot, named by the header's
 * "columns": its budget and what it executed, the digest of its emulator's
 * report, what it asked for and what happened, what it read, and its state
 * at the end of the round. Everything in the file follows from the settings
 * and the firmware, so playing the match again writes the same file, byte for
 * byte. s2w_replay_verify() does exactly that. It also tells a robot that ends
 * its own emulator, which it does each time, from one whose emulator failed
 * through the host's fault.
 */
#ifndef S2W_MATCH_REPLAY_H
#define S2W_MATCH_REPLAY_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "s2w/match/match.h"

/* 2: a match nobody finishes is a draw; in version 1 the nearest robot won. */
#define S2W_REPLAY_VERSION 2
#define S2W_NAME_MAX 32

/* The sink asked to stop (s2w_replay_record()), or a signal did (s2w/emu/stop.h). */
#define S2W_REPLAY_STOPPED (-3)

/* One robot's firmware. */
typedef struct S2wEntrant {
    char name[S2W_NAME_MAX + 1]; /* letters, digits, '-', '_' and '.' */
    char path[PATH_MAX];         /* the ELF to load now */
    char record_as[PATH_MAX];    /* how the header names it; see s2w_replay_verify() */
    char sha256[65];             /* of the ELF */
} S2wEntrant;

/* Where the host's tools are: not match rules, so never recorded. */
typedef struct S2wHost {
    const char *qemu;
    const char *rom_dir;
    const char *bootloader;
    const char *partition_table;
    const char *python;          /* one that has esptool */
    const char *bwrap;           /* NULL: no sandbox */
    const char *tmp_dir;         /* for flash images */
} S2wHost;

/* True if `name` is 1 to S2W_NAME_MAX letters, digits, '-', '_' or '.'. */
bool s2w_entrant_name_ok(const char *name);

/*
 * Fills `e` for the ELF at `path`, hashing it. `name` NULL takes the file
 * name without ".elf", with unusual characters replaced. `record_as` NULL
 * records the absolute path. Returns 0, or -1 with `error` set.
 */
int s2w_entrant_init(S2wEntrant *e, const char *name, const char *path, const char *record_as,
                     char *error, size_t error_size);

/* ---- the lines, for tools that run their own match loop ---------------- */

/* The header. Call before the boot phase: it records where the robots start. */
void s2w_replay_header(const S2wMatch *match, const S2wEntrant *robots, uint32_t console_max,
                       std::vector<char> *out);
/* One round, or the boot phase (round 0), from its log; up to console_max bytes of each
 * robot's console. */
void s2w_replay_round(const S2wMatch *match, const S2wMatchRound *log, uint32_t console_max,
                      std::vector<char> *out);
/* The end line: call when s2w_match_over(). */
void s2w_replay_end(const S2wMatch *match, std::vector<char> *out);

/* ---- whole matches ------------------------------------------------------ */

/* Gets each line, newline included. Returns false to stop the match. */
typedef bool (*S2wLineSink)(void *context, const char *line, size_t len);

typedef struct S2wReplayResult {
    S2wOutcome outcome;
    uint32_t rounds;
    uint64_t world_digest;
    S2wRobot end[S2W_MAX_ROBOTS];
    S2wMatchRobotStats stats[S2W_MAX_ROBOTS];
} S2wReplayResult;

/*
 * Builds the flash images, plays a whole match with settings->robot_count
 * robots and passes every line to `sink`. Returns S2W_MATCH_OK;
 * S2W_MATCH_BAD_ARGUMENT if it could not start (a firmware that is not a
 * usable image, bad settings); S2W_MATCH_FAILED if the match is void, as every
 * robot's emulator failed at once; or S2W_REPLAY_STOPPED. `result` may be NULL.
 */
int s2w_replay_record(const S2wMatchConfig *settings, const S2wHost *host,
                      const S2wEntrant *robots, uint32_t console_max, S2wLineSink sink,
                      void *context, S2wReplayResult *result, char *error, size_t error_size);

/* A sink that writes to a FILE *. */
bool s2w_replay_write_line(void *file, const char *line, size_t len);

typedef struct S2wVerifyResult {
    bool same;           /* the match was played again and wrote the same file */
    size_t lines;        /* lines that matched */
    size_t line;         /* the first line that differs, from 1; 0 if none */
    int64_t round;       /* its round; -1 for the header, -2 for the end line or beyond */
    char detail[256];    /* what differs */
} S2wVerifyResult;

/*
 * Plays the match in the replay at `path` again, with the firmware it names,
 * and compares every line. A firmware path in the header that is relative is
 * relative to the replay's directory. A firmware whose SHA-256 differs from
 * the recorded one is refused.
 *
 * Returns 0 when the match was played again, with `result` saying whether it
 * came out the same; -1, with `error` set, when it could not be (an
 * unreadable replay, missing or different firmware, a void match).
 */
int s2w_replay_verify(const char *path, const S2wHost *host, S2wVerifyResult *result,
                      char *error, size_t error_size);

/* Reads a whole file. Returns 0, or -1 with `error` set. */
int s2w_read_file(const char *path, std::vector<char> *out, char *error, size_t error_size);

#endif
