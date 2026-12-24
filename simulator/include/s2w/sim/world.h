/*
 * The world simulator: one maze, 1 to S2W_MAX_ROBOTS robots, discrete rounds.
 *
 * Independent of the emulator. A controller (native code now, firmware over
 * the emulator later) sees only an S2wObservation and answers with an
 * S2wAction each round; the world checks and applies every action, so no
 * controller can move through a wall or into another robot.
 *
 * Each round: s2w_world_observe() for every robot, collect one command per
 * robot (a movement and an ability), then s2w_world_play(). Everything is
 * integer arithmetic driven by the match seed, so the same seed,
 * configuration and commands give the same world.
 */
#ifndef S2W_SIM_WORLD_H
#define S2W_SIM_WORLD_H

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "s2w/sim/maze.h"
#include "s2w/sim/rng.h"

#define S2W_MAX_ROBOTS S2W_MAZE_MAX_STARTS /* 8 */

/* What a controller can ask for; the same order as the firmware SDK's Movement. */
typedef enum {
    S2W_FORWARD = 0,  /* one cell ahead */
    S2W_BACKWARD = 1, /* one cell behind, keeping the heading */
    S2W_TURN_LEFT = 2,
    S2W_TURN_RIGHT = 3,
    S2W_STOP = 4,     /* do nothing this round */
} S2wAction;

typedef enum {
    S2W_IDLE = 0,    /* ready for an action */
    S2W_MOVING = 1,  /* between two cells */
    S2W_TURNING = 2,
} S2wMotion;

/* Sabotage abilities (docs/robots.md); the same numbers as the firmware SDK's Ability. */
typedef enum {
    S2W_ABILITY_NONE = 0,
    S2W_SPEAKER = 1, /* disrupts the distance sensors of robots within reach */
    S2W_JAMMER = 2,  /* a signal stronger than the station's: misleads other robots' radar */
    S2W_HAMMER = 3,  /* hits a robot in the cell in front: it slows down a lot, the user a little */
    S2W_HACKER = 4,  /* asks the station where the nearest other robot is */
} S2wAbility;

#define S2W_ABILITY_COUNT 5 /* S2W_ABILITY_NONE included, so an S2wAbility indexes arrays */

/* "speaker", "jammer", "hammer", "hacker"; "none" for 0, NULL for anything else. */
const char *s2w_ability_name(int ability);

/* What happened to a movement or an ability. */
typedef enum {
    S2W_RESULT_NONE = 0,    /* nothing asked for yet, STOP or S2W_ABILITY_NONE */
    S2W_RESULT_OK = 1,      /* accepted: the motion has started (or finished), the ability worked */
    S2W_RESULT_BUSY = 2,    /* ignored: still moving or turning, or swinging the hammer */
    S2W_RESULT_BUMPED = 3,  /* refused: a wall is in the way */
    S2W_RESULT_BLOCKED = 4, /* refused: another robot is in, or entering, that cell */
    S2W_RESULT_INVALID = 5, /* not an S2wAction or an S2wAbility */
    /* 6 is the firmware link's: pending. */
    S2W_RESULT_UNAVAILABLE = 7,  /* refused: this ability is switched off in this match */
    S2W_RESULT_NO_ENERGY = 8,    /* refused: the battery is empty */
    S2W_RESULT_COOLDOWN = 9,     /* refused: the ability was used too recently */
    S2W_RESULT_MISSED = 10,      /* used and paid for, but no robot was within reach */
    S2W_RESULT_OUT_OF_RANGE = 11, /* refused: the hacker cannot hear the station */
} S2wResult;

/*
 * The battery and what things cost, in whole energy units. At the defaults
 * one unit is what one guest instruction costs. Each value is between 0 and
 * 2^31 - 1.
 */
typedef struct S2wEnergyConfig {
    int64_t battery;         /* full charge; 0 for no battery: use is counted but never runs out */
    int64_t per_instruction; /* each instruction the robot's firmware executes */
    int64_t per_move;        /* one cell of travel, charged when the move starts */
    int64_t per_turn;        /* one quarter turn, charged when it starts */
    int64_t per_reading;     /* one set of readings: four distances and the radar */
} S2wEnergyConfig;

/* What a robot has drawn from its battery, by use. */
typedef struct S2wEnergy {
    int64_t battery;     /* left; -1 if the world has no battery */
    int64_t cpu;
    int64_t motor;
    int64_t sensors;
    int64_t abilities;   /* their energy prices, their instructions and the jammer's drain */
    int64_t empty_round; /* the round the battery ran out in; -1 while it has charge */
} S2wEnergy;

/*
 * One ability's rules. Not every field applies to every ability; the unused
 * ones are 0. Energy is in the units of S2wEnergyConfig.
 */
