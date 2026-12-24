/*
 * World simulator tests: mazes, movement, collisions, sensors, agents and
 * fairness. No emulator involved; the whole suite takes seconds.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "s2w/sim/agents.h"
#include "s2w/sim/maze.h"
#include "s2w/sim/rng.h"
#include "s2w/sim/world.h"
#include "test.h"

/* ---- helpers ----------------------------------------------------------- */

/* Defaults without noise or a battery, and one round per cell and per turn. */
static S2wWorldConfig quiet_config(int robots) {
    S2wWorldConfig c;

    s2w_world_config_init(&c);
    c.robot_count = robots;
    c.distance_noise_mm = 0;
    c.radar_noise_mm = 0;
    c.move_rounds = 1;
    c.turn_rounds = 1;
    c.energy.battery = 0; /* only the energy tests run out */
    return c;
}

static void make_world(S2wWorld *w, const S2wWorldConfig *c) {
    char error[256];

    CHECK_MSG(s2w_world_init(w, c, error, sizeof error) == 0, "%s", error);
}

/*
 * A width x height grid with every wall standing and the station in the
 * centre; the robots wait off the grid until put() places them.
 */
static void blank_world(S2wWorld *w, const S2wWorldConfig *c, int width, int height) {
    make_world(w, c);
    s2w_maze_init_closed(&w->maze, width, height);
    for (int i = 0; i < w->robot_count; i++) {
        w->robot[i].pose.x = -10 - i;
        w->robot[i].pose.y = -10;
    }
}

static void put(S2wWorld *w, int robot, int x, int y, int dir) {
    S2wPose p;

    p.x = x;
    p.y = y;
    p.dir = dir;
    CHECK_MSG(s2w_world_place(w, robot, p), "cannot place robot %d at %d,%d", robot, x, y);
}

/* Opens the passages along row y from x0 to x1. */
static void open_row(S2wWorld *w, int y, int x0, int x1) {
    for (int x = x0; x < x1; x++)
        CHECK(s2w_maze_set_open(&w->maze, x, y, S2W_EAST, true));
}

/* One round for a single robot; returns what happened to its action. */
static S2wResult act1(S2wWorld *w, S2wAction a) {
    S2wResult r;

    s2w_world_step(w, &a, &r);
    return r;
}

static void act2(S2wWorld *w, S2wAction a0, S2wAction a1, S2wResult out[2]) {
    S2wAction a[2] = {a0, a1};

    s2w_world_step(w, a, out);
}

static S2wSensors sense(S2wWorld *w, int robot) {
    S2wSensors s;

    s2w_world_sense(w, robot, &s);
    return s;
}

static int openings(const S2wMaze *m) {
    int n = 0;

    for (int y = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++)
            n += s2w_maze_is_open(m, x, y, S2W_EAST) + s2w_maze_is_open(m, x, y, S2W_SOUTH);
    return n;
}

/* Both sides of every wall agree, and the boundary is closed. */
static void check_consistent(const S2wMaze *m) {
    for (int y = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++)
            for (int d = 0; d < 4; d++) {
                int nx = x + s2w_dir_dx(d);
                int ny = y + s2w_dir_dy(d);
                bool open = s2w_maze_is_open(m, x, y, d);

                if (!s2w_maze_contains(m, nx, ny))
                    CHECK_MSG(!open, "boundary open at %d,%d dir %d", x, y, d);
                else
                    CHECK_EQ(open, s2w_maze_is_open(m, nx, ny, s2w_dir_opposite(d)));
            }
}

/* True if the maze looks the same after a half turn. Random mazes should not. */
static bool is_half_turn_symmetric(const S2wMaze *m) {
    for (int y = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++)
            for (int d = 0; d < 4; d++)
                if (s2w_maze_is_open(m, x, y, d) !=
                    s2w_maze_is_open(m, m->width - 1 - x, m->height - 1 - y, s2w_dir_opposite(d)))
                    return false;
    return true;
}

/* The start distance rule in maze.cpp: the largest distance enough cells share, scaled. */
static int expected_start_distance(const S2wMaze *m, int start_percent, int starts) {
    std::vector<int> d;
    std::vector<int> count;
    int largest = 0;
    int smallest = 0;
    int want = 0;

    s2w_maze_distances(m, m->station.x, m->station.y, &d);
    count.assign(d.size(), 0);
    for (size_t i = 0; i < d.size(); i++)
        if (d[i] > 0)
            count[d[i]]++;
    for (size_t k = 1; k < count.size(); k++)
        if (count[k] >= starts) {
            largest = (int)k;
            if (smallest == 0)
                smallest = (int)k;
        }
    for (int k = 1; k <= largest * start_percent / 100; k++)
        if (count[k] >= starts)
            want = k;
    return want != 0 ? want : smallest;
}

static int distance_to_station(const S2wMaze *m, S2wPose p) {
    std::vector<int> d;

    s2w_maze_distances(m, m->station.x, m->station.y, &d);
    return d[p.y * m->width + p.x];
}

static void check_connected(const S2wMaze *m) {
    std::vector<int> d;

    s2w_maze_distances(m, m->station.x, m->station.y, &d);
    for (size_t i = 0; i < d.size(); i++)
        CHECK_MSG(d[i] >= 0, "cell %zu unreachable", i);
}

static S2wMazeConfig maze_config(int width, int height, uint64_t seed, int loops) {
    S2wMazeConfig c;

    c.width = width;
    c.height = height;
    c.seed = seed;
    c.loop_percent = loops;
    c.start_percent = 100;
    c.starts = 2;
    return c;
}

static void generate(S2wMaze *m, const S2wMazeConfig *c) {
    char error[256];

    CHECK_MSG(s2w_maze_generate(m, c, error, sizeof error) == 0, "%s", error);
}

/* ---- random numbers ---------------------------------------------------- */

TEST(rng_sequence_is_fixed_by_seed_and_stream)
{
    S2wRng a, b, c;

    s2w_rng_seed(&a, 1, S2W_STREAM_MAZE);
    s2w_rng_seed(&b, 1, S2W_STREAM_MAZE);
    s2w_rng_seed(&c, 1, S2W_STREAM_SENSORS);
    /*
     * Fixed values: if these change, every recorded match and maze changes.
     * They must be the same on every compiler, libc and CPU.
     */
    CHECK_EQ(s2w_rng_next(&a), 0x309714ec38d33b4cull);
    CHECK_EQ(s2w_rng_next(&a), 0x1bc11473d28024a0ull);
    s2w_rng_next(&b);
    s2w_rng_next(&b);
    for (int i = 0; i < 1000; i++)
        CHECK_EQ(s2w_rng_next(&a), s2w_rng_next(&b));
    CHECK(s2w_rng_next(&a) != s2w_rng_next(&c));
}

TEST(rng_below_is_in_range_and_unbiased)
{
    static const uint32_t limits[] = {1, 2, 3, 7, 1000, 0x80000001u, 0xffffffffu};
    int counts[6] = {0};
    bool seen_low = false;
    bool seen_high = false;
    S2wRng r;

    s2w_rng_seed(&r, 42, 9);
    for (size_t i = 0; i < sizeof limits / sizeof limits[0]; i++)
        for (int n = 0; n < 10000; n++)
            CHECK(s2w_rng_below(&r, limits[i]) < limits[i]);
    for (int n = 0; n < 600000; n++)
        counts[s2w_rng_below(&r, 6)]++;
    for (int i = 0; i < 6; i++)
        CHECK_MSG(counts[i] > 98000 && counts[i] < 102000, "face %d: %d of 600000", i, counts[i]);
    for (int n = 0; n < 10000; n++) {
        int32_t v = s2w_rng_noise(&r, 5);

        CHECK(v >= -5 && v <= 5);
        seen_low |= v == -5;
        seen_high |= v == 5;
    }
    CHECK(seen_low && seen_high);
    CHECK_EQ(s2w_rng_noise(&r, 0), 0);
}

/* ---- mazes ------------------------------------------------------------- */

TEST(perfect_mazes_are_trees)
{
    static const int sizes[][2] = {{3, 3}, {4, 6}, {15, 15}, {30, 21}, {63, 64}};

    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
        for (uint64_t seed = 1; seed <= 40; seed++) {
            S2wMazeConfig c = maze_config(sizes[s][0], sizes[s][1], seed, 0);
            S2wMaze m;

            generate(&m, &c);
            /* A tree: connected, with exactly cells - 1 passages, so one path between any two cells. */
            CHECK_EQ(openings(&m), m.width * m.height - 1);
            check_connected(&m);
            check_consistent(&m);
        }
}

TEST(loops_add_passages_and_keep_every_cell_reachable)
{
    for (uint64_t seed = 1; seed <= 40; seed++) {
        S2wMazeConfig c = maze_config(21, 14, seed, 30);
        S2wMaze m;

        generate(&m, &c);
        CHECK(openings(&m) > m.width * m.height - 1);
        check_connected(&m);
        check_consistent(&m);
    }
    {
        /* 100%: every interior wall goes. */
        S2wMazeConfig c = maze_config(9, 8, 3, 100);
        S2wMaze m;

        generate(&m, &c);
        CHECK_EQ(openings(&m), (m.width - 1) * m.height + m.width * (m.height - 1));
    }
}

TEST(mazes_and_stations_are_random)
{
    std::vector<int> stations;
    int symmetric = 0;
    int middle = 0;

    for (uint64_t seed = 1; seed <= 60; seed++) {
        S2wMazeConfig c = maze_config(15, 15, seed, (int)(seed % 3) * 10);
        bool seen = false;
        S2wMaze m;
        int cell;

        generate(&m, &c);
        CHECK(s2w_maze_contains(&m, m.station.x, m.station.y));
        cell = m.station.y * m.width + m.station.x;
        for (size_t i = 0; i < stations.size(); i++)
            seen |= stations[i] == cell;
        if (!seen)
            stations.push_back(cell);
        middle += m.station.x == 7 && m.station.y == 7;
        symmetric += is_half_turn_symmetric(&m);
    }
    /* 60 draws from 225 cells give about 53 different stations. */
    CHECK_MSG(stations.size() > 30, "only %zu different stations", stations.size());
    CHECK(middle < 5);
    CHECK_EQ(symmetric, 0);
}

