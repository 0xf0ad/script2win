/*
 * The battery: what a robot has drawn, and what it has left.
 *
 * Every charge is a whole number of units, so a match always leaves the same
 * charge. Without a battery (energy.battery = 0) use is still counted, but
 * nothing ever runs out.
 */
#include "internal.h"

/* a + b, stopping at INT64_MAX instead of overflowing. Both are >= 0. */
static int64_t add_capped(int64_t a, int64_t b) {
    return a > INT64_MAX - b ? INT64_MAX : a + b;
}

void s2w_world_draw(S2wWorld *w, int robot, S2wEnergyUse use, int64_t amount) {
    S2wEnergy *e = &w->robot[robot].energy;
    int64_t *booked;

    if (amount <= 0)
        return;
    if (e->battery >= 0) {
        if (e->battery == 0)
            return; /* nothing left to draw */
        if (amount >= e->battery) {
            amount = e->battery;
            e->empty_round = (int64_t)w->round + 1;
        }
        e->battery -= amount;
    }
    switch (use) {
    case S2W_USE_CPU:     booked = &e->cpu;       break;
    case S2W_USE_MOTOR:   booked = &e->motor;     break;
    case S2W_USE_SENSORS: booked = &e->sensors;   break;
    default:              booked = &e->abilities; break;
    }
    *booked = add_capped(*booked, amount);
}

int64_t s2w_instruction_price(const S2wWorld *w, uint64_t instructions) {
    int64_t price = w->config.energy.per_instruction;

    if (price == 0 || instructions == 0)
        return 0;
    if (instructions > (uint64_t)(INT64_MAX / price))
        return INT64_MAX;
    return (int64_t)instructions * price;
}

void s2w_world_spend_cpu(S2wWorld *w, int robot, uint64_t instructions) {
    s2w_world_draw(w, robot, S2W_USE_CPU, s2w_instruction_price(w, instructions));
}

bool s2w_world_has_power(const S2wWorld *w, int robot) {
    return !w->robot[robot].off && w->robot[robot].energy.battery != 0;
}

void s2w_world_switch_off(S2wWorld *w, int robot) {
    w->robot[robot].off = true;
}

bool s2w_world_racing(const S2wWorld *w, int robot) {
    const S2wRobot *r = &w->robot[robot];

    if (r->finished_round >= 0)
        return false;
    return s2w_world_has_power(w, robot) || r->motion != S2W_IDLE;
}

bool s2w_world_over(const S2wWorld *w) {
    for (int i = 0; i < w->robot_count; i++)
        if (s2w_world_racing(w, i))
            return false;
    return true;
}