typedef struct S2wAbilityConfig {
    bool enabled;
    int64_t energy;   /* charged when used; the jammer: each round it broadcasts in */
    int64_t compute;  /* instructions it runs on the user's CPU: they come out of the user's
                         next round and are charged like any instruction */
    int cooldown;     /* rounds from one use to the next, at least 1 */
    int rounds;       /* how long its effect lasts (not the hacker) */
    int range_mm;     /* the speaker's reach, in a straight line */
    int percent;      /* jammer: signal strength, in % of the station's;
                         hammer: how much longer the victim's motions take */
    int self_percent; /* hammer: how much longer the user's own motions take */
} S2wAbilityConfig;

typedef struct S2wWorldConfig {
    S2wMazeConfig maze;
    int robot_count;       /* 1 .. S2W_MAX_ROBOTS; sets maze.starts */
    int cell_mm;           /* side of one cell */
    int move_rounds;       /* rounds one cell of travel takes */
    int turn_rounds;       /* rounds a 90-degree turn takes */
    int distance_range_mm; /* distance sensors see this far */
    int distance_noise_mm; /* each reading is off by up to this much; keep it below cell_mm / 2 */
    int radar_range_mm;    /* 0: the station is heard everywhere */
    int radar_noise_mm;
    S2wEnergyConfig energy;
    S2wAbilityConfig ability[S2W_ABILITY_COUNT]; /* indexed by S2wAbility; [0] is unused */
} S2wWorldConfig;

/* Four distance readings, relative to the robot's heading, and the radar. */
typedef struct S2wSensors {
    int32_t front_mm;
    int32_t right_mm;
    int32_t back_mm;
    int32_t left_mm;
    int32_t radar_mm; /* straight-line distance to the station */
} S2wSensors;

#define S2W_NO_READING (-1) /* nothing within range */

/*
 * What the station told a hacker: where the nearest other robot was at the
 * end of the round the hacker was used in (in a straight line; the lowest
 * robot number if several are as near), relative to the hacker's own cell and
 * heading then. A robot that has reached the station is no longer listed.
 */
typedef struct S2wHackReport {
    uint32_t round; /* the round the hacker was used in; 0: never */
    bool found;     /* another robot was in the maze; the rest is 0 if not */
    int ahead;      /* cells ahead of the hacker; negative: behind */
    int right;      /* cells to its right; negative: to its left */
    int heading;    /* that robot's heading, relative to the hacker's: 0 the same way,
                       1 to its right, 2 the opposite way, 3 to its left */
} S2wHackReport;

/* Everything a controller is told at the start of a round. */
typedef struct S2wObservation {
    S2wSensors sensors;
    S2wMotion motion;
    S2wResult last_result; /* of the last action that was not STOP or BUSY */
    bool at_station;
    uint32_t round;
    int64_t battery;       /* energy left; -1 if the world has no battery */
    S2wHackReport hack;    /* the latest; new when hack.round is the round just played */
} S2wObservation;

typedef struct S2wRobot {
    S2wPose pose;            /* the cell it is in (the one it left, while moving) */
    S2wMotion motion;
    int rounds_left;         /* until the current motion ends */
    S2wPose target;          /* the pose the current motion ends in */
    S2wResult last_result;
    int64_t finished_round;  /* the round it reached the station; -1 until then */
    uint32_t moves;          /* cells travelled */
    uint32_t bumps;          /* moves refused by a wall */
    uint32_t turns;          /* quarter turns made */
    S2wEnergy energy;
    bool off;                /* switched off for good: s2w_world_switch_off() */
    S2wRng sensor_rng;

    /* Abilities. Rounds are numbered from 1; an effect "up to" round 0 is none. */
    uint32_t ready_round[S2W_ABILITY_COUNT]; /* the first round each can be used in again */
    uint32_t used[S2W_ABILITY_COUNT];   /* accepted uses */
    uint32_t landed[S2W_ABILITY_COUNT]; /* effects on other robots: robots disrupted or hit,
                                           radar readings jammed, robots located */
    uint32_t jam_from;        /* its jammer broadcasts from this round ... */
    uint32_t jam_until;       /* ... up to this one */
    uint32_t disrupted_until; /* a speaker scrambles its distance readings up to this round */
    uint32_t slowed_until;    /* hit by a hammer: slowed a lot up to this round */
    uint32_t burdened_until;  /* swung its own hammer: slowed a little up to this round */
    int64_t compute_due;      /* instructions its last ability takes from the round now starting */
    S2wHackReport hack;
    S2wRng disrupt_rng;       /* what its scrambled distance sensors read */
} S2wRobot;

/*
 * The whole world. It holds std::vectors: create it as a normal variable,
 * set it up with s2w_world_init(), and never memset() it.
 */
