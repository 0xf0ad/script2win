/*
 * script2win participant SDK.
 *
 * Firmware drives its robot through these calls only; the SDK speaks the
 * text protocol on UART1 (docs/firmware-sdk.md) and hides it.
 *
 * A match runs in rounds. At the start of every round the host tells the
 * robot the round number and its status; the firmware then has one round's
 * instruction budget to think and send requests, which the host acts on at
 * the end of the round. So:
 *
 *   - robot_move() and robot_use_ability() return at once; the verdict
 *     arrives at the start of the next round (RESULT_PENDING until then).
 *   - robot_read_sensors() sleeps until the start of the next round and
 *     returns readings taken then, after every robot has moved.
 *   - robot_get_status() returns at once, as of the start of this round.
 *
 * Everything costs energy from the robot's battery: every instruction the
 * firmware executes (sleeping inside the SDK executes none), every set of
 * readings, every move and turn. When the battery is empty the robot shuts
 * down for the rest of the match. RobotStatus.battery says what is left and
 * MatchInfo the prices.
 *
 * Typical loop, one decision per round:
 *
 *   robot_init();
 *   for (;;) {
 *       SensorData s = robot_read_sensors();
 *       RobotStatus st = robot_get_status();
 *       if (st.motion == MOTION_IDLE && st.move_result != RESULT_PENDING)
 *           robot_move(decide(&s, &st));
 *   }
 *
 * The SDK is not thread-safe: call it from one task.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ROBOT_PROTOCOL_VERSION 2

/* A distance sensor that sees nothing within its range. */
#define SENSOR_NO_READING (-1)

/* What robot_move() can ask for. */
typedef enum {
    MOVE_FORWARD = 0,  /* one cell ahead */
    MOVE_BACKWARD = 1, /* one cell behind, keeping the heading */
    TURN_LEFT = 2,     /* 90 degrees, staying in the cell */
    TURN_RIGHT = 3,
    STOP = 4,          /* do nothing this round (the default) */
} Movement;

/* Sabotage abilities. The host refuses all of them in this version. */
typedef enum {
    ABILITY_NONE = 0,
    ABILITY_SPEAKER = 1,
    ABILITY_JAMMER = 2,
    ABILITY_HAMMER = 3,
    ABILITY_HACKER = 4,
} Ability;

/* Distances in millimetres, relative to the robot's heading. */
typedef struct {
    int32_t front_mm; /* to the nearest wall or robot, or SENSOR_NO_READING */
    int32_t right_mm;
    int32_t back_mm;
    int32_t left_mm;
    int32_t radar_mm; /* straight-line distance to the broadcast station */
} SensorData;

typedef enum {
    MOTION_IDLE = 0,    /* ready for a move */
    MOTION_MOVING = 1,  /* between two cells */
    MOTION_TURNING = 2,
} Motion;

/* The host's verdict on a request. Values 0 to 5 match the world simulator. */
typedef enum {
    RESULT_NONE = 0,        /* nothing requested yet, or STOP / ABILITY_NONE */
    RESULT_OK = 1,          /* accepted */
    RESULT_BUSY = 2,        /* ignored: still moving or turning */
    RESULT_BUMPED = 3,      /* refused: a wall is in the way */
    RESULT_BLOCKED = 4,     /* refused: another robot is in, or entering, that cell */
    RESULT_INVALID = 5,     /* not a valid request */
    RESULT_PENDING = 6,     /* sent; the verdict comes at the start of a later round */
    RESULT_UNAVAILABLE = 7, /* abilities: not part of this version of the game */
} ActionResult;

typedef struct {
    uint32_t round;              /* the round now running; the first is 1 */
    Motion motion;
    bool at_station;             /* reached the broadcast station: finished */
    ActionResult move_result;    /* of the latest robot_move() */
    ActionResult ability_result; /* of the latest robot_use_ability() */
    int32_t battery;             /* energy left at the start of this round; -1: no limit */
    uint32_t last_instructions;  /* instructions executed in the previous round (0 in round 1) */
} RobotStatus;

/* Fixed facts about the match, sent once when the robot starts. */
typedef struct {
    int cell_mm;              /* side of one maze cell */
    int maze_width;           /* in cells */
    int maze_height;
    int move_rounds;          /* rounds one cell of travel takes */
    int turn_rounds;          /* rounds a quarter turn takes */
    int sensor_range_mm;      /* distance sensors see this far */
    uint32_t ticks_per_round; /* instruction slots the firmware gets each round */
    /* Energy, in the same units as RobotStatus.battery. */
    int32_t battery_capacity; /* a full battery; 0: no limit */
    int32_t energy_per_instruction;
    int32_t energy_per_move;     /* one cell */
    int32_t energy_per_turn;     /* one quarter turn */
    int32_t energy_per_reading;  /* one robot_read_sensors() */
} MatchInfo;

/*
 * Sets up the link and waits for the match to start. Returns in round 1, or,
 * after a reboot, in the first round after the robot is back. The other calls
 * do this themselves if it has not been done.
 */
void robot_init(void);

/* Sleeps until the start of the next round, then returns fresh readings. */
SensorData robot_read_sensors(void);

/* Requests a movement for this round. If called more than once in a round,
 * the last call counts. */
void robot_move(Movement movement);

/* Requests an ability. Every ability is refused (RESULT_UNAVAILABLE) until
 * the abilities are added to the game. */
void robot_use_ability(Ability ability);

/* The status as of the start of the current round, at once. */
RobotStatus robot_get_status(void);

/* Sleeps until a round later than the one robot_get_status() last showed. */
void robot_wait_round(void);

MatchInfo robot_get_info(void);

#ifdef __cplusplus
}
#endif
