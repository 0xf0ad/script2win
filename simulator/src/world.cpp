/*
 * Robots, movement, collisions and sensors.
 *
 * Grid model: a robot is always in one cell, facing one of four directions.
 * A move takes config.move_rounds rounds; the robot's pose changes when it
 * ends. While moving, a robot occupies both the cell it left and the one it is
 * entering, so two robots can never share or swap cells.
 */
#include <stdio.h>
#include <string.h>

#include "internal.h"

void s2w_world_config_init(S2wWorldConfig *c) {
    c->maze.width = 15;
    c->maze.height = 15;
    c->maze.seed = 1;
    c->maze.loop_percent = 10;
    c->maze.start_percent = 100;
    c->robot_count = 2;
    c->cell_mm = 200;
    c->move_rounds = 4;  /* about 0.2 s per cell at 51.2 ms per round */
    c->turn_rounds = 2;
    c->distance_range_mm = 2000;
    c->distance_noise_mm = 10;
    c->radar_range_mm = 0;
    c->radar_noise_mm = 50;
    /* The brief's example values, in units of 1/100000 (docs/robots.md). */
    c->energy.battery = 100000000;
    c->energy.per_instruction = 1;
    c->energy.per_move = 50000;
    c->energy.per_turn = 25000;
    c->energy.per_reading = 10000;

    /* docs/robots.md explains these. */
    memset(c->ability, 0, sizeof c->ability);
    {
        S2wAbilityConfig *a = &c->ability[S2W_SPEAKER];

        a->enabled = true;
        a->energy = 500000;
        a->compute = 10000;
        a->cooldown = 80;
        a->rounds = 20;
        a->range_mm = 1000;
    }
    {
        S2wAbilityConfig *a = &c->ability[S2W_JAMMER];

        a->enabled = true;
        a->energy = 1000000; /* per round */
        a->compute = 10000;
        a->cooldown = 100;
        a->rounds = 30;
        a->percent = 400;
    }
    {
        S2wAbilityConfig *a = &c->ability[S2W_HAMMER];

        a->enabled = true;
        a->energy = 200000;
        a->compute = 5000;
        a->cooldown = 40;
        a->rounds = 60;
        a->percent = 200;
        a->self_percent = 0;
    }
    {
        S2wAbilityConfig *a = &c->ability[S2W_HACKER];

        a->enabled = true;
        a->energy = 1000000;
        a->compute = 100000; /* a whole round at the default budget */
        a->cooldown = 100;
    }
}

static void report(char *error, size_t error_size, const char *message) {
    snprintf(error, error_size, "%s", message);
}

static void reset_robot(S2wWorld *w, int i, S2wPose pose) {
    S2wRobot *r = &w->robot[i];

    r->pose = pose;
    r->motion = S2W_IDLE;
    r->rounds_left = 0;
    r->target = pose;
    r->last_result = S2W_RESULT_NONE;
    r->finished_round = -1;
    r->moves = 0;
    r->bumps = 0;
    r->turns = 0;
    r->energy.battery = w->config.energy.battery > 0 ? w->config.energy.battery : -1;
    r->energy.cpu = 0;
    r->energy.motor = 0;
    r->energy.sensors = 0;
    r->energy.abilities = 0;
    r->energy.empty_round = -1;
    r->off = false;
    /* The same streams for every robot: equal readings get equal noise. */
    s2w_rng_seed(&r->sensor_rng, w->config.maze.seed, S2W_STREAM_SENSORS);
    s2w_rng_seed(&r->disrupt_rng, w->config.maze.seed, S2W_STREAM_DISRUPT);

    memset(r->ready_round, 0, sizeof r->ready_round);
    memset(r->used, 0, sizeof r->used);
    memset(r->landed, 0, sizeof r->landed);
    r->jam_from = 0;
    r->jam_until = 0;
    r->disrupted_until = 0;
    r->slowed_until = 0;
    r->burdened_until = 0;
    r->compute_due = 0;
    memset(&r->hack, 0, sizeof r->hack);
}