TEST(maze_generation_is_reproducible)
{
    S2wMazeConfig c = maze_config(15, 15, 1, 10);
    S2wMaze a, b, other;

    generate(&a, &c);
    generate(&b, &c);
    CHECK_EQ(s2w_maze_digest(&a), s2w_maze_digest(&b));
    /* A fixed fingerprint: a change here changes every maze a seed produces. */
    CHECK_EQ(s2w_maze_digest(&a), 0xe2b4849b241c9e1aull);
    c.seed = 2;
    generate(&other, &c);
    CHECK(s2w_maze_digest(&other) != s2w_maze_digest(&a));
}

TEST(starts_are_random_and_equally_far_from_the_station)
{
    for (uint64_t seed = 1; seed <= 60; seed++) {
        S2wMazeConfig c = maze_config(17, 12, seed, (int)(seed % 4) * 10);

        for (int percent = 100; percent > 0; percent -= 75) {
            S2wMaze m;
            int d;

            c.start_percent = percent;
            generate(&m, &c);
            d = distance_to_station(&m, m.start[0]);
            CHECK(d > 0);
            CHECK_EQ(distance_to_station(&m, m.start[1]), d);
            CHECK_EQ(d, expected_start_distance(&m, percent, 2));
            CHECK(m.start[0].x != m.start[1].x || m.start[0].y != m.start[1].y);
            for (int r = 0; r < 2; r++)
                CHECK(s2w_maze_is_open(&m, m.start[r].x, m.start[r].y, m.start[r].dir));
        }
    }
}

TEST(more_starts_are_different_and_equally_far_from_the_station)
{
    for (int starts = 3; starts <= S2W_MAZE_MAX_STARTS; starts++)
        for (uint64_t seed = 1; seed <= 30; seed++) {
            S2wMazeConfig c = maze_config(15, 15, seed, (int)(seed % 3) * 10);
            S2wMaze m;
            int d;

            c.starts = starts;
            c.start_percent = seed % 2 ? 100 : 40;
            generate(&m, &c);
            CHECK_EQ(m.start_count, starts);
            d = distance_to_station(&m, m.start[0]);
            CHECK(d > 0);
            CHECK_EQ(d, expected_start_distance(&m, c.start_percent, starts));
            for (int r = 0; r < starts; r++) {
                CHECK_EQ(distance_to_station(&m, m.start[r]), d);
                CHECK(s2w_maze_is_open(&m, m.start[r].x, m.start[r].y, m.start[r].dir));
                for (int q = 0; q < r; q++)
                    CHECK_MSG(m.start[q].x != m.start[r].x || m.start[q].y != m.start[r].y,
                              "seed %" PRIu64 ": starts %d and %d share a cell", seed, q, r);
            }
        }

    /* A maze too small for its starts is refused, and says why. */
    {
        S2wMazeConfig c = maze_config(3, 3, 1, 0);
        S2wMaze m;
        char error[256];

        c.starts = S2W_MAZE_MAX_STARTS;
        CHECK(s2w_maze_generate(&m, &c, error, sizeof error) != 0);
        CHECK_MSG(strstr(error, "8 cells are equally far") != NULL, "%s", error);
    }
}

TEST(every_robot_gets_a_start_and_two_robots_the_same_maze_as_ever)
{
    uint64_t pair = 0;

    for (int robots = 1; robots <= S2W_MAX_ROBOTS; robots++) {
        S2wWorldConfig c = quiet_config(robots);
        S2wWorld w;

        make_world(&w, &c);
        CHECK_EQ(w.maze.start_count, robots > 2 ? robots : 2);
        for (int i = 0; i < robots; i++)
            CHECK(w.robot[i].pose.x == w.maze.start[i].x &&
                  w.robot[i].pose.y == w.maze.start[i].y &&
                  w.robot[i].pose.dir == w.maze.start[i].dir);
        /* One robot plays the maze two would: it has two starts and uses the first. */
        if (robots == 1)
            pair = s2w_maze_digest(&w.maze);
        if (robots == 2)
            CHECK_EQ(s2w_maze_digest(&w.maze), pair);
        if (robots > 2)
            CHECK(s2w_maze_digest(&w.maze) != pair);
    }
}

TEST(bad_maze_settings_are_refused)
{
    static const int bad[][4] = {
        /* width, height, loop_percent, start_percent */
        {2, 15, 10, 100},  {15, 2, 10, 100},  {1, 1, 10, 100},  {257, 15, 10, 100},
        {15, 15, -1, 100}, {15, 15, 101, 100}, {15, 15, 10, 0},  {15, 15, 10, 101},
    };
    char error[256];

    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        S2wMazeConfig c = maze_config(bad[i][0], bad[i][1], 1, bad[i][2]);
        S2wMaze m;

        c.start_percent = bad[i][3];
        error[0] = '\0';
        CHECK_MSG(s2w_maze_generate(&m, &c, error, sizeof error) != 0, "case %zu accepted", i);
        CHECK(error[0] != '\0');
    }
}

/* ---- movement and collisions ------------------------------------------- */

TEST(moves_and_turns_take_their_configured_rounds)
{
    S2wWorldConfig c = quiet_config(1);
    S2wWorld w;

    c.move_rounds = 3;
    c.turn_rounds = 2;
    blank_world(&w, &c, 5, 3);
    open_row(&w, 1, 0, 4);
    put(&w, 0, 1, 1, S2W_EAST);

    CHECK_EQ(act1(&w, S2W_FORWARD), S2W_RESULT_OK);
    CHECK_EQ(w.robot[0].motion, S2W_MOVING);
    CHECK_EQ(w.robot[0].pose.x, 1); /* still in the cell it is leaving */
    act1(&w, S2W_STOP);
    CHECK_EQ(w.robot[0].pose.x, 1);
    act1(&w, S2W_STOP);
    CHECK_EQ(w.robot[0].pose.x, 2);
    CHECK_EQ(w.robot[0].motion, S2W_IDLE);
    CHECK_EQ(w.robot[0].moves, 1);

    /* Backward keeps the heading. */
    CHECK_EQ(act1(&w, S2W_BACKWARD), S2W_RESULT_OK);
    act1(&w, S2W_STOP);
    act1(&w, S2W_STOP);
    CHECK_EQ(w.robot[0].pose.x, 1);
    CHECK_EQ(w.robot[0].pose.dir, S2W_EAST);

    CHECK_EQ(act1(&w, S2W_TURN_LEFT), S2W_RESULT_OK);
    CHECK_EQ(w.robot[0].pose.dir, S2W_EAST);
    act1(&w, S2W_STOP);
    CHECK_EQ(w.robot[0].pose.dir, S2W_NORTH);
    act1(&w, S2W_TURN_RIGHT);
    act1(&w, S2W_STOP);
    act1(&w, S2W_TURN_RIGHT);
    act1(&w, S2W_STOP);
    CHECK_EQ(w.robot[0].pose.dir, S2W_SOUTH);
    CHECK_EQ(w.round, 12);
}

TEST(walls_refuse_movement)
{
    S2wWorldConfig c = quiet_config(1);
    S2wWorld w;

    blank_world(&w, &c, 3, 3);
    put(&w, 0, 0, 0, S2W_EAST);
    CHECK_EQ(act1(&w, S2W_FORWARD), S2W_RESULT_BUMPED);
    CHECK_EQ(act1(&w, S2W_BACKWARD), S2W_RESULT_BUMPED); /* the outer boundary */
    CHECK_EQ(w.robot[0].pose.x, 0);
    CHECK_EQ(w.robot[0].motion, S2W_IDLE);
    CHECK_EQ(w.robot[0].bumps, 2);
    CHECK_EQ(w.robot[0].last_result, S2W_RESULT_BUMPED);
}

TEST(a_busy_robot_ignores_new_actions)
{
    S2wWorldConfig c = quiet_config(1);
    S2wWorld w;

    c.move_rounds = 3;
    blank_world(&w, &c, 3, 1);
    open_row(&w, 0, 0, 2);
    put(&w, 0, 0, 0, S2W_EAST);
    act1(&w, S2W_FORWARD);
    CHECK_EQ(act1(&w, S2W_TURN_LEFT), S2W_RESULT_BUSY);
    CHECK_EQ(w.robot[0].last_result, S2W_RESULT_OK); /* BUSY is reported, not remembered */
    CHECK_EQ(act1(&w, (S2wAction)7), S2W_RESULT_INVALID);
    CHECK_EQ(w.robot[0].pose.x, 1);
    CHECK_EQ(w.robot[0].pose.dir, S2W_EAST);
}

TEST(random_driving_never_crosses_a_wall)
{
    for (uint64_t seed = 1; seed <= 10; seed++) {
        S2wWorldConfig c = quiet_config(2);
        S2wWorld w;
        S2wRng dice;

        c.maze.seed = seed;
        c.maze.loop_percent = 20;
        c.move_rounds = 1 + (int)(seed % 3);
        make_world(&w, &c);
        s2w_rng_seed(&dice, seed, 77);
        for (int round = 0; round < 5000; round++) {
            S2wPose before[2] = {w.robot[0].pose, w.robot[1].pose};
            S2wAction a[2] = {(S2wAction)s2w_rng_below(&dice, 5), (S2wAction)s2w_rng_below(&dice, 5)};

            s2w_world_step(&w, a, NULL);
            for (int i = 0; i < 2; i++) {
                const S2wPose *p = &w.robot[i].pose;
                int dx = p->x - before[i].x;
                int dy = p->y - before[i].y;

                CHECK(s2w_maze_contains(&w.maze, p->x, p->y));
                if (dx == 0 && dy == 0)
                    continue;
                /* One cell, through an open passage. */
                CHECK_MSG(abs(dx) + abs(dy) == 1, "jumped %d,%d", dx, dy);
                for (int d = 0; d < 4; d++)
                    if (s2w_dir_dx(d) == dx && s2w_dir_dy(d) == dy)
                        CHECK(s2w_maze_is_open(&w.maze, before[i].x, before[i].y, d));
            }
            if (w.robot[0].pose.x == w.robot[1].pose.x && w.robot[0].pose.y == w.robot[1].pose.y)
                CHECK(w.robot[0].pose.x == w.maze.station.x && w.robot[0].pose.y == w.maze.station.y);
        }
    }
}

