/*
 * A match: real firmware in the emulator driving robots in the world
 * simulator. This is the only code that knows both; the emulator knows
 * nothing about mazes, and the world nothing about QEMU.
 *
 * Every robot has its own emulator and battery. A match is a boot phase,
 * then rounds:
 *
 *   boot     every emulator runs boot_ticks with no input, so ESP-IDF can
 *            start and the SDK can send HELLO. The world does not move. The
 *            instructions executed are charged to the battery.
 *   round k  for each robot still racing with power: send the lines for
 *            round k (I and A after a HELLO, H after a hacker, then R, with
 *            readings if SENSE was asked for, charged now), run exactly
 *            round_ticks, less what its last ability takes, charge the
 *            instructions executed, read the requests it wrote. Then apply
 *            every robot's movement and ability in one s2w_world_play(),
 *            which charges what it starts.
 *
 * All robots of a round run at the same time, each in its own QEMU process.
 * Nothing passes between them during a round, and each one's result depends
 * only on its own inputs, so this changes host time, not results;
 * `sequential` runs them one after another to show it.
 *
 * A robot stops being run when it reaches the station or its battery is
 * empty. Without power it stays where it is (after finishing a move already
 * under way), and the requests of the round it ran out in are refused.
 *
 * So does a robot whose emulator dies or hangs, and the match goes on: its
 * firmware may have brought that about, and must not be able to take the
 * match from the others. Whether it was the host's doing instead shows when
 * the match is played again (s2w_replay_verify()).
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
    /*
     * Every robot's emulator failed (see S2W_EMU_FAILED) in the same round,
     * more likely the host's doing than theirs: the match is void.
     */
    S2W_MATCH_FAILED = -2,
};

typedef struct S2wMatchConfig {
    uint64_t seed;             /* the maze, sensor noise, tie-breaks and the guests' RNGs */
    S2wWorldConfig world;      /* world.maze.seed and world.robot_count are set from the above */
    S2wEmuConfig emu;          /* qemu, rom_dir, sandbox, shift; flash and seed are ignored */
    const char *flash[S2W_MAX_ROBOTS]; /* each robot's flash image */
    int robot_count;
    uint64_t round_ticks;      /* each robot's budget per round, at most 2^31 - 1 */
    uint64_t boot_ticks;       /* before round 1 */
    uint32_t max_rounds;
    bool sequential;           /* run the robots of a round one after another */
} S2wMatchConfig;

/* What happened to one robot in one round (or in the boot phase). */
typedef struct S2wRobotRound {
    bool ran;                  /* false once it has arrived or has no power, and in the round
                                  its emulator failed */
    uint64_t ticks;            /* its budget this round: round_ticks less its ability's compute */
    char input[1024];          /* the lines sent at the start of the round */
    size_t input_len;
    bool sent_sensors;         /* the R line carried these readings */
    S2wSensors sensors;
    S2wRequests requests;      /* what its firmware wrote */
    S2wAction action;          /* what the world was given (STOP if nothing valid) */
    int result;                /* S2wResult of a MOVE; S2W_RESULT_NONE without one */
    int ability_result;        /* S2wResult of an ABILITY; S2W_RESULT_NONE without one */
    int64_t battery;           /* left at the end of the round, after every charge */
    const S2wRound *report;    /* the emulator's report; valid until the next call */
} S2wRobotRound;

typedef struct S2wMatchRound {
    uint32_t round;            /* 0 for the boot phase, then 1, 2, ... */
    S2wRobotRound robot[S2W_MAX_ROBOTS];
} S2wMatchRound;

typedef struct S2wMatch S2wMatch;

/*
 * Defaults: the world's, seed 1, one robot, 100000 ticks per round, 4000000
 * to boot, 2000 rounds, robots run at the same time.
 */
void s2w_match_config_init(S2wMatchConfig *config);

/*
 * The seed of robot `robot`'s hardware random number generator: different
 * for each robot, so identical firmware in both slots does not make the same
 * random choices, and fixed by the match seed.
 */
