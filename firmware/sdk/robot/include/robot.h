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
 * readings, every move and turn, every ability. When the battery is empty
 * the robot shuts down for the rest of the match. RobotStatus.battery says
 * what is left and MatchInfo the prices.
 *
 * Four abilities sabotage the other robots (docs/abilities.md): SPEAKER
 * scrambles their distance sensors, JAMMER misleads their radar, HAMMER slows
 * one down, HACKER finds out where the nearest is. Each also takes instructions from the
 * next round's budget (at most all of it: then the firmware does not run in
 * that round) and has a cooldown; MatchInfo.abilities has the rules.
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

#define ROBOT_PROTOCOL_VERSION 3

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

/* Sabotage abilities; docs/abilities.md has the rules. */
typedef enum {
    ABILITY_NONE = 0,
    ABILITY_SPEAKER = 1, /* robots within reach read random distances for a while */
    ABILITY_JAMMER = 2,  /* other robots' radar reads short, pulled toward this robot */
    ABILITY_HAMMER = 3,  /* hits a robot in the cell in front: slows it a lot, this one a little */
    ABILITY_HACKER = 4,  /* the station says where the nearest robot is: robot_get_hack_report() */
} Ability;

#define ABILITY_COUNT 5 /* ABILITY_NONE included, so an Ability indexes MatchInfo.abilities */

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

/* The host's verdict on a request. The values match the world simulator's. */
typedef enum {
    RESULT_NONE = 0,         /* nothing requested yet, or STOP / ABILITY_NONE */
    RESULT_OK = 1,           /* accepted: the motion started, the ability worked */
    RESULT_BUSY = 2,         /* ignored: still moving or turning, or the hammer needs a
                                robot standing still; a move is ignored in the round
                                the hammer swings */
    RESULT_BUMPED = 3,       /* refused: a wall is in the way */
    RESULT_BLOCKED = 4,      /* refused: another robot is in, or entering, that cell */
    RESULT_INVALID = 5,      /* not a valid request */
    RESULT_PENDING = 6,      /* sent; the verdict comes at the start of a later round */
    RESULT_UNAVAILABLE = 7,  /* abilities: switched off in this match */
    RESULT_NO_ENERGY = 8,    /* the battery is empty (the robot is off: firmware never sees it) */
    RESULT_COOLDOWN = 9,     /* abilities: used too recently; see cooldown_rounds */
    RESULT_MISSED = 10,      /* abilities: used and paid for, but no robot was within reach */
    RESULT_OUT_OF_RANGE = 11, /* the hacker: the station's signal is out of range */
} ActionResult;

typedef struct {
    uint32_t round;              /* the round now running; the first is 1 */
    Motion motion;
    bool at_station;             /* reached the broadcast station: finished */
    ActionResult move_result;    /* of the latest robot_move() */
    ActionResult ability_result; /* of the latest robot_use_ability() */
    int32_t battery;             /* energy left at the start of this round; -1: no limit */
    uint32_t last_instructions;  /* instructions executed in the previous round (0 in round 1,
                                    and after a round an ability took whole) */
} RobotStatus;

/* One ability's rules. Fields that do not apply to an ability are 0. */
typedef struct {
    bool enabled;
    int32_t energy;          /* charged when used; the jammer: per round it broadcasts in */
    int32_t instructions;    /* taken from the next round's budget, and charged like the
                                firmware's own; ticks_per_round: it skips that round */
    int32_t cooldown_rounds; /* from one use to the next */
    int32_t effect_rounds;   /* how long the effect lasts */
    int32_t range_mm;        /* the speaker's reach, in a straight line */
    int32_t percent;         /* jammer: its strength, in % of the station's;
                                hammer: how much longer the victim's motions take */
    int32_t self_percent;    /* hammer: how much longer this robot's own motions take */
} AbilityInfo;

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
    AbilityInfo abilities[ABILITY_COUNT]; /* indexed by Ability; [ABILITY_NONE] is unused */
} MatchInfo;

/*
 * The station's answer to ABILITY_HACKER: where the nearest other robot was
 * at the end of the round the hacker was used in (in a straight line; the
 * lower robot number if two are as near), relative to this robot's cell and
 * heading then (while moving or turning, the cell and heading it is leaving).
 * It arrives in the next round the firmware runs in. A robot that has
 * reached the station is not listed.
 */
typedef struct {
    uint32_t round;  /* the round it arrived in, with the hacker's verdict; 0: none yet */
    bool found;      /* another robot is in the maze; the rest is 0 if not */
    int32_t ahead;   /* cells ahead of this robot; negative: behind */
    int32_t right;   /* cells to its right; negative: to its left */
    int32_t heading; /* that robot's heading relative to this one's: 0 the same way,
                        1 to its right, 2 the opposite way, 3 to its left */
} HackReport;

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

/* Requests an ability for this round. If called more than once in a round,
 * the last call counts. The verdict comes at the start of the next round. */
void robot_use_ability(Ability ability);

/* The latest answer to ABILITY_HACKER, at once. */
HackReport robot_get_hack_report(void);

/* The status as of the start of the current round, at once. */
RobotStatus robot_get_status(void);

/* Sleeps until a round later than the one robot_get_status() last showed. */
void robot_wait_round(void);

MatchInfo robot_get_info(void);

#ifdef __cplusplus
}
#endif