TEST(robots_never_share_or_swap_cells)
{
    S2wWorldConfig c = quiet_config(2);
    S2wResult r[2];
    S2wWorld w;

    /* Face to face: neither can enter the other's cell, so no swap. */
    blank_world(&w, &c, 7, 3);
    open_row(&w, 0, 0, 6);
    put(&w, 0, 1, 0, S2W_EAST);
    put(&w, 1, 2, 0, S2W_WEST);
    act2(&w, S2W_FORWARD, S2W_FORWARD, r);
    CHECK_EQ(r[0], S2W_RESULT_BLOCKED);
    CHECK_EQ(r[1], S2W_RESULT_BLOCKED);
    CHECK_EQ(w.robot[0].pose.x, 1);
    CHECK_EQ(w.robot[1].pose.x, 2);

    /* A cell being left stays taken until the move ends. */
    c.move_rounds = 3;
    blank_world(&w, &c, 7, 3);
    open_row(&w, 0, 0, 6);
    put(&w, 0, 1, 0, S2W_EAST);
    put(&w, 1, 2, 0, S2W_EAST);
    act2(&w, S2W_STOP, S2W_FORWARD, r);
    act2(&w, S2W_FORWARD, S2W_STOP, r);
    CHECK_EQ(r[0], S2W_RESULT_BLOCKED);
    act2(&w, S2W_STOP, S2W_STOP, r); /* robot 1 arrives in cell 3 */
    act2(&w, S2W_FORWARD, S2W_STOP, r);
    CHECK_EQ(r[0], S2W_RESULT_OK);
}

TEST(contested_cells_alternate_between_robots)
{
    S2wWorldConfig c = quiet_config(2);
    S2wResult r[2];
    S2wWorld w;
    int wins[2] = {0, 0};
    int first;

    /* Both ask for cell 2 again and again: one gets it, and it alternates. */
    blank_world(&w, &c, 7, 3);
    open_row(&w, 0, 0, 6);
    first = w.priority;
    for (int contest = 0; contest < 4; contest++) {
        int winner = (first + contest) % 2;

        put(&w, 0, 1, 0, S2W_EAST);
        put(&w, 1, 3, 0, S2W_WEST);
        act2(&w, S2W_FORWARD, S2W_FORWARD, r);
        CHECK_EQ(r[winner], S2W_RESULT_OK);
        CHECK_EQ(r[1 - winner], S2W_RESULT_BLOCKED);
        CHECK_EQ(w.robot[winner].pose.x, 2);
    }

    /* Who wins the first contest is a coin seeded by the match seed. */
    for (uint64_t seed = 1; seed <= 40; seed++) {
        S2wWorldConfig s = quiet_config(2);
        S2wWorld v;

        s.maze.seed = seed;
        make_world(&v, &s);
        wins[v.priority]++;
    }
    CHECK_MSG(wins[0] > 5 && wins[1] > 5, "robot 0 first %d times, robot 1 %d times", wins[0],
              wins[1]);
}

TEST(contested_cells_go_round_among_more_robots)
{
    S2wWorldConfig c = quiet_config(4);
    S2wAction go[4] = {S2W_FORWARD, S2W_FORWARD, S2W_FORWARD, S2W_STOP};
    S2wResult r[4];
    S2wWorld w;

    /* Robots 0, 1 and 2 all ask for cell 2,1 again and again; robot 3 waits in a corner. */
    blank_world(&w, &c, 5, 5);
    CHECK(s2w_maze_set_open(&w.maze, 1, 1, S2W_EAST, true));
    CHECK(s2w_maze_set_open(&w.maze, 2, 1, S2W_EAST, true));
    CHECK(s2w_maze_set_open(&w.maze, 2, 0, S2W_SOUTH, true));
    put(&w, 3, 0, 4, S2W_NORTH);
    for (int contest = 0; contest < 8; contest++) {
        int priority = w.priority;
        /* The priority robot when it asks; when it does not (robot 3), the next one in turn. */
        int winner = priority == 3 ? 0 : priority;

        put(&w, 0, 1, 1, S2W_EAST);
        put(&w, 1, 3, 1, S2W_WEST);
        put(&w, 2, 2, 0, S2W_SOUTH);
        s2w_world_step(&w, go, r);
        for (int i = 0; i < 3; i++)
            CHECK_MSG(r[i] == (i == winner ? S2W_RESULT_OK : S2W_RESULT_BLOCKED),
                      "contest %d, priority %d: robot %d got %d", contest, priority, i, r[i]);
        CHECK(w.robot[winner].pose.x == 2 && w.robot[winner].pose.y == 1);
        CHECK_EQ(w.priority, (priority + 1) % 4);
    }
}

TEST(collisions_do_not_depend_on_robot_order)
{
    /* Same situation with the robots' numbers swapped: the same results, swapped. */
    for (int swap = 0; swap < 2; swap++) {
        S2wWorldConfig c = quiet_config(2);
        S2wResult r[2];
        S2wWorld w;
        int a = swap;
        int b = 1 - swap;

        blank_world(&w, &c, 7, 3);
        open_row(&w, 0, 0, 6);
        put(&w, a, 1, 0, S2W_EAST);
        put(&w, b, 4, 0, S2W_WEST);
        act2(&w, S2W_FORWARD, S2W_FORWARD, r); /* cells 2 and 3: both granted */
        CHECK_EQ(r[a], S2W_RESULT_OK);
        CHECK_EQ(r[b], S2W_RESULT_OK);
        act2(&w, S2W_FORWARD, S2W_FORWARD, r); /* now face to face */
        CHECK_EQ(r[a], S2W_RESULT_BLOCKED);
        CHECK_EQ(r[b], S2W_RESULT_BLOCKED);
        CHECK_EQ(w.robot[a].pose.x, 2);
        CHECK_EQ(w.robot[b].pose.x, 3);
    }
}

TEST(the_station_admits_both_robots_for_a_tie)
{
    S2wWorldConfig c = quiet_config(2);
    S2wResult r[2];
    S2wWorld w;

    blank_world(&w, &c, 5, 1); /* station at 2,0 */
    open_row(&w, 0, 0, 4);
    put(&w, 0, 1, 0, S2W_EAST);
    put(&w, 1, 3, 0, S2W_WEST);
    act2(&w, S2W_FORWARD, S2W_FORWARD, r);
    CHECK_EQ(r[0], S2W_RESULT_OK);
    CHECK_EQ(r[1], S2W_RESULT_OK);
    CHECK_EQ(w.robot[0].finished_round, 1);
    CHECK_EQ(w.robot[1].finished_round, 1);
    CHECK(s2w_world_all_finished(&w));
}

/* ---- sensors ----------------------------------------------------------- */

TEST(distance_sensors_read_to_the_nearest_wall)
{
    S2wWorldConfig c = quiet_config(1);
    S2wSensors s;
    S2wWorld w;

    /* A corridor along row 1 of a 7 x 3 grid; cells are 200 mm. */
    blank_world(&w, &c, 7, 3);
    open_row(&w, 1, 0, 6);
    put(&w, 0, 1, 1, S2W_EAST);
    s = sense(&w, 0);
    CHECK_EQ(s.front_mm, 5 * 200 + 100); /* five open cells, then the boundary */
    CHECK_EQ(s.back_mm, 1 * 200 + 100);
    CHECK_EQ(s.left_mm, 100);            /* the wall of its own cell */
    CHECK_EQ(s.right_mm, 100);

    /* The same place facing north: the readings rotate with the robot. */
    put(&w, 0, 1, 1, S2W_NORTH);
    s = sense(&w, 0);
    CHECK_EQ(s.front_mm, 100);
    CHECK_EQ(s.right_mm, 1100);
    CHECK_EQ(s.back_mm, 100);
    CHECK_EQ(s.left_mm, 300);

    /* Range: inclusive, and S2W_NO_READING beyond. */
    w.config.distance_range_mm = 1100;
    CHECK_EQ(sense(&w, 0).right_mm, 1100);
    w.config.distance_range_mm = 1099;
    CHECK_EQ(sense(&w, 0).right_mm, S2W_NO_READING);
}

TEST(distance_sensors_see_the_other_robot_but_not_through_the_station)
{
    S2wWorldConfig c = quiet_config(2);
    S2wWorld w;

    blank_world(&w, &c, 7, 3); /* station at 3,1 */
    open_row(&w, 1, 0, 6);
    put(&w, 0, 1, 1, S2W_EAST);
    put(&w, 1, 5, 1, S2W_WEST);
    CHECK_EQ(sense(&w, 0).front_mm, 3 * 200 + 100); /* up to the cell robot 1 is in */
    CHECK_EQ(sense(&w, 1).front_mm, 3 * 200 + 100);
    /* A robot docked in the station hides nothing. */
    put(&w, 1, 3, 1, S2W_WEST);
    CHECK_EQ(sense(&w, 0).front_mm, 1100);
}

