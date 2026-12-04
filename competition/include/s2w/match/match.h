/*
 * A match: real firmware in the emulator driving robots in the world
 * simulator. This is the only code that knows both; the emulator knows
 * nothing about mazes, and the world nothing about QEMU.
 *
 * Every robot has its own emulator. A match is a boot phase, then rounds:
 *
 *   boot     every emulator runs boot_ticks with no input, so ESP-IDF can
 *            start and the SDK can send HELLO. The world does not move.
 *   round k  for each robot still racing: send the lines for round k (I after
 *            a HELLO, then R, with readings if SENSE was asked for), run
 *            exactly round_ticks, read the requests it wrote. Then apply
 *            every robot's movement in one s2w_world_step(); readings asked
 *            for in round k are taken after that step.
 *
 * Robots run one after another, so the host's scheduling cannot affect the
 * result. A robot that has reached the station is not run again.
 */
#ifndef S2W_MATCH_MATCH_H
#define S2W_MATCH_MATCH_H

#include <stddef.h>
#include <stdint.h>

#include "s2w/emu/emulator.h"
#include "s2w/match/link.h"
#include "s2w/sim/world.h"

enum {
    S2W_MATCH_OK = 0,
    S2W_MATCH_BAD_ARGUMENT = -1,
    /* An emulator failed (see S2W_EMU_FAILED): the match is void. */
    S2W_MATCH_FAILED = -2,
};

typedef struct S2wMatchConfig {
    S2wWorldConfig world;      /* world.robot_count is set from robot_count */
    S2wEmuConfig emu;          /* qemu, rom_dir, sandbox, shift, seed; flash is ignored */
    const char *flash[S2W_MAX_ROBOTS]; /* each robot's flash image */
    int robot_count;
    uint64_t round_ticks;      /* each robot's budget per round */
    uint64_t boot_ticks;       /* before round 1 */
    uint32_t max_rounds;
} S2wMatchConfig;

/* What happened to one robot in one round (or in the boot phase). */
typedef struct S2wRobotRound {
    bool ran;                  /* false once it has finished */
    char input[256];           /* the lines sent at the start of the round */
    size_t input_len;
    bool sent_sensors;         /* the R line carried these readings */
    S2wSensors sensors;
    S2wRequests requests;      /* what its firmware wrote */
    S2wAction action;          /* what the world was given (STOP if nothing valid) */
    int result;                /* S2wResult of a MOVE; S2W_RESULT_NONE without one */
    const S2wRound *report;    /* the emulator's report; valid until the next call */
} S2wRobotRound;

typedef struct S2wMatchRound {
    uint32_t round;            /* 0 for the boot phase, then 1, 2, ... */
    S2wRobotRound robot[S2W_MAX_ROBOTS];
} S2wMatchRound;

typedef struct S2wMatch S2wMatch;

/* Defaults: the world's, one robot, 100000 ticks per round, 4000000 to boot, 2000 rounds. */
void s2w_match_config_init(S2wMatchConfig *config);

/* Builds the world and powers on one emulator per robot. NULL on failure, with `error` set. */
S2wMatch *s2w_match_open(const S2wMatchConfig *config, char *error, size_t error_size);

/* The boot phase. Call once, before the first round. */
int s2w_match_boot(S2wMatch *match, S2wMatchRound *log);

/* Plays one round. `log` may be NULL. */
int s2w_match_round(S2wMatch *match, S2wMatchRound *log);

/* True when every robot has reached the station or max_rounds have been played. */
bool s2w_match_over(const S2wMatch *match);

/* Boots, then plays rounds until the match is over. */
int s2w_match_play(S2wMatch *match);

const S2wWorld *s2w_match_world(const S2wMatch *match);

/* Per-robot counters. */
typedef struct S2wMatchRobotStats {
    uint32_t hellos;           /* HELLO lines: 1 after a normal start, more after reboots */
    uint32_t guest_resets;     /* reboots of the chip */
    uint64_t instructions;     /* executed during the rounds (boot excluded) */
    uint64_t boot_instructions;
    uint32_t moves;            /* MOVE lines */
    uint32_t senses;           /* SENSE requests answered */
    uint32_t bad_lines;
} S2wMatchRobotStats;

void s2w_match_robot_stats(const S2wMatch *match, int robot, S2wMatchRobotStats *stats);

/* The message for the last failed call. */
const char *s2w_match_error(const S2wMatch *match);

/* Stops the emulators and frees everything. Accepts NULL. */
void s2w_match_close(S2wMatch *match);

#endif
