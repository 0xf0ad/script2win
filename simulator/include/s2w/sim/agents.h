/*
 * Native test agents: robot controllers written in C++ that use only what
 * firmware will get, an S2wObservation per round. They test the simulator
 * without the emulator, and are reference strategies for firmware authors.
 *
 * Every agent is a state struct plus an act function with the S2wController
 * signature, so the runner and tests can drive any of them.
 */
#ifndef S2W_SIM_AGENTS_H
#define S2W_SIM_AGENTS_H

#include <stdint.h>

#include <vector>

#include "s2w/sim/world.h"

/* A controller: decides one action from one observation. */
typedef S2wAction (*S2wController)(void *state, const S2wObservation *observation);

/*
 * Wall follower: keeps one hand on the wall. Reaches the station in a perfect
 * maze (loop_percent 0); with loops it can circle an island forever.
 */
typedef struct S2wWallFollower {
    int cell_mm;
    bool right_hand;
    bool must_advance; /* just turned toward an opening: drive into it next */
} S2wWallFollower;

void s2w_wall_follower_init(S2wWallFollower *agent, int cell_mm, bool right_hand);
S2wAction s2w_wall_follower_act(void *agent, const S2wObservation *observation);

/*
 * Explorer: maps the maze from its distance sensors and always heads for the
 * nearest cell it has not visited, by the shortest route through its map. It
 * counts its own moves to know where it is (a local frame; it is never told
 * its position), so it reaches every reachable cell, loops or not.
 *
 * Another robot in the way: it routes around that cell for `patience` rounds
 * per refusal in a row, waits if there is no other route, and after a second
 * refusal in a row steps aside and stays there a while to let the robot pass.
 * Give two explorers in one race clearly different patience, so that one of
 * them gives way first. A robot right beside it reads like a wall, so a
 * passage once seen open stays open in its map; if a robot hid a passage the
 * first time, the map looks finished too early, and it forgets its walls and
 * explores again.
 *
 * It holds std::vectors: create it as a normal variable and never memset() it.
 */
typedef struct S2wExplorer {
    int cell_mm;
    int side;                        /* the local map is side x side cells */
    std::vector<uint8_t> walls;      /* per cell: bit d = wall toward d, bit 4+d = known */
    std::vector<uint8_t> visited;
    std::vector<uint32_t> avoid_until; /* a robot was here: avoid until this round */
    std::vector<uint32_t> stamp;     /* route planning scratch: which search saw a cell */
    std::vector<uint8_t> first_step; /* ... and the first move of the route to it */
    uint32_t search;
    S2wPose pose;                    /* in the local frame: starts in the middle, facing north */
    S2wAction pending;               /* action issued, outcome not yet seen */
    int patience;                    /* rounds to avoid a robot's cell, per refusal in a row */
    int blocked;                     /* refusals in a row because of a robot */
    int retreat_dir;                 /* stepping aside this way (may need a turn first); -1 none */
    int hold;                        /* rounds to stay put after stepping aside */
} S2wExplorer;

/* `max_side`: the largest maze side it must handle. */
void s2w_explorer_init(S2wExplorer *agent, int cell_mm, int max_side, int patience);
S2wAction s2w_explorer_act(void *agent, const S2wObservation *observation);

/*
 * Runs controllers[i] for robot i until no robot is racing (every one has
 * reached the station or run out of energy) or `max_rounds` rounds have
 * passed. A robot is not observed, so not charged for readings, once it has
 * arrived or has no power. Returns true if all arrived; each robot's arrival
 * round is in world->robot[i].finished_round.
 */
bool s2w_run(S2wWorld *world, const S2wController *controllers, void *const *states,
             uint32_t max_rounds);

#endif