TEST(sensor_noise_is_bounded_and_reproducible)
{
    S2wWorldConfig c = quiet_config(1);
    S2wWorld a, b;
    bool low = false;
    bool high = false;

    c.distance_noise_mm = 30;
    c.radar_noise_mm = 40;
    make_world(&a, &c);
    make_world(&b, &c);
    for (int i = 0; i < 2000; i++) {
        S2wSensors exact;
        S2wSensors x = sense(&a, 0);
        S2wSensors y = sense(&b, 0);
        S2wWorldConfig quiet = a.config;

        CHECK(memcmp(&x, &y, sizeof x) == 0);
        /* What the same place reads without noise. */
        {
            S2wWorld clean;

            quiet.distance_noise_mm = 0;
            quiet.radar_noise_mm = 0;
            make_world(&clean, &quiet);
            exact = sense(&clean, 0);
        }
        CHECK(abs(x.front_mm - exact.front_mm) <= 30);
        CHECK(abs(x.left_mm - exact.left_mm) <= 30);
        CHECK(abs(x.radar_mm - exact.radar_mm) <= 40);
        low |= x.front_mm - exact.front_mm == -30;
        high |= x.front_mm - exact.front_mm == 30;
    }
    CHECK(low && high);
}

TEST(radar_measures_straight_line_distance)
{
    S2wWorldConfig c = quiet_config(1);
    S2wWorld w;

    blank_world(&w, &c, 9, 9); /* station at 4,4; walls do not matter to radio */
    put(&w, 0, 1, 0, S2W_NORTH);
    CHECK_EQ(sense(&w, 0).radar_mm, 1000); /* 3 by 4 cells: 5 cells */
    put(&w, 0, 0, 0, S2W_EAST);
    CHECK_EQ(sense(&w, 0).radar_mm, 1131); /* floor(200 * sqrt(32)) */
    put(&w, 0, 4, 4, S2W_EAST);
    CHECK_EQ(sense(&w, 0).radar_mm, 0);
    w.config.radar_range_mm = 1000;
    put(&w, 0, 1, 0, S2W_NORTH);
    CHECK_EQ(sense(&w, 0).radar_mm, 1000);
    put(&w, 0, 0, 0, S2W_NORTH);
    CHECK_EQ(sense(&w, 0).radar_mm, S2W_NO_READING);
}

/* ---- agents ------------------------------------------------------------ */

static S2wWorldConfig agent_config(uint64_t seed, int width, int height, int loops) {
    S2wWorldConfig c;

    s2w_world_config_init(&c); /* default timing and noise */
    c.energy.battery = 0;      /* some of these runs are long */
    c.robot_count = 1;
    c.maze.seed = seed;
    c.maze.width = width;
    c.maze.height = height;
    c.maze.loop_percent = loops;
    return c;
}

static bool run_explorer(S2wWorld *w, uint32_t max_rounds) {
    S2wExplorer e[S2W_MAX_ROBOTS];
    S2wController ctl[S2W_MAX_ROBOTS];
    void *states[S2W_MAX_ROBOTS];

    for (int i = 0; i < w->robot_count; i++) {
        s2w_explorer_init(&e[i], w->config.cell_mm, S2W_MAZE_MAX_SIDE, 8 + 16 * i);
        ctl[i] = s2w_explorer_act;
        states[i] = &e[i];
    }
    return s2w_run(w, ctl, states, max_rounds);
}

TEST(wall_follower_solves_perfect_mazes)
{
    for (uint64_t seed = 1; seed <= 100; seed++) {
        S2wWorldConfig c = agent_config(seed, seed % 2 ? 15 : 25, seed % 2 ? 15 : 9, 0);
        S2wWallFollower f;
        S2wController ctl = s2w_wall_follower_act;
        void *state = &f;
        S2wWorld w;

        make_world(&w, &c);
        s2w_wall_follower_init(&f, c.cell_mm, seed % 3 != 0);
        CHECK_MSG(s2w_run(&w, &ctl, &state, 50000), "seed %" PRIu64 " not solved", seed);
        CHECK_EQ(w.robot[0].bumps, 0);
    }
}

TEST(explorer_solves_mazes_with_and_without_loops)
{
    static const int loops[] = {0, 10, 30, 100};

    for (uint64_t seed = 1; seed <= 100; seed++) {
        S2wWorldConfig c = agent_config(seed, seed % 2 ? 15 : 31, seed % 2 ? 15 : 21,
                                        loops[seed % 4]);
        S2wWorld w;

        if (seed % 5 == 0)
            c.distance_noise_mm = 90; /* close to the half-cell limit */
        make_world(&w, &c);
        CHECK_MSG(run_explorer(&w, 100000), "seed %" PRIu64 " not solved", seed);
        CHECK_EQ(w.robot[0].bumps, 0);
    }
}

TEST(two_explorers_can_race_to_the_station)
{
    /* Their paths cross and they meet; neither may get stuck for good. */
    for (uint64_t seed = 1; seed <= 60; seed++) {
        S2wWorldConfig c = agent_config(seed, seed % 2 ? 15 : 21, 15, (int)(seed % 3) * 10);
        S2wWorld w;

        c.robot_count = 2;
        make_world(&w, &c);
        CHECK_MSG(run_explorer(&w, 100000), "seed %" PRIu64 ": rounds %" PRId64 " and %" PRId64,
                  seed, w.robot[0].finished_round, w.robot[1].finished_round);
        CHECK_EQ(w.robot[0].bumps + w.robot[1].bumps, 0);
    }
}

TEST(eight_explorers_can_race_to_the_station)
{
    for (uint64_t seed = 1; seed <= 20; seed++) {
        S2wWorldConfig c = agent_config(seed, 15, 15, (int)(seed % 3) * 10);
        S2wWorld w;
        int arrived = 0;

        c.robot_count = S2W_MAX_ROBOTS;
        make_world(&w, &c);
        run_explorer(&w, 100000);
        for (int i = 0; i < S2W_MAX_ROBOTS; i++)
            arrived += w.robot[i].finished_round >= 0;
        CHECK_MSG(arrived == S2W_MAX_ROBOTS, "seed %" PRIu64 ": %d of 8 arrived", seed, arrived);
    }
}

TEST(a_whole_run_is_reproducible)
{
    S2wWorldConfig c = agent_config(5, 21, 21, 20);
    S2wWorld a, b;

    c.robot_count = 2;
    make_world(&a, &c);
    make_world(&b, &c);
    CHECK(run_explorer(&a, 100000));
    CHECK(run_explorer(&b, 100000));
    CHECK_EQ(s2w_world_digest(&a), s2w_world_digest(&b));
    CHECK_EQ(a.round, b.round);
}

/* ---- energy ------------------------------------------------------------ */

/* A one-row world with a battery and the given prices; the robot faces east at x = 0. */
static void energy_world(S2wWorld *w, int robots, int64_t battery, int64_t per_move,
                         int64_t per_turn, int64_t per_reading, int64_t per_instruction) {
    S2wWorldConfig c = quiet_config(robots);

    c.energy.battery = battery;
    c.energy.per_move = per_move;
    c.energy.per_turn = per_turn;
    c.energy.per_reading = per_reading;
    c.energy.per_instruction = per_instruction;
    blank_world(w, &c, 5, 3); /* the station is at 2,1, off row 0 */
    open_row(w, 0, 0, 4);
    put(w, 0, 0, 0, S2W_EAST);
}

/* Everything drawn plus what is left is the full charge. */
static void check_books_balance(const S2wWorld *w, int robot) {
    const S2wEnergy *e = &w->robot[robot].energy;

    CHECK_EQ(e->battery + e->cpu + e->motor + e->sensors + e->abilities,
             w->config.energy.battery);
}

TEST(moves_turns_readings_and_instructions_are_charged)
{
    S2wWorld w;
    S2wObservation o;
    const S2wEnergy *e = &w.robot[0].energy;

    energy_world(&w, 1, 1000000, 100, 30, 7, 2);
    CHECK_EQ(e->battery, 1000000);

    /* A move is charged in the round it starts; refused and ignored actions cost nothing. */
    CHECK_EQ(act1(&w, S2W_FORWARD), S2W_RESULT_OK);
    CHECK_EQ(e->motor, 100);
    CHECK_EQ(act1(&w, S2W_BACKWARD), S2W_RESULT_OK); /* from x = 1 */
    CHECK_EQ(act1(&w, S2W_TURN_LEFT), S2W_RESULT_OK);
    CHECK_EQ(e->motor, 230);
    CHECK_EQ(act1(&w, S2W_BACKWARD), S2W_RESULT_BUMPED); /* facing north: the wall behind */
    CHECK_EQ(act1(&w, S2W_STOP), S2W_RESULT_NONE);
    CHECK_EQ(e->motor, 230);
    CHECK_EQ(w.robot[0].moves, 2);
    CHECK_EQ(w.robot[0].turns, 1);

    sense(&w, 0);
    s2w_world_observe(&w, 0, &o);
    CHECK_EQ(e->sensors, 14);
    s2w_world_spend_cpu(&w, 0, 1000);
    CHECK_EQ(e->cpu, 2000);
    CHECK_EQ(e->battery, 1000000 - 230 - 14 - 2000);
    CHECK_EQ(o.battery, 1000000 - 230 - 14); /* as of the observation */
    CHECK_EQ(e->empty_round, -1);
    check_books_balance(&w, 0);
}

TEST(an_empty_battery_stops_the_robot_after_its_last_motion)
{
    S2wWorld w;
    S2wSensors s;
    const S2wRobot *r = &w.robot[0];

    energy_world(&w, 1, 250, 100, 0, 0, 0);
    w.config.move_rounds = 2;
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(act1(&w, S2W_FORWARD), S2W_RESULT_OK);
        act1(&w, S2W_STOP);
    }
    CHECK_EQ(r->energy.battery, 50);

    /* The third move costs more than is left: it starts, and empties the battery. */
    CHECK_EQ(act1(&w, S2W_FORWARD), S2W_RESULT_OK);
    CHECK_EQ(r->energy.battery, 0);
    CHECK_EQ(r->energy.motor, 250);
    CHECK_EQ(r->energy.empty_round, 5);
    CHECK(!s2w_world_has_power(&w, 0));
    CHECK(s2w_world_racing(&w, 0)); /* still moving: it might yet arrive */
    act1(&w, S2W_STOP);
    CHECK_EQ(r->pose.x, 3);
    CHECK(!s2w_world_racing(&w, 0));
    CHECK(s2w_world_over(&w));

    /* From now on: no actions and no readings. */
    CHECK_EQ(act1(&w, S2W_FORWARD), S2W_RESULT_NO_ENERGY);
    CHECK_EQ(act1(&w, S2W_TURN_LEFT), S2W_RESULT_NO_ENERGY);
    CHECK_EQ(r->pose.x, 3);
    CHECK_EQ(r->last_result, S2W_RESULT_NO_ENERGY);
    s = sense(&w, 0);
    CHECK(s.front_mm == S2W_NO_READING && s.left_mm == S2W_NO_READING &&
          s.radar_mm == S2W_NO_READING);
    check_books_balance(&w, 0);
}