/* Checks one ability's settings; false with `error` set if one is out of range. */
static bool check_ability(const S2wAbilityConfig *a, int ability, char *error,
                          size_t error_size) {
    const char *name = s2w_ability_name(ability);

    if (a->energy < 0 || a->energy > INT32_MAX || a->compute < 0 || a->compute > INT32_MAX) {
        snprintf(error, error_size, "%s: energy and compute must be between 0 and 2147483647",
                 name);
        return false;
    }
    if (a->cooldown < 1 || a->cooldown > 1000000 || a->rounds < 0 || a->rounds > 1000000) {
        snprintf(error, error_size, "%s: cooldown must be between 1 and 1000000 rounds, and "
                                    "rounds between 0 and 1000000", name);
        return false;
    }
    if (a->range_mm < 0 || a->percent < 0 || a->percent > 100000 || a->self_percent < 0 ||
        a->self_percent > 100000) {
        snprintf(error, error_size, "%s: range_mm must not be negative, and the percentages "
                                    "must be between 0 and 100000", name);
        return false;
    }
    return true;
}

int s2w_world_init(S2wWorld *w, const S2wWorldConfig *c, char *error, size_t error_size) {
    if (c->robot_count < 1 || c->robot_count > S2W_MAX_ROBOTS) {
        snprintf(error, error_size, "robot_count must be 1 to %d", S2W_MAX_ROBOTS);
        return -1;
    }
    if (c->cell_mm < 10 || c->cell_mm > 10000) {
        report(error, error_size, "cell_mm must be between 10 and 10000");
        return -1;
    }
    if (c->move_rounds < 1 || c->turn_rounds < 1 || c->move_rounds > 100000 ||
        c->turn_rounds > 100000) {
        report(error, error_size, "move_rounds and turn_rounds must be between 1 and 100000");
        return -1;
    }
    if (c->distance_range_mm < 1 || c->distance_noise_mm < 0 || c->radar_range_mm < 0 ||
        c->radar_noise_mm < 0) {
        report(error, error_size, "sensor ranges and noise must not be negative");
        return -1;
    }
    {
        const S2wEnergyConfig *e = &c->energy;
        const int64_t values[] = {e->battery, e->per_instruction, e->per_move, e->per_turn,
                                  e->per_reading};

        for (size_t i = 0; i < sizeof values / sizeof values[0]; i++)
            if (values[i] < 0 || values[i] > INT32_MAX) {
                report(error, error_size, "energy values must be between 0 and 2147483647");
                return -1;
            }
    }
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++)
        if (!check_ability(&c->ability[a], a, error, error_size))
            return -1;
    w->config = *c;
    /* A start per robot; always at least two, so one robot gets the maze it would with two. */
    w->config.maze.starts = c->robot_count > 2 ? c->robot_count : 2;
    if (s2w_maze_generate(&w->maze, &w->config.maze, error, error_size) != 0)
        return -1;
    w->robot_count = c->robot_count;
    w->round = 0;
    {
        /* Drawn from two when there are two robots or fewer, as it always was. */
        uint32_t sides = c->robot_count > 2 ? (uint32_t)c->robot_count : 2;
        S2wRng coin;

        s2w_rng_seed(&coin, c->maze.seed, S2W_STREAM_RULES);
        w->priority = (int)s2w_rng_below(&coin, sides) % c->robot_count;
    }
    for (int i = 0; i < c->robot_count; i++)
        reset_robot(w, i, w->maze.start[i]);
    return 0;
}

/* How many places after the priority robot robot i comes, counting round: 0 for the priority. */
static int turn(const S2wWorld *w, int i) {
    return (i - w->priority + w->robot_count) % w->robot_count;
}

bool s2w_occupies(const S2wRobot *r, int x, int y) {
    if (r->pose.x == x && r->pose.y == y)
        return true;
    return r->motion == S2W_MOVING && r->target.x == x && r->target.y == y;
}

bool s2w_is_station(const S2wWorld *w, int x, int y) {
    return x == w->maze.station.x && y == w->maze.station.y;
}

/*
 * True if a robot other than `self` blocks cell (x, y). The station is a
 * docking bay: it holds any number of robots, and robots in it block neither
 * movement nor sensors. Otherwise two robots arriving together would block
 * each other forever instead of tying.
 */
static bool taken_by_other(const S2wWorld *w, int self, int x, int y) {
    if (s2w_is_station(w, x, y))
        return false;
    for (int j = 0; j < w->robot_count; j++)
        if (j != self && s2w_occupies(&w->robot[j], x, y))
            return true;
    return false;
}

bool s2w_world_place(S2wWorld *w, int robot, S2wPose pose) {
    if (robot < 0 || robot >= w->robot_count || !s2w_maze_contains(&w->maze, pose.x, pose.y))
        return false;
    if (taken_by_other(w, robot, pose.x, pose.y))
        return false;
    pose.dir &= 3;
    reset_robot(w, robot, pose);
    return true;
}

