/*
 * The world simulator: one maze, one or two robots, discrete rounds.
 *
 * Independent of the emulator. A controller (native code now, firmware over
 * the emulator later) sees only an S2wObservation and answers with an
 * S2wAction each round; the world checks and applies every action, so no
 * controller can move through a wall or into another robot.
 *
 * Each round: s2w_world_observe() for every robot, collect one action per
 * robot, then s2w_world_step(). Everything is integer arithmetic driven by the
 * match seed, so the same seed, configuration and actions give the same world.
 */
#ifndef S2W_SIM_WORLD_H
#define S2W_SIM_WORLD_H

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "s2w/sim/maze.h"
#include "s2w/sim/rng.h"

#define S2W_MAX_ROBOTS 2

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

/* What happened to an action. */
typedef enum {
    S2W_RESULT_NONE = 0,    /* no action yet, or STOP */
    S2W_RESULT_OK = 1,      /* accepted: the motion has started (or finished) */
    S2W_RESULT_BUSY = 2,    /* ignored: the robot was still moving or turning */
    S2W_RESULT_BUMPED = 3,  /* refused: a wall is in the way */
    S2W_RESULT_BLOCKED = 4, /* refused: another robot is in, or entering, that cell */
    S2W_RESULT_INVALID = 5, /* not an S2wAction */
} S2wResult;

typedef struct S2wWorldConfig {
    S2wMazeConfig maze;
    int robot_count;       /* 1 or 2 */
    int cell_mm;           /* side of one cell */
    int move_rounds;       /* rounds one cell of travel takes */
    int turn_rounds;       /* rounds a 90-degree turn takes */
    int distance_range_mm; /* distance sensors see this far */
    int distance_noise_mm; /* each reading is off by up to this much; keep it below cell_mm / 2 */
    int radar_range_mm;    /* 0: the station is heard everywhere */
    int radar_noise_mm;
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

/* Everything a controller is told at the start of a round. */
typedef struct S2wObservation {
    S2wSensors sensors;
    S2wMotion motion;
    S2wResult last_result; /* of the last action that was not STOP or BUSY */
    bool at_station;
    uint32_t round;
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
    S2wRng sensor_rng;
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
    int priority;    /* the robot that wins the next contested cell; alternates */
} S2wWorld;

/* Defaults: a 15 x 15 maze, two robots, 200 mm cells, 4 rounds per cell. */
void s2w_world_config_init(S2wWorldConfig *config);

/* Generates the maze and puts the robots on its starts. Returns 0, or -1 with `error` set. */
int s2w_world_init(S2wWorld *world, const S2wWorldConfig *config, char *error,
                   size_t error_size);

/*
 * Puts a robot somewhere else, idle and with its counters reset (for tests and
 * custom starts). Returns false if the pose is outside the maze or taken.
 */
bool s2w_world_place(S2wWorld *world, int robot, S2wPose pose);

/* Reads the robot's sensors now, drawing noise from its sensor stream. */
void s2w_world_sense(S2wWorld *world, int robot, S2wSensors *sensors);

/* Sensors plus status: what the robot's controller gets this round. */
void s2w_world_observe(S2wWorld *world, int robot, S2wObservation *observation);

/*
 * Applies one action per robot (actions[0 .. robot_count-1]) and advances one
 * round. Writes what happened to each action into `results` (may be NULL).
 * Robot numbers matter in one case only: when two robots ask for the same
 * cell in the same round, world->priority's robot gets it, and the priority
 * passes to the other robot. A seeded coin picks the first winner.
 */
void s2w_world_step(S2wWorld *world, const S2wAction *actions, S2wResult *results);

/* True once every robot has reached the station. */
bool s2w_world_all_finished(const S2wWorld *world);

/* The maze with the robots drawn in, as text. */
void s2w_world_render(const S2wWorld *world, std::vector<char> *out);

/* A fingerprint of the whole state (maze, robots, round), to compare runs. */
uint64_t s2w_world_digest(const S2wWorld *world);

#endif