TEST(a_robot_without_power_still_blocks_the_way)
{
    S2wWorld w;
    S2wResult res[2];

    energy_world(&w, 2, 100, 10, 0, 0, 1);
    put(&w, 1, 3, 0, S2W_WEST);
    s2w_world_spend_cpu(&w, 1, 1000); /* thinks itself flat */
    CHECK_EQ(w.robot[1].energy.cpu, 100);
    CHECK(!s2w_world_has_power(&w, 1));
    CHECK_EQ(w.robot[1].energy.empty_round, 1);

    act2(&w, S2W_FORWARD, S2W_FORWARD, res);
    CHECK_EQ(res[0], S2W_RESULT_OK);
    CHECK_EQ(res[1], S2W_RESULT_NO_ENERGY);
    act2(&w, S2W_FORWARD, S2W_STOP, res);
    CHECK_EQ(w.robot[0].pose.x, 2);
    act2(&w, S2W_FORWARD, S2W_STOP, res);
    CHECK_EQ(res[0], S2W_RESULT_BLOCKED);
    CHECK_EQ(sense(&w, 0).front_mm, 100);
    CHECK(!s2w_world_over(&w)); /* robot 0 can still arrive */
}

TEST(without_a_battery_use_is_counted_but_never_runs_out)
{
    S2wWorld w;
    const S2wEnergy *e = &w.robot[0].energy;

    energy_world(&w, 1, 0, 100, 0, 0, 3);
    CHECK_EQ(e->battery, -1);
    s2w_world_spend_cpu(&w, 0, 10);
    CHECK_EQ(e->cpu, 30);
    s2w_world_spend_cpu(&w, 0, UINT64_MAX);
    s2w_world_spend_cpu(&w, 0, UINT64_MAX);
    CHECK_EQ(e->cpu, INT64_MAX); /* capped, not wrapped */
    CHECK(s2w_world_has_power(&w, 0));
    CHECK_EQ(act1(&w, S2W_FORWARD), S2W_RESULT_OK);
    CHECK_EQ(e->motor, 100);
    CHECK_EQ(e->empty_round, -1);
}

/* What a match does to a robot whose emulator failed: like an empty battery, at any charge. */
TEST(a_robot_switched_off_finishes_its_motion_and_stands_still)
{
    S2wWorld w, before;
    S2wResult res[2];

    energy_world(&w, 2, 0, 100, 0, 0, 0);
    w.config.move_rounds = 2;
    put(&w, 1, 3, 0, S2W_WEST);
    act2(&w, S2W_FORWARD, S2W_FORWARD, res);
    CHECK_EQ(res[0], S2W_RESULT_OK);
    before = w;
    s2w_world_switch_off(&w, 0);
    CHECK(s2w_world_digest(&w) != s2w_world_digest(&before));
    CHECK(!s2w_world_has_power(&w, 0) && s2w_world_has_power(&w, 1));
    CHECK(s2w_world_racing(&w, 0)); /* still moving: it might yet arrive */

    act2(&w, S2W_FORWARD, S2W_STOP, res);
    CHECK_EQ(res[0], S2W_RESULT_NO_ENERGY);
    CHECK_EQ(w.robot[0].pose.x, 1);
    CHECK(!s2w_world_racing(&w, 0));
    CHECK_EQ(sense(&w, 0).front_mm, S2W_NO_READING);
    act2(&w, S2W_TURN_LEFT, S2W_FORWARD, res);
    CHECK_EQ(res[0], S2W_RESULT_NO_ENERGY);
    CHECK_EQ(res[1], S2W_RESULT_BLOCKED); /* it still stands in the way */
    CHECK_EQ(w.robot[0].energy.motor, 100);
    CHECK_EQ(w.robot[0].energy.empty_round, -1);
    CHECK(!s2w_world_over(&w)); /* robot 1 can still arrive */
    s2w_world_switch_off(&w, 1);
    CHECK(s2w_world_over(&w));
}

/* A native explorer with a small battery runs out, and the run ends there. */
TEST(a_run_ends_when_every_robot_is_out_of_energy)
{
    S2wWorldConfig c = agent_config(1, 9, 9, 10);
    S2wExplorer e;
    S2wController ctl = s2w_explorer_act;
    void *state = &e;
    S2wWorld w;

    c.energy.battery = 1000000;
    make_world(&w, &c);
    s2w_explorer_init(&e, c.cell_mm, S2W_MAZE_MAX_SIDE, 8);
    CHECK(!s2w_run(&w, &ctl, &state, 100000));
    CHECK(s2w_world_over(&w));
    CHECK(w.round < 1000);
    CHECK_EQ(w.robot[0].finished_round, -1);
    CHECK_EQ(w.robot[0].energy.battery, 0);
    CHECK(w.robot[0].energy.empty_round > 0);
    CHECK(w.robot[0].energy.motor > 0 && w.robot[0].energy.sensors > 0);
    CHECK_EQ(w.robot[0].energy.cpu, 0); /* native agents are never charged for thinking */
    check_books_balance(&w, 0);
}

/* ---- configuration and drawing ----------------------------------------- */

/* ---- abilities (Milestone 5) ------------------------------------------- */

/* A 7 x 3 grid with row 0 open from end to end; the station is at 3,1, off the row. */
static void ability_world(S2wWorld *w, const S2wWorldConfig *c) {
    blank_world(w, c, 7, 3);
    open_row(w, 0, 0, 6);
}

/* One round for two robots: a movement and an ability each. */
static void play2(S2wWorld *w, S2wAction a0, int b0, S2wAction a1, int b1, S2wVerdict out[2]) {
    S2wCommand cmd[2];

    cmd[0].action = a0;
    cmd[0].ability = b0;
    cmd[1].action = a1;
    cmd[1].ability = b1;
    s2w_world_play(w, cmd, out);
}

/* `n` rounds in which no robot does anything. */
static void idle(S2wWorld *w, int n) {
    S2wAction stop[S2W_MAX_ROBOTS];

    for (int i = 0; i < S2W_MAX_ROBOTS; i++)
        stop[i] = S2W_STOP;
    for (int k = 0; k < n; k++)
        s2w_world_step(w, stop, NULL);
}

/* Idles until robot `robot` stands still; returns the rounds that took. */
static int finish_motion(S2wWorld *w, int robot) {
    int n = 0;

    while (w->robot[robot].motion != S2W_IDLE) {
        idle(w, 1);
        n++;
    }
    return n;
}

static bool same_distances(const S2wSensors *a, const S2wSensors *b) {
    return a->front_mm == b->front_mm && a->right_mm == b->right_mm &&
           a->back_mm == b->back_mm && a->left_mm == b->left_mm;
}