uint64_t s2w_match_guest_seed(uint64_t seed, int robot);

/*
 * Builds the world and powers on one emulator per robot. NULL on failure,
 * with `error` set. An enabled ability's compute must be below round_ticks.
 */
S2wMatch *s2w_match_open(const S2wMatchConfig *config, char *error, size_t error_size);

/*
 * Moves a robot to another start before the boot phase (for tests and custom
 * starts): see s2w_world_place(). False if the match has booted, or the pose
 * is outside the maze or taken.
 */
bool s2w_match_place(S2wMatch *match, int robot, S2wPose pose);

/* The boot phase. Call once, before the first round. */
int s2w_match_boot(S2wMatch *match, S2wMatchRound *log);

/* Plays one round. `log` may be NULL. */
int s2w_match_round(S2wMatch *match, S2wMatchRound *log);

/*
 * True when no robot can still reach the station (each has arrived or run
 * out of energy) or max_rounds have been played.
 */
bool s2w_match_over(const S2wMatch *match);

const S2wWorld *s2w_match_world(const S2wMatch *match);

/* The settings the match was opened with. */
const S2wMatchConfig *s2w_match_settings(const S2wMatch *match);

/* Why a match ended the way it did. */
typedef enum {
    S2W_OUTCOME_ARRIVED_FIRST = 0, /* the winner reached the station before the others */
    S2W_OUTCOME_SAME_ROUND = 1,    /* a draw: the first to arrive did so in the same round */
    S2W_OUTCOME_NOBODY_ARRIVED = 2 /* a draw: no robot reached the station */
} S2wOutcomeReason;

#define S2W_OUTCOME_REASONS 3

typedef struct S2wOutcome {
    int winner;                    /* a robot, or -1 for a draw */
    S2wOutcomeReason reason;
    int path_left[S2W_MAX_ROBOTS]; /* cells from its cell to the station; 0 once arrived */
} S2wOutcome;

/*
 * Who won, by the competition's rule: the first robot to reach the station
 * wins; if several arrive first in the same round, it is a draw, and if
 * nobody arrives, it is a draw too, however near the robots came. The path
 * left to the station (through the maze, from the cell a robot is in or
 * leaving) is recorded but decides nothing. With one robot, it wins if it
 * arrives; the result only means something with two.
 */
void s2w_match_outcome(const S2wWorld *world, S2wOutcome *outcome);

/* "arrived first", "arrived in the same round", "nobody arrived". */
const char *s2w_outcome_reason_name(S2wOutcomeReason reason);

/* Per-robot counters. Energy is in the world: s2w_match_world(m)->robot[i].energy. */
typedef struct S2wMatchRobotStats {
    uint32_t hellos;           /* HELLO lines: 1 after a normal start, more after reboots */
    uint32_t protocol;         /* the version in the last HELLO; 0 before one */
    uint32_t guest_resets;     /* reboots of the chip */
    uint64_t instructions;     /* executed during the rounds (boot excluded) */
    uint64_t boot_instructions;
    uint32_t rounds_run;       /* rounds its firmware ran in */
    uint32_t busy_rounds;      /* ... of which it used every tick: it never slept */
    uint64_t peak_instructions; /* the most in one round */
    uint32_t moves;            /* MOVE lines */
    uint32_t abilities;        /* ABILITY requests judged; the world counts the accepted ones */
    uint32_t senses;           /* SENSE requests answered */
    uint32_t bad_lines;
    int64_t failed_round;      /* the round its emulator failed in, 0 for the boot; -1: none */
} S2wMatchRobotStats;

void s2w_match_robot_stats(const S2wMatch *match, int robot, S2wMatchRobotStats *stats);

/* Why the robot's emulator failed, for one whose failed_round is not -1. */
const char *s2w_match_robot_error(const S2wMatch *match, int robot);

/* The message for the last failed call. */
const char *s2w_match_error(const S2wMatch *match);

/* Stops the emulators and frees everything. Accepts NULL. */
void s2w_match_close(S2wMatch *match);

#endif
