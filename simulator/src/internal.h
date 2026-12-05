/*
 * What the simulator's source files share and nothing else needs. Not
 * installed with the public headers.
 */
#ifndef S2W_SIM_INTERNAL_H
#define S2W_SIM_INTERNAL_H

#include <stdint.h>

#include "s2w/sim/world.h"

/* ---- world.cpp ---------------------------------------------------------- */

/* True if robot `r` is in, or entering, cell (x, y). */
bool s2w_occupies(const S2wRobot *r, int x, int y);

bool s2w_is_station(const S2wWorld *w, int x, int y);

/* Floor of the square root, in integers only. */
uint64_t s2w_isqrt(uint64_t v);

/* Straight-line distance between the centres of two cells, in mm. */
int64_t s2w_cell_distance_mm(const S2wWorld *w, int x0, int y0, int x1, int y1);

/* ---- energy.cpp --------------------------------------------------------- */

/* What `instructions` cost at the world's price, stopping at INT64_MAX. */
int64_t s2w_instruction_price(const S2wWorld *w, uint64_t instructions);

/* ---- abilities.cpp ------------------------------------------------------ */

/*
 * Judges robot `robot`'s request for `ability` in round `round`, on the state
 * at the start of that round. `targets` gets bit j set for each robot j it
 * would affect (the speaker's and the hammer's victims).
 */
S2wResult s2w_ability_judge(const S2wWorld *w, int robot, int ability, uint32_t round,
                            uint32_t *targets);

/* Charges an accepted ability and sets up its effects, which start in round + 1. */
void s2w_ability_apply(S2wWorld *w, int robot, int ability, uint32_t round, uint32_t targets);

/* True if robot `robot`'s jammer broadcasts in round `round`. */
bool s2w_ability_jamming(const S2wWorld *w, int robot, uint32_t round);

/* Fills in a hacker's report from where the robots are now. */
void s2w_ability_hack(S2wWorld *w, int robot, uint32_t round);

/* How many rounds a motion of `base` rounds takes if robot `robot` starts it in `round`. */
int s2w_motion_rounds(const S2wWorld *w, int robot, int base, uint32_t round);

/*
 * The radar reading of robot `robot` before noise: the distance the
 * station's signal strength stands for, with every other robot's jammer
 * added to that signal. Counts the readings each jammer distorts.
 */
int32_t s2w_radar_mm(S2wWorld *w, int robot);

/* Replaces the four distance readings with the speaker's noise if robot `robot` is disrupted. */
void s2w_ability_scramble(S2wWorld *w, int robot, S2wSensors *sensors);

#endif