TEST(abilities_are_checked_before_they_are_used)
{
    S2wWorldConfig c = quiet_config(2);
    S2wWorld w;
    S2wVerdict v[2];
    int64_t hack_price;

    c.move_rounds = 3;
    c.ability[S2W_HACKER].cooldown = 3;
    c.ability[S2W_JAMMER].enabled = false;
    ability_world(&w, &c);
    put(&w, 0, 0, 0, S2W_EAST);
    put(&w, 1, 6, 0, S2W_WEST);

    /* Not an ability, or switched off: nothing happens. */
    play2(&w, S2W_STOP, S2W_ABILITY_NONE, S2W_STOP, 5, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_NONE);
    CHECK_EQ(v[1].ability, S2W_RESULT_INVALID);
    play2(&w, S2W_STOP, -1, S2W_STOP, S2W_JAMMER, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_INVALID);
    CHECK_EQ(v[1].ability, S2W_RESULT_UNAVAILABLE);
    CHECK_EQ(w.robot[1].jam_until, 0);

    /* A cooldown of 3: used in round 3, the hacker works again in round 6. */
    play2(&w, S2W_STOP, S2W_HACKER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    for (int k = 0; k < 2; k++) {
        play2(&w, S2W_STOP, S2W_HACKER, S2W_STOP, S2W_ABILITY_NONE, v);
        CHECK_EQ(v[0].ability, S2W_RESULT_COOLDOWN);
    }
    play2(&w, S2W_STOP, S2W_HACKER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    CHECK_EQ(w.round, 6);
    CHECK_EQ(w.robot[0].used[S2W_HACKER], 2);

    /* The hammer needs the robot to stand still. */
    play2(&w, S2W_FORWARD, S2W_ABILITY_NONE, S2W_STOP, S2W_ABILITY_NONE, v);
    play2(&w, S2W_STOP, S2W_HAMMER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_BUSY);

    /* The hacker needs the station's signal: robot 1 is 632 mm from it. */
    w.config.radar_range_mm = 600;
    play2(&w, S2W_STOP, S2W_ABILITY_NONE, S2W_STOP, S2W_HACKER, v);
    CHECK_EQ(v[1].ability, S2W_RESULT_OUT_OF_RANGE);
    w.config.radar_range_mm = 700;
    play2(&w, S2W_STOP, S2W_ABILITY_NONE, S2W_STOP, S2W_HACKER, v);
    CHECK_EQ(v[1].ability, S2W_RESULT_OK);

    /* Only accepted uses are charged: robot 0's two hacks, robot 1's one. */
    hack_price = c.ability[S2W_HACKER].energy +
                 c.ability[S2W_HACKER].compute * c.energy.per_instruction;
    CHECK_EQ(w.robot[0].energy.abilities, 2 * hack_price);
    CHECK_EQ(w.robot[1].energy.abilities, hack_price);
    CHECK_EQ(w.robot[0].used[S2W_HAMMER], 0);

    /* Without power, nothing works. */
    w.config.energy.battery = 100;
    put(&w, 0, 0, 0, S2W_EAST);
    s2w_world_spend_cpu(&w, 0, 100);
    play2(&w, S2W_STOP, S2W_SPEAKER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_NO_ENERGY);
}

TEST(the_speaker_scrambles_distance_readings_within_reach)
{
    S2wWorldConfig c = quiet_config(2);
    S2wWorld w;
    S2wWorld calm; /* the same world, without the speaker */
    S2wWorld *both[2] = {&w, &calm};
    S2wVerdict v[2];

    c.distance_noise_mm = 10;
    c.radar_noise_mm = 20;
    c.ability[S2W_SPEAKER].rounds = 5;
    c.ability[S2W_SPEAKER].range_mm = 400;
    c.ability[S2W_SPEAKER].cooldown = 1;
    for (int k = 0; k < 2; k++) {
        ability_world(both[k], &c);
        put(both[k], 0, 1, 0, S2W_EAST);
        put(both[k], 1, 3, 0, S2W_WEST); /* 2 cells, 400 mm: within reach */
    }

    play2(&w, S2W_STOP, S2W_SPEAKER, S2W_STOP, S2W_ABILITY_NONE, v);
    idle(&calm, 1);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    CHECK_EQ(w.robot[1].disrupted_until, 6);
    CHECK_EQ(w.robot[0].disrupted_until, 0);
    CHECK_EQ(w.robot[0].landed[S2W_SPEAKER], 1);

    /* Rounds 2 to 6: robot 1's four distances are noise. Its radar, and robot 0, are not. */
    for (int round = 2; round <= 8; round++) {
        S2wSensors a = sense(&w, 1);
        S2wSensors b = sense(&calm, 1);
        S2wSensors a0 = sense(&w, 0);
        S2wSensors b0 = sense(&calm, 0);
        const int32_t mm[4] = {a.front_mm, a.right_mm, a.back_mm, a.left_mm};

        CHECK_EQ(a.radar_mm, b.radar_mm);
        CHECK(same_distances(&a0, &b0));
        if (round <= 6) {
            CHECK_MSG(!same_distances(&a, &b), "round %d: not scrambled", round);
            for (int k = 0; k < 4; k++)
                CHECK(mm[k] >= 0 && mm[k] <= c.distance_range_mm);
        } else {
            /* The sensor noise stream was not disturbed. */
            CHECK_MSG(same_distances(&a, &b), "round %d: still scrambled", round);
        }
        idle(&w, 1);
        idle(&calm, 1);
    }

    /* Out of reach (800 mm): used and paid for, but nobody is disrupted. */
    put(&w, 1, 5, 0, S2W_WEST);
    play2(&w, S2W_STOP, S2W_SPEAKER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_MISSED);
    CHECK_EQ(w.robot[1].disrupted_until, 0);
    CHECK_EQ(w.robot[0].used[S2W_SPEAKER], 2);
    CHECK_EQ(w.robot[0].landed[S2W_SPEAKER], 1);
    CHECK_EQ(w.robot[0].energy.abilities, 2 * (500000 + 10000));

    /* A robot that has reached the station is out of play, even within reach (283 mm). */
    CHECK(s2w_maze_set_open(&w.maze, 3, 0, S2W_SOUTH, true));
    put(&w, 1, 3, 0, S2W_SOUTH);
    put(&w, 0, 2, 0, S2W_EAST);
    play2(&w, S2W_STOP, S2W_ABILITY_NONE, S2W_FORWARD, S2W_ABILITY_NONE, v);
    CHECK(w.robot[1].finished_round > 0);
    play2(&w, S2W_STOP, S2W_SPEAKER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_MISSED);
    CHECK_EQ(w.robot[1].disrupted_until, 0);
}

TEST(the_jammer_pulls_other_robots_radar_toward_it)
{
    S2wWorldConfig c = quiet_config(2);
    S2wWorld w;
    S2wVerdict v[2];

    c.energy.battery = 10000000;
    c.energy.per_reading = 0;
    c.energy.per_instruction = 2;
    c.ability[S2W_JAMMER].rounds = 4;
    c.ability[S2W_JAMMER].energy = 1000;
    c.ability[S2W_JAMMER].compute = 300;
    ability_world(&w, &c);
    put(&w, 0, 0, 0, S2W_EAST); /* the jammer, 632 mm from the station */
    put(&w, 1, 6, 0, S2W_WEST); /* 632 mm from the station, 1200 mm from the jammer */
    CHECK_EQ(sense(&w, 1).radar_mm, 632);

    play2(&w, S2W_STOP, S2W_JAMMER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    CHECK_EQ(w.robot[0].energy.abilities, 600); /* its instructions; it broadcasts from round 2 */

    /*
     * Rounds 2 to 5. The jammer is 4 times as strong as the station, so robot 1
     * reads 10 * 632 * 1200 / isqrt(100 * 1200^2 + 400 * 632^2) = 435 mm.
     */
    for (int round = 2; round <= 6; round++) {
        CHECK_MSG(sense(&w, 1).radar_mm == (round <= 5 ? 435 : 632), "round %d", round);
        CHECK_EQ(sense(&w, 0).radar_mm, 632); /* a jammer does not mislead its own radar */
        idle(&w, 1);
    }
    CHECK_EQ(w.robot[0].energy.abilities, 600 + 4 * 1000); /* drained in rounds 2 to 5 */
    CHECK_EQ(w.robot[0].landed[S2W_JAMMER], 4);
    check_books_balance(&w, 0);

    /* With 1500 left after starting it, the jammer drains the battery in round 3 and goes quiet. */
    w.config.energy.battery = 2100;
    put(&w, 0, 0, 0, S2W_EAST);
    play2(&w, S2W_STOP, S2W_JAMMER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(w.robot[0].energy.battery, 1500);
    for (int round = w.round + 1, k = 0; k < 3; k++, round++) {
        CHECK_MSG(sense(&w, 1).radar_mm == (k < 2 ? 435 : 632), "round %d", round);
        idle(&w, 1);
    }
    CHECK_EQ(w.robot[0].energy.battery, 0);
    CHECK_EQ(w.robot[0].energy.empty_round, (int64_t)w.round - 1);
    check_books_balance(&w, 0);
}

TEST(the_hammer_slows_its_victim_a_lot_and_its_user_a_little)
{
    S2wWorldConfig c = quiet_config(2);
    S2wWorld w;
    S2wVerdict v[2];

    c.move_rounds = 4;
    c.turn_rounds = 2;
    c.ability[S2W_HAMMER].rounds = 20;
    c.ability[S2W_HAMMER].percent = 200;     /* the victim's motions take 3 times as long */
    c.ability[S2W_HAMMER].self_percent = 25; /* the user's 1.25 times */
    c.ability[S2W_HAMMER].cooldown = 1;
    ability_world(&w, &c);
    put(&w, 0, 1, 0, S2W_EAST);
    put(&w, 1, 2, 0, S2W_EAST);

    /*
     * Round 1: the blow lands, but the move robot 1 starts in the same round
     * keeps its normal speed. Robot 0 cannot move while it swings.
     */
    play2(&w, S2W_BACKWARD, S2W_HAMMER, S2W_FORWARD, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    CHECK_EQ(v[0].action, S2W_RESULT_BUSY);
    CHECK_EQ(v[1].action, S2W_RESULT_OK);
    CHECK_EQ(1 + finish_motion(&w, 1), 4);
    CHECK_EQ(w.robot[0].pose.x, 1);
    CHECK_EQ(w.robot[1].slowed_until, 21);
    CHECK_EQ(w.robot[0].burdened_until, 21);
    CHECK_EQ(w.robot[0].landed[S2W_HAMMER], 1);

    /* From round 2: robot 1 moves 3 times slower, robot 0 turns a quarter slower (2.5 -> 3). */
    play2(&w, S2W_TURN_LEFT, S2W_ABILITY_NONE, S2W_FORWARD, S2W_ABILITY_NONE, v);
    CHECK_EQ(w.robot[0].rounds_left, 2);
    CHECK_EQ(w.robot[1].rounds_left, 11);
    CHECK_EQ(1 + finish_motion(&w, 1), 12);

    /* After round 21, both are back to normal. */
    idle(&w, 21 - (int)w.round);
    play2(&w, S2W_TURN_RIGHT, S2W_ABILITY_NONE, S2W_BACKWARD, S2W_ABILITY_NONE, v);
    CHECK_EQ(w.round, 22);
    CHECK_EQ(w.robot[0].rounds_left, 1);
    CHECK_EQ(w.robot[1].rounds_left, 3);
    finish_motion(&w, 1);

    /* Against a wall: missed, but paid for, and the user still carries the weight. */
    put(&w, 0, 0, 0, S2W_WEST);
    put(&w, 1, 1, 0, S2W_EAST);
    play2(&w, S2W_STOP, S2W_HAMMER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_MISSED);
    CHECK_EQ(w.robot[1].slowed_until, 0);
    CHECK_EQ(w.robot[0].burdened_until, w.round + 20);

    /* A robot two cells away is out of reach; one entering the cell in front is not. */
    put(&w, 1, 3, 0, S2W_WEST);
    put(&w, 0, 1, 0, S2W_EAST);
    play2(&w, S2W_STOP, S2W_HAMMER, S2W_FORWARD, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_MISSED);
    play2(&w, S2W_STOP, S2W_HAMMER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK); /* robot 1 is on its way into 2,0 */

    /* Robots in the station are docked, out of reach. */
    CHECK(s2w_maze_set_open(&w.maze, 3, 0, S2W_SOUTH, true));
    finish_motion(&w, 1);
    put(&w, 1, 3, 1, S2W_NORTH);
    put(&w, 0, 3, 0, S2W_SOUTH);
    play2(&w, S2W_STOP, S2W_HAMMER, S2W_STOP, S2W_ABILITY_NONE, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_MISSED);
}

TEST(the_hacker_locates_the_other_robot_relative_to_itself)
{
    /* For the hacker at 1,0 facing north, east, south and west: ahead, right, heading. */
    static const int expect[4][3] = {{-2, 3, 2}, {3, 2, 1}, {2, -3, 0}, {-3, -2, 3}};
    S2wWorldConfig c = quiet_config(2);
    S2wWorld w;
    S2wVerdict v[2];
    S2wObservation o;
    const S2wHackReport *h = &w.robot[0].hack;

    c.ability[S2W_HACKER].cooldown = 1;
    ability_world(&w, &c);
    for (int dir = 0; dir < 4; dir++) {
        put(&w, 0, 1, 0, dir);
        put(&w, 1, 4, 2, S2W_SOUTH); /* 3 cells east, 2 south */
        play2(&w, S2W_STOP, S2W_HACKER, S2W_STOP, S2W_ABILITY_NONE, v);
        CHECK_EQ(v[0].ability, S2W_RESULT_OK);
        CHECK_EQ(h->round, w.round);
        CHECK(h->found);
        CHECK_MSG(h->ahead == expect[dir][0] && h->right == expect[dir][1] &&
                      h->heading == expect[dir][2],
                  "facing %d: %d ahead, %d right, heading %d", dir, h->ahead, h->right,
                  h->heading);
    }
    s2w_world_observe(&w, 0, &o);
    CHECK(memcmp(&o.hack, h, sizeof *h) == 0);

    /* Its instructions come out of the next round only. */
    CHECK_EQ(w.robot[0].compute_due, c.ability[S2W_HACKER].compute);
    idle(&w, 1);
    CHECK_EQ(w.robot[0].compute_due, 0);
    CHECK_EQ(h->round, w.round - 1); /* the report stays until the next hack */

    /* Where the robots are at the end of the round: robot 1's move has ended. */
    put(&w, 0, 0, 0, S2W_EAST);
    put(&w, 1, 4, 0, S2W_WEST);
    play2(&w, S2W_STOP, S2W_HACKER, S2W_FORWARD, S2W_ABILITY_NONE, v);
    CHECK(h->found && h->ahead == 3 && h->right == 0 && h->heading == 2);

    /* A robot that has reached the station is no longer listed. */
    CHECK(s2w_maze_set_open(&w.maze, 3, 0, S2W_SOUTH, true));
    put(&w, 1, 3, 0, S2W_SOUTH);
    play2(&w, S2W_STOP, S2W_HACKER, S2W_FORWARD, S2W_ABILITY_NONE, v);
    CHECK(w.robot[1].finished_round > 0);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    CHECK(!h->found);
    CHECK_EQ(w.robot[0].landed[S2W_HACKER], 1);
}

TEST(the_hacker_reports_the_nearest_other_robot)
{
    S2wWorldConfig c = quiet_config(4);
    S2wCommand cmd[4];
    S2wVerdict v[4];
    S2wWorld w;
    const S2wHackReport *h = &w.robot[0].hack;

    c.ability[S2W_HACKER].cooldown = 1;
    blank_world(&w, &c, 7, 7);
    for (int i = 0; i < 4; i++) {
        cmd[i].action = S2W_STOP;
        cmd[i].ability = S2W_ABILITY_NONE;
    }
    cmd[0].ability = S2W_HACKER;

    /* The hacker at 0,0 facing south; the others 72, 16 and 9 squared cells away. */
    put(&w, 0, 0, 0, S2W_SOUTH);
    put(&w, 1, 6, 6, S2W_NORTH);
    put(&w, 2, 0, 4, S2W_EAST);
    put(&w, 3, 3, 0, S2W_WEST);
    s2w_world_play(&w, cmd, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    CHECK(h->found);
    CHECK_MSG(h->ahead == 0 && h->right == -3 && h->heading == 1,
              "%d ahead, %d right, heading %d", h->ahead, h->right, h->heading);

    /* As near as robot 2: the lower number is reported. */
    put(&w, 3, 4, 0, S2W_WEST);
    s2w_world_play(&w, cmd, v);
    CHECK_EQ(v[0].ability, S2W_RESULT_OK);
    CHECK_MSG(h->found && h->ahead == 4 && h->right == 0 && h->heading == 3,
              "%d ahead, %d right, heading %d", h->ahead, h->right, h->heading);
    CHECK_EQ(w.robot[0].landed[S2W_HACKER], 2);
}

/* Robot `i` of world a and robot `j` of world b came out of the same abilities the same. */
static void check_mirrored(const S2wWorld *a, int i, const S2wWorld *b, int j) {
    const S2wRobot *x = &a->robot[i];
    const S2wRobot *y = &b->robot[j];

    CHECK_EQ(x->disrupted_until, y->disrupted_until);
    CHECK_EQ(x->slowed_until, y->slowed_until);
    CHECK_EQ(x->burdened_until, y->burdened_until);
    CHECK_EQ(x->jam_until, y->jam_until);
    CHECK_EQ(x->energy.abilities, y->energy.abilities);
    for (int k = 0; k < S2W_ABILITY_COUNT; k++)
        CHECK_EQ(x->landed[k], y->landed[k]);
}

/*
 * Two robots face each other and use the same ability in the same round:
 * both work, on each other. Swapping the robots' numbers changes nothing.
 */
TEST(robots_can_sabotage_each_other_in_the_same_round)
{
    S2wWorldConfig c = quiet_config(2);
    S2wWorld w[2];
    S2wVerdict v[2];

    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++)
        c.ability[a].cooldown = 1;
    for (int k = 0; k < 2; k++) {
        ability_world(&w[k], &c);
        put(&w[k], k, 2, 0, S2W_EAST);
        put(&w[k], 1 - k, 3, 0, S2W_WEST);
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
            play2(&w[k], S2W_STOP, a, S2W_STOP, a, v);
            CHECK_MSG(v[0].ability == S2W_RESULT_OK && v[1].ability == S2W_RESULT_OK,
                      "%s: %d and %d", s2w_ability_name(a), v[0].ability, v[1].ability);
        }
    }
    for (int i = 0; i < 2; i++) {
        const S2wRobot *r = &w[0].robot[i];

        CHECK(r->disrupted_until > w[0].round && r->slowed_until > w[0].round &&
              r->burdened_until > w[0].round && r->jam_until > w[0].round);
        CHECK(r->hack.found && r->hack.ahead == 1 && r->hack.right == 0 && r->hack.heading == 2);
        check_mirrored(&w[0], i, &w[1], 1 - i);
    }
    /* Each one's radar hears the other's jammer: both read short. */
    CHECK(sense(&w[0], 0).radar_mm < 282);
    CHECK(sense(&w[0], 1).radar_mm < 200);
}

/* Every unit of an ability comes out of the battery, the last one too. */
TEST(abilities_are_paid_from_the_battery)
{
    S2wWorldConfig c = quiet_config(1);
    S2wWorld w;
    S2wVerdict v;
    S2wCommand hack = {S2W_STOP, S2W_HACKER};
    const S2wEnergy *e = &w.robot[0].energy;

    c.energy.battery = 1100500;
    c.energy.per_instruction = 2;
    c.ability[S2W_HACKER].energy = 1000000;
    c.ability[S2W_HACKER].compute = 50000;
    c.ability[S2W_HACKER].cooldown = 1;
    ability_world(&w, &c);
    put(&w, 0, 0, 0, S2W_EAST);

    s2w_world_play(&w, &hack, &v);
    CHECK_EQ(v.ability, S2W_RESULT_OK);
    CHECK_EQ(e->abilities, 1000000 + 50000 * 2);
    CHECK_EQ(e->battery, 500);
    check_books_balance(&w, 0);

    /* Accepted with power left; it costs more than is left, so it takes the rest. */
    s2w_world_play(&w, &hack, &v);
    CHECK_EQ(v.ability, S2W_RESULT_OK);
    CHECK_EQ(e->battery, 0);
    CHECK_EQ(e->empty_round, 2);
    check_books_balance(&w, 0);
    s2w_world_play(&w, &hack, &v);
    CHECK_EQ(v.ability, S2W_RESULT_NO_ENERGY);
}

/*
 * Two robots driving and using abilities at random for thousands of rounds:
 * no wall is crossed, no cell is shared, the books balance, every ability
 * gets used on the other robot, and a second run is identical.
 */
TEST(random_commands_keep_the_rules_and_repeat_exactly)
{
    uint64_t digest[2];
    uint32_t landed[S2W_ABILITY_COUNT] = {0};

    for (int run = 0; run < 2; run++) {
        S2wWorldConfig c;
        S2wWorld w;
        S2wRng pick;

        s2w_world_config_init(&c);
        c.maze = maze_config(6, 6, 11, 30);
        c.move_rounds = 2;
        c.turn_rounds = 1;
        c.energy.battery = 40000000;
        c.energy.per_move = 1000;
        c.energy.per_turn = 500;
        c.energy.per_reading = 100;
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
            c.ability[a].cooldown = 4;
            c.ability[a].energy = 3000;
        }
        make_world(&w, &c);
        s2w_rng_seed(&pick, 99, 1);
        while (w.round < 5000 && !s2w_world_over(&w)) {
            S2wCommand cmd[2];
            S2wPose before[2];

            for (int i = 0; i < 2; i++) {
                cmd[i].action = (S2wAction)s2w_rng_below(&pick, 6); /* 5: invalid */
                cmd[i].ability = (int)s2w_rng_below(&pick, 7) - 1; /* -1 and 5: invalid */
                before[i] = w.robot[i].pose;
                if (s2w_rng_below(&pick, 2))
                    sense(&w, i);
            }
            s2w_world_play(&w, cmd, NULL);
            for (int i = 0; i < 2; i++) {
                const S2wRobot *r = &w.robot[i];
                int dx = r->pose.x - before[i].x;
                int dy = r->pose.y - before[i].y;

                CHECK(s2w_maze_contains(&w.maze, r->pose.x, r->pose.y));
                CHECK(dx * dx + dy * dy <= 1);
                for (int d = 0; d < 4 && dx * dx + dy * dy == 1; d++)
                    if (s2w_dir_dx(d) == dx && s2w_dir_dy(d) == dy)
                        CHECK_MSG(s2w_maze_is_open(&w.maze, before[i].x, before[i].y, d),
                                  "round %" PRIu32 ": robot %d went through a wall", w.round, i);
                CHECK(r->energy.battery >= 0);
                check_books_balance(&w, i);
            }
            CHECK(!(w.robot[0].pose.x == w.robot[1].pose.x &&
                    w.robot[0].pose.y == w.robot[1].pose.y) ||
                  (w.robot[0].pose.x == w.maze.station.x && w.robot[0].pose.y == w.maze.station.y));
        }
        digest[run] = s2w_world_digest(&w);
        for (int a = 0; a < S2W_ABILITY_COUNT; a++)
            landed[a] += w.robot[0].landed[a] + w.robot[1].landed[a];
    }
    CHECK_EQ(digest[0], digest[1]);
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++)
        CHECK_MSG(landed[a] > 0, "the %s never had an effect", s2w_ability_name(a));
}

/* True if robot r is in cell x,y or moving into it. */
static bool holds(const S2wRobot *r, int x, int y) {
    return (r->pose.x == x && r->pose.y == y) ||
           (r->motion == S2W_MOVING && r->target.x == x && r->target.y == y);
}

TEST(eight_robots_keep_the_rules_and_repeat_exactly)
{
    uint64_t digest[2];

    for (int run = 0; run < 2; run++) {
        S2wWorldConfig c;
        S2wWorld w;
        S2wRng pick;
        uint32_t blocked = 0;

        s2w_world_config_init(&c);
        c.robot_count = S2W_MAX_ROBOTS;
        c.maze = maze_config(9, 9, 5, 30);
        c.move_rounds = 2;
        c.turn_rounds = 1;
        c.energy.battery = 0;
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++)
            c.ability[a].cooldown = 6;
        make_world(&w, &c);
        s2w_rng_seed(&pick, 7, 1);
        while (w.round < 3000 && !s2w_world_over(&w)) {
            S2wCommand cmd[S2W_MAX_ROBOTS];
            S2wVerdict v[S2W_MAX_ROBOTS];
            S2wPose before[S2W_MAX_ROBOTS];

            for (int i = 0; i < S2W_MAX_ROBOTS; i++) {
                cmd[i].action = (S2wAction)s2w_rng_below(&pick, 5);
                cmd[i].ability = (int)s2w_rng_below(&pick, 12) < 1 ? (int)s2w_rng_below(&pick, 5)
                                                                     : S2W_ABILITY_NONE;
                before[i] = w.robot[i].pose;
            }
            s2w_world_play(&w, cmd, v);
            for (int i = 0; i < S2W_MAX_ROBOTS; i++) {
                const S2wRobot *r = &w.robot[i];
                int dx = r->pose.x - before[i].x;
                int dy = r->pose.y - before[i].y;

                blocked += v[i].action == S2W_RESULT_BLOCKED;
                CHECK(dx * dx + dy * dy <= 1);
                for (int d = 0; d < 4 && dx * dx + dy * dy == 1; d++)
                    if (s2w_dir_dx(d) == dx && s2w_dir_dy(d) == dy)
                        CHECK_MSG(s2w_maze_is_open(&w.maze, before[i].x, before[i].y, d),
                                  "round %" PRIu32 ": robot %d went through a wall", w.round, i);
                /* No two robots are in, or entering, the same cell, but for the station. */
                for (int j = 0; j < i; j++)
                    for (int k = 0; k < 2; k++) {
                        S2wPose p = k == 0 ? r->pose : r->target;

                        if (k == 1 && r->motion != S2W_MOVING)
                            continue;
                        CHECK_MSG(!holds(&w.robot[j], p.x, p.y) ||
                                      (p.x == w.maze.station.x && p.y == w.maze.station.y),
                                  "round %" PRIu32 ": robots %d and %d meet", w.round, j, i);
                    }
            }
        }
        CHECK_MSG(blocked > 50, "only %" PRIu32 " moves were blocked", blocked);
        digest[run] = s2w_world_digest(&w);
    }
    CHECK_EQ(digest[0], digest[1]);
}

TEST(bad_world_settings_are_refused)
{
    char error[256];

    for (int i = 0; i < 14; i++) {
        S2wWorldConfig c;
        S2wWorld w;

        s2w_world_config_init(&c);
        switch (i) {
        case 0: c.robot_count = 0; break;
        case 1: c.robot_count = S2W_MAX_ROBOTS + 1; break;
        case 2: c.cell_mm = 5; break;
        case 3: c.move_rounds = 0; break;
        case 4: c.distance_noise_mm = -1; break;
        case 5: c.energy.battery = -1; break;
        case 6: c.energy.per_reading = -5; break;
        case 7: c.energy.per_move = (int64_t)INT32_MAX + 1; break;
        case 8: c.ability[S2W_HAMMER].cooldown = 0; break;
        case 9: c.ability[S2W_SPEAKER].range_mm = -1; break;
        case 10: c.ability[S2W_JAMMER].percent = 100001; break;
        case 11: c.ability[S2W_HACKER].compute = -1; break;
        case 12: c.ability[S2W_HAMMER].energy = (int64_t)INT32_MAX + 1; break;
        default: c.maze.width = 2; break;
        }
        error[0] = '\0';
        CHECK_MSG(s2w_world_init(&w, &c, error, sizeof error) != 0, "case %d accepted", i);
        CHECK(error[0] != '\0');
    }
}

TEST(render_draws_walls_station_and_robots)
{
    S2wWorldConfig c = quiet_config(1);
    std::vector<char> text;
    S2wWorld w;
    static const char expected[] =
        "+---+---+---+\n"
        "| >     |   |\n"
        "+---+---+---+\n"
        "|   | * |   |\n"
        "+---+---+---+\n"
        "|   |   |   |\n"
        "+---+---+---+\n";

    blank_world(&w, &c, 3, 3);
    open_row(&w, 0, 0, 1);
    put(&w, 0, 0, 0, S2W_EAST);
    s2w_world_render(&w, &text);
    text.push_back('\0');
    CHECK_MSG(strcmp(text.data(), expected) == 0, "got:\n%s", text.data());
}

static const TestCase tests[] = {
    TEST_ENTRY(rng_sequence_is_fixed_by_seed_and_stream),
    TEST_ENTRY(rng_below_is_in_range_and_unbiased),
    TEST_ENTRY(perfect_mazes_are_trees),
    TEST_ENTRY(loops_add_passages_and_keep_every_cell_reachable),
    TEST_ENTRY(mazes_and_stations_are_random),
    TEST_ENTRY(maze_generation_is_reproducible),
    TEST_ENTRY(starts_are_random_and_equally_far_from_the_station),
    TEST_ENTRY(more_starts_are_different_and_equally_far_from_the_station),
    TEST_ENTRY(every_robot_gets_a_start_and_two_robots_the_same_maze_as_ever),
    TEST_ENTRY(bad_maze_settings_are_refused),
    TEST_ENTRY(moves_and_turns_take_their_configured_rounds),
    TEST_ENTRY(walls_refuse_movement),
    TEST_ENTRY(a_busy_robot_ignores_new_actions),
    TEST_ENTRY(random_driving_never_crosses_a_wall),
    TEST_ENTRY(robots_never_share_or_swap_cells),
    TEST_ENTRY(contested_cells_alternate_between_robots),
    TEST_ENTRY(contested_cells_go_round_among_more_robots),
    TEST_ENTRY(collisions_do_not_depend_on_robot_order),
    TEST_ENTRY(the_station_admits_both_robots_for_a_tie),
    TEST_ENTRY(distance_sensors_read_to_the_nearest_wall),
    TEST_ENTRY(distance_sensors_see_the_other_robot_but_not_through_the_station),
    TEST_ENTRY(sensor_noise_is_bounded_and_reproducible),
    TEST_ENTRY(radar_measures_straight_line_distance),
    TEST_ENTRY(moves_turns_readings_and_instructions_are_charged),
    TEST_ENTRY(an_empty_battery_stops_the_robot_after_its_last_motion),
    TEST_ENTRY(a_robot_without_power_still_blocks_the_way),
    TEST_ENTRY(without_a_battery_use_is_counted_but_never_runs_out),
    TEST_ENTRY(a_robot_switched_off_finishes_its_motion_and_stands_still),
    TEST_ENTRY(a_run_ends_when_every_robot_is_out_of_energy),
    TEST_ENTRY(abilities_are_checked_before_they_are_used),
    TEST_ENTRY(the_speaker_scrambles_distance_readings_within_reach),
    TEST_ENTRY(the_jammer_pulls_other_robots_radar_toward_it),
    TEST_ENTRY(the_hammer_slows_its_victim_a_lot_and_its_user_a_little),
    TEST_ENTRY(the_hacker_locates_the_other_robot_relative_to_itself),
    TEST_ENTRY(the_hacker_reports_the_nearest_other_robot),
    TEST_ENTRY(robots_can_sabotage_each_other_in_the_same_round),
    TEST_ENTRY(abilities_are_paid_from_the_battery),
    TEST_ENTRY(random_commands_keep_the_rules_and_repeat_exactly),
    TEST_ENTRY(eight_robots_keep_the_rules_and_repeat_exactly),
    TEST_ENTRY(wall_follower_solves_perfect_mazes),
    TEST_ENTRY(explorer_solves_mazes_with_and_without_loops),
    TEST_ENTRY(two_explorers_can_race_to_the_station),
    TEST_ENTRY(eight_explorers_can_race_to_the_station),
    TEST_ENTRY(a_whole_run_is_reproducible),
    TEST_ENTRY(bad_world_settings_are_refused),
    TEST_ENTRY(render_draws_walls_station_and_robots),
};

int main(int argc, char **argv) {
    return test_main(argc, argv, tests, (int)(sizeof tests / sizeof tests[0]));
}
