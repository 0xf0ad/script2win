/*
 * The four sabotage abilities (docs/abilities.md).
 *
 * An ability is judged on the state at the start of the round it is asked
 * for in, like a movement, and its effects start in the next round. So two
 * robots using abilities on each other in the same round both succeed, and
 * nothing a robot does in a round changes what the other's request of that
 * round does.
 *
 *   speaker  every other robot within range_mm (in a straight line) reads
 *            random distances for `rounds` rounds.
 *   jammer   broadcasts for `rounds` rounds, `percent` % as strong as the
 *            station, and costs `energy` in each of them. Other robots'
 *            radar adds the two signals and reads the distance the sum
 *            stands for, so it reads short, more so the nearer the jammer.
 *   hammer   hits a robot in, or entering, the cell in front: its motions
 *            take `percent` % longer for `rounds` rounds, the user's own
 *            `self_percent` % longer. The user must be standing still, and
 *            cannot start a motion in the round it swings.
 *   hacker   the station reports where the nearest other robot is, relative
 *            to the user, at the end of the round. Needs the station's signal.
 *
 * Every ability also runs `compute` instructions on the user's CPU: the match
 * takes them from the user's next round, and they are charged here.
 */
#include <string.h>

#include "internal.h"

const char *s2w_ability_name(int ability) {
    static const char *const names[S2W_ABILITY_COUNT] = {"none", "speaker", "jammer", "hammer",
                                                         "hacker"};

    return ability >= 0 && ability < S2W_ABILITY_COUNT ? names[ability] : NULL;
}

/* round + n, stopping at the last round there can be. */
static uint32_t later(uint32_t round, int n) {
    uint64_t r = (uint64_t)round + (uint64_t)(n > 0 ? n : 0);

    return r > UINT32_MAX ? UINT32_MAX : (uint32_t)r;
}

static uint32_t max_round(uint32_t a, uint32_t b) {
    return a > b ? a : b;
}

/* Still out in the maze: robots that have reached the station are out of play. */
static bool in_the_field(const S2wWorld *w, int robot) {
    return w->robot[robot].finished_round < 0;
}

S2wResult s2w_ability_judge(const S2wWorld *w, int robot, int ability, uint32_t round,
                            uint32_t *targets) {
    const S2wRobot *r = &w->robot[robot];
    const S2wAbilityConfig *c;

    *targets = 0;
    if (ability == S2W_ABILITY_NONE)
        return S2W_RESULT_NONE;
    if (ability < 0 || ability >= S2W_ABILITY_COUNT)
        return S2W_RESULT_INVALID;
    c = &w->config.ability[ability];
    if (!c->enabled)
        return S2W_RESULT_UNAVAILABLE;
    if (!s2w_world_has_power(w, robot))
        return S2W_RESULT_NO_ENERGY;
    if (round < r->ready_round[ability])
        return S2W_RESULT_COOLDOWN;

    switch (ability) {
    case S2W_SPEAKER:
        for (int j = 0; j < w->robot_count; j++) {
            const S2wRobot *o = &w->robot[j];

            if (j != robot && in_the_field(w, j) &&
                s2w_cell_distance_mm(w, r->pose.x, r->pose.y, o->pose.x, o->pose.y) <=
                    c->range_mm)
                *targets |= 1u << j;
        }
        return *targets != 0 ? S2W_RESULT_OK : S2W_RESULT_MISSED;

    case S2W_HAMMER: {
        int x = r->pose.x + s2w_dir_dx(r->pose.dir);
        int y = r->pose.y + s2w_dir_dy(r->pose.dir);

        if (r->motion != S2W_IDLE)
            return S2W_RESULT_BUSY;
        /* Through an open passage only; robots in the station are docked, out of reach. */
        if (s2w_maze_is_open(&w->maze, r->pose.x, r->pose.y, r->pose.dir) &&
            !s2w_is_station(w, x, y))
            for (int j = 0; j < w->robot_count; j++)
                if (j != robot && in_the_field(w, j) && s2w_occupies(&w->robot[j], x, y))
                    *targets |= 1u << j;
        return *targets != 0 ? S2W_RESULT_OK : S2W_RESULT_MISSED;
    }

    case S2W_HACKER:
        if (w->config.radar_range_mm > 0 &&
            s2w_cell_distance_mm(w, r->pose.x, r->pose.y, w->maze.station.x,
                                 w->maze.station.y) > w->config.radar_range_mm)
            return S2W_RESULT_OUT_OF_RANGE;
        return S2W_RESULT_OK;

    default: /* the jammer: it broadcasts whoever is listening */
        return S2W_RESULT_OK;
    }
}

void s2w_ability_apply(S2wWorld *w, int robot, int ability, uint32_t round, uint32_t targets) {
    S2wRobot *r = &w->robot[robot];
    const S2wAbilityConfig *c = &w->config.ability[ability];
    uint32_t end = later(round, c->rounds);

    /* The jammer's energy is drawn round by round, while it broadcasts. */
    if (ability != S2W_JAMMER)
        s2w_world_draw(w, robot, S2W_USE_ABILITIES, c->energy);
    s2w_world_draw(w, robot, S2W_USE_ABILITIES, s2w_instruction_price(w, (uint64_t)c->compute));
    r->compute_due = c->compute;
    r->ready_round[ability] = later(round, c->cooldown);
    r->used[ability]++;

    switch (ability) {
    case S2W_SPEAKER:
        for (int j = 0; j < w->robot_count; j++)
            if (targets & (1u << j)) {
                w->robot[j].disrupted_until = max_round(w->robot[j].disrupted_until, end);
                r->landed[ability]++;
            }
        break;
    case S2W_JAMMER:
        r->jam_from = later(round, 1);
        r->jam_until = end;
        break;
    case S2W_HAMMER:
        r->burdened_until = max_round(r->burdened_until, end);
        for (int j = 0; j < w->robot_count; j++)
            if (targets & (1u << j)) {
                w->robot[j].slowed_until = max_round(w->robot[j].slowed_until, end);
                r->landed[ability]++;
            }
        break;
    default:
        break; /* the hacker's report comes at the end of the round */
    }
}

