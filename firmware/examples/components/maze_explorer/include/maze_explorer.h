/*
 * The explorer: maps the maze from its distance sensors and always heads
 * for the nearest cell it has not visited, by the shortest route through its
 * map. It is never told where it is, so it counts its own moves (a local map
 * that starts in the middle, facing "north"). It reaches every reachable
 * cell, so it finds the station in any maze, loops or not.
 *
 * Without the radar this is the C version of the simulator's native explorer
 * (simulator/src/agents.cpp) and makes exactly the same decisions; the tests
 * compare the two. explorer_use_radar() makes it prefer, among the cells it
 * has not visited, the one with the shortest route plus straight-line
 * distance to the station, as the radar read next to it: it heads for the
 * station rather than for the nearest unknown.
 *
 * Another robot in the way: it routes around that cell for `patience` rounds
 * per refusal in a row, waits if there is no other route, and after a second
 * refusal in a row steps aside and stays there a while. A robot right beside
 * it reads like a wall, so a passage once seen open stays open in the map; if
 * a robot hid a passage the first time, the map runs out of unexplored cells
 * too early, and it forgets its walls and explores again.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "robot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Directions in the local map, clockwise; turning right adds 1. */
enum { EXPLORER_NORTH, EXPLORER_EAST, EXPLORER_SOUTH, EXPLORER_WEST };

typedef struct {
    int cell_mm;
    int side;                /* the map is side x side cells */
    uint8_t *walls;          /* per cell: bit d = wall toward d, bit 4+d = known */
    uint8_t *visited;        /* per cell: 1 once the robot has been in it */
    uint32_t *avoid_until;   /* per cell: a robot was here, avoid it until this round */
    int32_t *radar;          /* per cell: the radar's reading there; NULL: no radar */
    uint32_t search;         /* route planning: the number of the latest search ... */
    uint32_t *stamp;         /* ... per cell, the number of the last search that reached it */
    uint8_t *first_step;     /* ... per cell, the first move of the route to it */
    uint16_t *queue;         /* ... the cells reached, in the order they were reached */
    int x, y, dir;           /* pose in the local map */
    Movement pending;        /* sent, outcome not yet applied; STOP = none */
    int patience;            /* rounds to avoid a robot's cell, per refusal in a row */
    int blocked;             /* refusals in a row because of a robot */
    int retreat_dir;         /* stepping aside this way (may turn first); -1 none */
    int stepped_dir;         /* the step aside just returned, for explorer_cancel(); -1 none */
    int hold;                /* rounds to stay put after stepping aside */
} Explorer;

/* Allocates the map for mazes up to max_side cells across. False if out of memory. */
bool explorer_init(Explorer *a, int cell_mm, int max_side, int patience);

/* Plans by the radar from now on. False (and no change) if out of memory. */
bool explorer_use_radar(Explorer *a);

/*
 * Decides this round's movement from readings taken at the start of the
 * round. STOP means "nothing this round". The movement returned is kept in
 * `pending` until its verdict arrives; a caller that does not send it must
 * call explorer_cancel().
 */
Movement explorer_act(Explorer *a, const SensorData *s, const RobotStatus *st);

/*
 * The movement explorer_act() just returned was not sent: forgets it. A step
 * aside is kept, to be returned again at the next decision.
 */
void explorer_cancel(Explorer *a);

#ifdef __cplusplus
}
#endif