typedef struct S2wWorld {
    S2wWorldConfig config;
    S2wMaze maze;
    S2wRobot robot[S2W_MAX_ROBOTS];
    int robot_count;
    uint32_t round;  /* rounds completed */
    int priority;    /* the robot first in turn for the next contested cell; rotates */
} S2wWorld;

/*
 * Defaults: a 15 x 15 maze, two robots, 200 mm cells, 4 rounds per cell, a
 * battery of 100,000,000 units (see docs/robots.md) and all four abilities
 * (see docs/robots.md).
 */
void s2w_world_config_init(S2wWorldConfig *config);

/* Generates the maze and puts the robots on its starts. Returns 0, or -1 with `error` set. */
int s2w_world_init(S2wWorld *world, const S2wWorldConfig *config, char *error,
                   size_t error_size);

/*
 * Puts a robot somewhere else, idle, with a full battery, no ability in use
 * or in effect, and its counters reset (for tests and custom starts).
 * Returns false if the pose is outside the maze or taken.
 */
bool s2w_world_place(S2wWorld *world, int robot, S2wPose pose);

/*
 * Reads the robot's sensors now, drawing noise from its sensor stream, and
 * charges one reading. A speaker's disruption scrambles the four distances;
 * other robots' jammers add to the station's signal on the radar. A robot
 * without power reads S2W_NO_READING everywhere and is charged nothing.
 */
void s2w_world_sense(S2wWorld *world, int robot, S2wSensors *sensors);

/* Sensors plus status: what the robot's controller gets this round. */
void s2w_world_observe(S2wWorld *world, int robot, S2wObservation *observation);

/* What one robot asks for in one round. */
typedef struct S2wCommand {
    S2wAction action;
    int ability; /* an S2wAbility; anything else is S2W_RESULT_INVALID */
} S2wCommand;

/* What happened to it. */
typedef struct S2wVerdict {
    S2wResult action;
    S2wResult ability;
} S2wVerdict;

/*
 * Applies one command per robot (commands[0 .. robot_count-1]) and advances
 * one round. Writes what happened into `verdicts` (may be NULL).
 *
 * Every command is judged on the state at the start of the round, and every
 * effect starts in the next round, so the robots' commands do not depend on
 * one another and robot numbers do not matter. The one exception: when
 * robots ask for the same cell, the one first in turn from world->priority
 * (counting up from it, round past the last robot) gets it, and the priority
 * passes to the next robot; a seeded coin picks the first priority.
 *
 * Moves, turns and abilities are charged in the round they are accepted, the
 * jammer at the end of each round it broadcast in. A robot without power gets
 * S2W_RESULT_NO_ENERGY, but a motion it started before still finishes.
 */
void s2w_world_play(S2wWorld *world, const S2wCommand *commands, S2wVerdict *verdicts);

/* s2w_world_play() with movements only: no robot uses an ability. */
void s2w_world_step(S2wWorld *world, const S2wAction *actions, S2wResult *results);

/* ---- energy (energy.cpp) ------------------------------------------------ */

/*
 * Charges the robot for `instructions` executed by its firmware. Native
 * controllers have no instruction count and are never charged for thinking.
 */
void s2w_world_spend_cpu(S2wWorld *world, int robot, uint64_t instructions);

/* What a charge pays for: the S2wEnergy counter it is booked under. */
typedef enum {
    S2W_USE_CPU = 0,
    S2W_USE_MOTOR = 1,
    S2W_USE_SENSORS = 2,
    S2W_USE_ABILITIES = 3,
} S2wEnergyUse;

/*
 * Takes `amount` units from the robot's battery and books them under `use`.
 * The battery never goes below zero: a charge it cannot cover empties it, and
 * only what was left is booked. The robot then has no power.
 */
void s2w_world_draw(S2wWorld *world, int robot, S2wEnergyUse use, int64_t amount);

/* True unless the robot's battery is empty or it was switched off. */
bool s2w_world_has_power(const S2wWorld *world, int robot);

/*
 * Takes the robot's power away for good, whatever its battery holds: for a
 * robot that has lost its controller. A motion it started before still
 * finishes, as with an empty battery.
 */
void s2w_world_switch_off(S2wWorld *world, int robot);

/*
 * True while the robot can still reach the station: it has not arrived, and
 * it has power or is finishing the motion it started with its last energy.
 */
bool s2w_world_racing(const S2wWorld *world, int robot);

/* True once no robot is racing. */
bool s2w_world_over(const S2wWorld *world);

/* True once every robot has reached the station. */
bool s2w_world_all_finished(const S2wWorld *world);

/* The maze with the robots drawn in, as text. */
void s2w_world_render(const S2wWorld *world, std::vector<char> *out);

/* A fingerprint of the whole state (maze, robots, round), to compare runs. */
uint64_t s2w_world_digest(const S2wWorld *world);

#endif