bool s2w_ability_jamming(const S2wWorld *w, int robot, uint32_t round) {
    const S2wRobot *r = &w->robot[robot];

    return round >= r->jam_from && round <= r->jam_until && s2w_world_has_power(w, robot) &&
           in_the_field(w, robot);
}

void s2w_ability_hack(S2wWorld *w, int robot, uint32_t round) {
    S2wRobot *r = &w->robot[robot];
    S2wHackReport *h = &r->hack;
    int ahead_dir = r->pose.dir;
    int right_dir = s2w_dir_right(r->pose.dir);
    int nearest = -1;
    int64_t best = 0;

    memset(h, 0, sizeof *h);
    h->round = round;
    /* The nearest other robot in the maze, in a straight line; the first one on a tie. */
    for (int j = 0; j < w->robot_count; j++) {
        int64_t dx = w->robot[j].pose.x - r->pose.x;
        int64_t dy = w->robot[j].pose.y - r->pose.y;

        if (j == robot || !in_the_field(w, j))
            continue;
        if (nearest < 0 || dx * dx + dy * dy < best) {
            nearest = j;
            best = dx * dx + dy * dy;
        }
    }
    if (nearest >= 0) {
        const S2wRobot *o = &w->robot[nearest];
        int dx = o->pose.x - r->pose.x;
        int dy = o->pose.y - r->pose.y;

        h->found = true;
        h->ahead = dx * s2w_dir_dx(ahead_dir) + dy * s2w_dir_dy(ahead_dir);
        h->right = dx * s2w_dir_dx(right_dir) + dy * s2w_dir_dy(right_dir);
        h->heading = (o->pose.dir - r->pose.dir) & 3;
        r->landed[S2W_HACKER]++;
    }
}

int s2w_motion_rounds(const S2wWorld *w, int robot, int base, uint32_t round) {
    const S2wRobot *r = &w->robot[robot];
    const S2wAbilityConfig *hammer = &w->config.ability[S2W_HAMMER];
    int64_t percent = 100;

    if (r->slowed_until >= round)
        percent += hammer->percent;
    if (r->burdened_until >= round)
        percent += hammer->self_percent;
    return (int)(((int64_t)base * percent + 99) / 100); /* rounded up */
}

/*
 * Signal strength falls with the square of the distance. With the station's
 * strength 1 at distance d_s and a jammer's p/100 at d_j, the sum stands for
 * the distance d where 1/d^2 = 1/d_s^2 + (p/100)/d_j^2, that is
 *
 *   d = 10 d_s d_j / sqrt(100 d_j^2 + p d_s^2).
 *
 * Distances are below 2^22 mm and p at most 100000, so this fits 64 bits.
 */
static int64_t add_jammer(int64_t d_s, int64_t d_j, int64_t percent) {
    uint64_t root;

    if (d_s == 0 || d_j == 0)
        return 0;
    root = s2w_isqrt((uint64_t)(100 * d_j * d_j) + (uint64_t)percent * (uint64_t)(d_s * d_s));
    return root == 0 ? 0 : (int64_t)((uint64_t)(10 * d_s * d_j) / root);
}

int32_t s2w_radar_mm(S2wWorld *w, int robot) {
    const S2wRobot *r = &w->robot[robot];
    uint32_t round = w->round + 1; /* readings are taken at the start of the next round */
    int64_t d = s2w_cell_distance_mm(w, r->pose.x, r->pose.y, w->maze.station.x,
                                     w->maze.station.y);

    for (int j = 0; j < w->robot_count; j++) {
        S2wRobot *o = &w->robot[j];

        if (j == robot || !s2w_ability_jamming(w, j, round))
            continue;
        d = add_jammer(d, s2w_cell_distance_mm(w, r->pose.x, r->pose.y, o->pose.x, o->pose.y),
                       w->config.ability[S2W_JAMMER].percent);
        o->landed[S2W_JAMMER]++;
    }
    if (w->config.radar_range_mm > 0 && d > w->config.radar_range_mm)
        return S2W_NO_READING;
    return (int32_t)d;
}

void s2w_ability_scramble(S2wWorld *w, int robot, S2wSensors *s) {
    S2wRobot *r = &w->robot[robot];
    uint32_t span = (uint32_t)w->config.distance_range_mm + 1;

    if (w->round + 1 > r->disrupted_until)
        return;
    /* Fixed order, like the sensors themselves. */
    s->front_mm = (int32_t)s2w_rng_below(&r->disrupt_rng, span);
    s->right_mm = (int32_t)s2w_rng_below(&r->disrupt_rng, span);
    s->back_mm = (int32_t)s2w_rng_below(&r->disrupt_rng, span);
    s->left_mm = (int32_t)s2w_rng_below(&r->disrupt_rng, span);
}