/* ---- sensors ----------------------------------------------------------- */

uint64_t s2w_isqrt(uint64_t v) {
    uint64_t root = 0;
    uint64_t bit = 1ull << 62;

    while (bit > v)
        bit >>= 2;
    while (bit != 0) {
        if (v >= root + bit) {
            v -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

int64_t s2w_cell_distance_mm(const S2wWorld *w, int x0, int y0, int x1, int y1) {
    int64_t dx = (int64_t)(x1 - x0) * w->config.cell_mm;
    int64_t dy = (int64_t)(y1 - y0) * w->config.cell_mm;

    return (int64_t)s2w_isqrt((uint64_t)(dx * dx + dy * dy));
}

/*
 * Distance from the robot's cell centre to the first wall, or to the near side
 * of a cell holding another robot, along `dir`; S2W_NO_READING beyond range.
 */
static int32_t measure(const S2wWorld *w, int robot, int dir) {
    const S2wRobot *r = &w->robot[robot];
    int64_t mm = w->config.cell_mm / 2;
    int x = r->pose.x;
    int y = r->pose.y;

    while (s2w_maze_is_open(&w->maze, x, y, dir)) {
        x += s2w_dir_dx(dir);
        y += s2w_dir_dy(dir);
        if (taken_by_other(w, robot, x, y))
            break;
        mm += w->config.cell_mm;
        if (mm > w->config.distance_range_mm)
            return S2W_NO_READING;
    }
    return mm > w->config.distance_range_mm ? S2W_NO_READING : (int32_t)mm;
}

/*
 * Adds noise to a reading, kept between 0 and INT32_MAX. Draws even for
 * S2W_NO_READING, so draws stay in step.
 */
static int32_t noisy(S2wRng *rng, int32_t value, int32_t amplitude) {
    int64_t sum = (int64_t)value + s2w_rng_noise(rng, amplitude);

    if (value == S2W_NO_READING)
        return value;
    return sum < 0 ? 0 : sum > INT32_MAX ? INT32_MAX : (int32_t)sum;
}

void s2w_world_sense(S2wWorld *w, int robot, S2wSensors *s) {
    S2wRobot *r = &w->robot[robot];
    const S2wWorldConfig *c = &w->config;
    int32_t radar;

    if (!s2w_world_has_power(w, robot)) {
        s->front_mm = s->right_mm = s->back_mm = s->left_mm = S2W_NO_READING;
        s->radar_mm = S2W_NO_READING;
        return;
    }
    s2w_world_draw(w, robot, S2W_USE_SENSORS, c->energy.per_reading);
    radar = s2w_radar_mm(w, robot);
    /* Fixed order: front, right, back, left, radar. */
    s->front_mm = noisy(&r->sensor_rng, measure(w, robot, r->pose.dir), c->distance_noise_mm);
    s->right_mm = noisy(&r->sensor_rng, measure(w, robot, s2w_dir_right(r->pose.dir)),
                        c->distance_noise_mm);
    s->back_mm = noisy(&r->sensor_rng, measure(w, robot, s2w_dir_opposite(r->pose.dir)),
                       c->distance_noise_mm);
    s->left_mm = noisy(&r->sensor_rng, measure(w, robot, s2w_dir_left(r->pose.dir)),
                       c->distance_noise_mm);
    s->radar_mm = noisy(&r->sensor_rng, radar, c->radar_noise_mm);
    /* After the noise is drawn, so the noise stream stays the same with or without a speaker. */
    s2w_ability_scramble(w, robot, s);
}

void s2w_world_observe(S2wWorld *w, int robot, S2wObservation *o) {
    const S2wRobot *r = &w->robot[robot];

    s2w_world_sense(w, robot, &o->sensors);
    o->motion = r->motion;
    o->last_result = r->last_result;
    o->at_station = r->pose.x == w->maze.station.x && r->pose.y == w->maze.station.y;
    o->round = w->round;
    o->battery = r->energy.battery;
    o->hack = r->hack;
}

/* ---- rounds ------------------------------------------------------------ */

void s2w_world_play(S2wWorld *w, const S2wCommand *commands, S2wVerdict *verdicts) {
    const uint32_t round = w->round + 1; /* the round being played */
    S2wResult result[S2W_MAX_ROBOTS];
    S2wResult ability[S2W_MAX_ROBOTS];
    uint32_t targets[S2W_MAX_ROBOTS];
    S2wPose wanted[S2W_MAX_ROBOTS];
    int duration[S2W_MAX_ROBOTS];
    bool wants_cell[S2W_MAX_ROBOTS];
    bool granted[S2W_MAX_ROBOTS];

    /*
     * 1. What each robot tries, judged on the state at the start of the round:
     * its ability first, since a robot swinging its hammer cannot also start a
     * motion. A motion's length is fixed here too, by the slowdowns in force.
     */
    for (int i = 0; i < w->robot_count; i++) {
        const S2wRobot *r = &w->robot[i];
        S2wAction a = commands[i].action;
        bool swinging;

        ability[i] = s2w_ability_judge(w, i, commands[i].ability, round, &targets[i]);
        swinging = commands[i].ability == S2W_HAMMER &&
                   (ability[i] == S2W_RESULT_OK || ability[i] == S2W_RESULT_MISSED);
        wants_cell[i] = false;
        duration[i] = 0;
        if (a == S2W_STOP) {
            result[i] = S2W_RESULT_NONE;
        } else if (a < S2W_FORWARD || a > S2W_STOP) {
            result[i] = S2W_RESULT_INVALID;
        } else if (!s2w_world_has_power(w, i)) {
            result[i] = S2W_RESULT_NO_ENERGY;
        } else if (r->motion != S2W_IDLE || swinging) {
            result[i] = S2W_RESULT_BUSY;
        } else if (a == S2W_TURN_LEFT || a == S2W_TURN_RIGHT) {
            result[i] = S2W_RESULT_OK;
            duration[i] = s2w_motion_rounds(w, i, w->config.turn_rounds, round);
        } else {
            int dir = a == S2W_FORWARD ? r->pose.dir : s2w_dir_opposite(r->pose.dir);

            if (!s2w_maze_is_open(&w->maze, r->pose.x, r->pose.y, dir)) {
                result[i] = S2W_RESULT_BUMPED;
            } else {
                wanted[i] = r->pose;
                wanted[i].x += s2w_dir_dx(dir);
                wanted[i].y += s2w_dir_dy(dir);
                wants_cell[i] = true;
                result[i] = S2W_RESULT_OK;
                duration[i] = s2w_motion_rounds(w, i, w->config.move_rounds, round);
            }
        }
    }

    /*
     * 2. A cell is granted only if no robot is in or entering it. If robots
     * ask for the same free cell, the one first in turn from the priority robot
     * gets it, and the priority passes on, so contests go round (with two
     * robots, they alternate). The station is always granted.
     * Decided for everyone before anything moves.
     */
    {
        bool contested = false;

        for (int i = 0; i < w->robot_count; i++) {
            granted[i] = wants_cell[i] && !taken_by_other(w, i, wanted[i].x, wanted[i].y);
            if (granted[i] && s2w_is_station(w, wanted[i].x, wanted[i].y))
                continue;
            for (int j = 0; j < w->robot_count && granted[i]; j++)
                if (j != i && wants_cell[j] && wanted[j].x == wanted[i].x &&
                    wanted[j].y == wanted[i].y &&
                    !taken_by_other(w, j, wanted[j].x, wanted[j].y)) {
                    contested = true;
                    if (turn(w, i) > turn(w, j))
                        granted[i] = false;
                }
            if (wants_cell[i] && !granted[i])
                result[i] = S2W_RESULT_BLOCKED;
        }
        if (contested)
            w->priority = (w->priority + 1) % w->robot_count;
    }

    /*
     * 3. Charge and start everything accepted. Per robot, in this order: the
     * jammer for the round it broadcast in, the ability, the motion. Abilities
     * only touch other robots' effect timers, which nothing reads until the
     * next round, so the robots' order does not matter.
     */
    for (int i = 0; i < w->robot_count; i++) {
        S2wRobot *r = &w->robot[i];

        r->compute_due = 0; /* the match has taken it from the round just played */
        if (s2w_ability_jamming(w, i, round))
            s2w_world_draw(w, i, S2W_USE_ABILITIES, w->config.ability[S2W_JAMMER].energy);
        if (ability[i] == S2W_RESULT_OK || ability[i] == S2W_RESULT_MISSED)
            s2w_ability_apply(w, i, commands[i].ability, round, targets[i]);

        if (granted[i]) {
            r->motion = S2W_MOVING;
            r->rounds_left = duration[i];
            r->target = wanted[i];
            s2w_world_draw(w, i, S2W_USE_MOTOR, w->config.energy.per_move);
        } else if (result[i] == S2W_RESULT_OK) {
            r->motion = S2W_TURNING;
            r->rounds_left = duration[i];
            r->target = r->pose;
            r->target.dir = commands[i].action == S2W_TURN_LEFT ? s2w_dir_left(r->pose.dir)
                                                                : s2w_dir_right(r->pose.dir);
            s2w_world_draw(w, i, S2W_USE_MOTOR, w->config.energy.per_turn);
        } else if (result[i] == S2W_RESULT_BUMPED) {
            r->bumps++;
        }
        if (result[i] != S2W_RESULT_NONE && result[i] != S2W_RESULT_BUSY)
            r->last_result = result[i];
        if (verdicts != NULL) {
            verdicts[i].action = result[i];
            verdicts[i].ability = ability[i];
        }
    }

    /* 4. Every motion advances one round; those that end put the robot in place. */
    for (int i = 0; i < w->robot_count; i++) {
        S2wRobot *r = &w->robot[i];

        if (r->motion == S2W_IDLE || --r->rounds_left > 0)
            continue;
        if (r->motion == S2W_MOVING)
            r->moves++;
        else
            r->turns++;
        r->pose = r->target;
        r->motion = S2W_IDLE;
        if (r->finished_round < 0 && s2w_is_station(w, r->pose.x, r->pose.y))
            r->finished_round = (int64_t)round;
    }

    /* 5. The station answers hackers with where the robots are now. */
    for (int i = 0; i < w->robot_count; i++)
        if (ability[i] == S2W_RESULT_OK && commands[i].ability == S2W_HACKER)
            s2w_ability_hack(w, i, round);
    w->round = round;
}

void s2w_world_step(S2wWorld *w, const S2wAction *actions, S2wResult *results) {
    S2wCommand commands[S2W_MAX_ROBOTS];
    S2wVerdict verdicts[S2W_MAX_ROBOTS];

    for (int i = 0; i < w->robot_count; i++) {
        commands[i].action = actions[i];
        commands[i].ability = S2W_ABILITY_NONE;
    }
    s2w_world_play(w, commands, verdicts);
    for (int i = 0; i < w->robot_count && results != NULL; i++)
        results[i] = verdicts[i].action;
}

bool s2w_world_all_finished(const S2wWorld *w) {
    for (int i = 0; i < w->robot_count; i++)
        if (w->robot[i].finished_round < 0)
            return false;
    return true;
}

void s2w_world_render(const S2wWorld *w, std::vector<char> *out) {
    S2wPose poses[S2W_MAX_ROBOTS];

    for (int i = 0; i < w->robot_count; i++)
        poses[i] = w->robot[i].pose;
    s2w_maze_render(&w->maze, poses, w->robot_count, out);
}

/* FNV-1a over the bytes of one 64-bit value. */
static uint64_t mix(uint64_t hash, int64_t value) {
    const unsigned char *bytes = (const unsigned char *)&value;

    for (size_t b = 0; b < sizeof value; b++)
        hash = (hash ^ bytes[b]) * 1099511628211ull;
    return hash;
}

uint64_t s2w_world_digest(const S2wWorld *w) {
    uint64_t hash = s2w_maze_digest(&w->maze);

    for (int i = 0; i < w->robot_count; i++) {
        const S2wRobot *r = &w->robot[i];
        const int64_t fields[] = {
            r->pose.x,          r->pose.y,           r->pose.dir,        r->motion,
            r->rounds_left,     r->target.x,         r->target.y,        r->target.dir,
            r->last_result,     r->finished_round,   r->moves,           r->bumps,
            r->turns,           r->energy.battery,   r->energy.cpu,      r->energy.motor,
            r->energy.sensors,  r->energy.abilities, r->energy.empty_round,
            r->jam_from,        r->jam_until,        r->disrupted_until, r->slowed_until,
            r->burdened_until,  r->compute_due,      r->hack.round,      r->hack.found,
            r->hack.ahead,      r->hack.right,       r->hack.heading,
        };

        for (size_t f = 0; f < sizeof fields / sizeof fields[0]; f++)
            hash = mix(hash, fields[f]);
        for (int a = 0; a < S2W_ABILITY_COUNT; a++) {
            hash = mix(hash, r->ready_round[a]);
            hash = mix(hash, r->used[a]);
            hash = mix(hash, r->landed[a]);
        }
        if (r->off) /* only then, so that every other world keeps the digest it had */
            hash = mix(hash, 1);
    }
    hash = mix(hash, w->priority);
    return mix(hash, w->round);
}
