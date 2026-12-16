/*
 * spike_director: the supervisor of the phase 0 Webots spike. It drives ROBOT0
 * through the 3x3 maze of worlds/spike.wbt along hand-made keys, one per move
 * or turn, gliding between them the way the viewer does. C++11 without
 * exceptions or RTTI, on Webots' C API only.
 *
 * Environment, all optional (spike.sh sets them):
 *   S2W_SPIKE_QUIT=1            play the path once, check the final pose, quit
 *   S2W_SPIKE_MOVIE=a.mp4       record a movie of the run (needs rendering)
 *   S2W_SPIKE_ANIMATION=a.html  record an HTML5 animation of the run
 *   S2W_SPIKE_SHOT=a.png        save a picture of the 3D view at the end
 * Without S2W_SPIKE_QUIT the path loops until Webots is closed.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <webots/robot.h>
#include <webots/supervisor.h>

/* Maze geometry, as in worlds/spike.wbt. */
static const int MAZE_WIDTH = 3;
static const int MAZE_HEIGHT = 3;
static const double CELL_M = 0.2;
static const double QUARTER_TURN = 1.57079632679489661923;

/* Playback: simulated milliseconds per round, and rounds held still at each end. */
static const double ROUND_MS = 160.0;
static const double HOLD_ROUNDS = 3.0;

/*
 * The robot at the start of a round: its cell, and its heading 0 north, 1 east,
 * 2 south, 3 west, as in a replay. Between two keys it moves or turns evenly.
 */
struct SpikeKey {
    int round;
    int x;
    int y;
    int dir;
};

/* A pose in the world: metres, and the heading as an angle about Z. */
struct SpikePose {
    double x;
    double y;
    double angle;
};

/* From (2,0) facing west to the station at (2,1): 7 moves of 4 rounds, 3 left turns of 2. */
static const SpikeKey KEYS[] = {
    {0, 2, 0, 3},  {4, 1, 0, 3},  {8, 0, 0, 3},  {10, 0, 0, 2}, {14, 0, 1, 2}, {18, 0, 2, 2},
    {20, 0, 2, 1}, {24, 1, 2, 1}, {28, 2, 2, 1}, {30, 2, 2, 0}, {34, 2, 1, 0},
};
static const int KEY_COUNT = (int)(sizeof KEYS / sizeof KEYS[0]);

/* Returns the milliseconds of a monotonic clock, to time the run. */
static double wall_ms(void) {
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000.0 + now.tv_nsec / 1e6;
}

/*
 * Returns the pose t rounds into the path: the cell and heading interpolated
 * between the keys around t, the heading the shorter way round, mapped into the
 * world (x east, y north, the maze centred on the origin).
 */
static SpikePose pose_at(double t) {
    const SpikeKey *a, *b;
    double f = 0.0, x, y, dir;
    int k, turn;
    SpikePose pose;

    for (k = 0; k + 1 < KEY_COUNT && KEYS[k + 1].round <= t; k++)
        ;
    a = &KEYS[k];
    b = k + 1 < KEY_COUNT ? &KEYS[k + 1] : a;
    if (b != a)
        f = (t - a->round) / (b->round - a->round);
    f = f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f;
    turn = ((b->dir - a->dir + 2) % 4 + 4) % 4 - 2;
    x = a->x + (b->x - a->x) * f;
    y = a->y + (b->y - a->y) * f;
    dir = a->dir + turn * f;
    pose.x = (x + 0.5) * CELL_M - MAZE_WIDTH * CELL_M / 2.0;
    pose.y = MAZE_HEIGHT * CELL_M / 2.0 - (y + 0.5) * CELL_M;
    pose.angle = (1.0 - dir) * QUARTER_TURN;
    return pose;
}

/* Moves the robot to a pose; Webots applies it at the start of the next step. */
static void place(WbFieldRef translation, WbFieldRef rotation, SpikePose pose) {
    const double where[3] = {pose.x, pose.y, 0.0};
    const double turn[4] = {0.0, 0.0, 1.0, pose.angle};

    wb_supervisor_field_set_sf_vec3f(translation, where);
    wb_supervisor_field_set_sf_rotation(rotation, turn);
}

/* Shows the round being played in the top left corner of the 3D view. */
static void show_round(double t) {
    char text[64];

    snprintf(text, sizeof text, "s2w spike   round %d / %d", (int)t, KEYS[KEY_COUNT - 1].round);
    wb_supervisor_set_label(0, text, 0.01, 0.01, 0.07, 0x203040, 0.0, "Arial");
}

/* Compares the pose Webots reports with the last key; returns true if they match. */
static bool check_final(WbFieldRef translation, WbFieldRef rotation) {
    SpikePose want = pose_at(KEYS[KEY_COUNT - 1].round);
    const double *where = wb_supervisor_field_get_sf_vec3f(translation);
    const double *turn = wb_supervisor_field_get_sf_rotation(rotation);
    double heading = turn[2] * turn[3]; /* the axis is +Z or -Z */
    double off = remainder(heading - want.angle, 4.0 * QUARTER_TURN);
    bool ok = fabs(where[0] - want.x) < 1e-9 && fabs(where[1] - want.y) < 1e-9 &&
              fabs(fabs(turn[2]) - 1.0) < 1e-9 && fabs(off) < 1e-9;

    printf("spike: final pose x %.6f y %.6f heading %.6f, expected x %.6f y %.6f heading %.6f: "
           "%s\n",
           where[0], where[1], heading, want.x, want.y, want.angle, ok ? "same" : "DIFFERENT");
    return ok;
}

/* Plays the path, looping, or once with the recordings and checks asked for. */
int main(void) {
    const char *movie = getenv("S2W_SPIKE_MOVIE");
    const char *animation = getenv("S2W_SPIKE_ANIMATION");
    const char *shot = getenv("S2W_SPIKE_SHOT");
    bool quit = getenv("S2W_SPIKE_QUIT") != NULL;
    double last = KEYS[KEY_COUNT - 1].round, cycle = last + 2.0 * HOLD_ROUNDS;
    double ms = 0.0, started, t;
    WbFieldRef translation, rotation;
    WbNodeRef robot;
    int step, steps = 0, status = 0;

    wb_robot_init();
    step = (int)wb_robot_get_basic_time_step();
    robot = wb_supervisor_node_get_from_def("ROBOT0");
    if (robot == NULL) {
        fprintf(stderr, "spike: the world has no ROBOT0\n");
        wb_robot_cleanup();
        return 1;
    }
    translation = wb_supervisor_node_get_field(robot, "translation");
    rotation = wb_supervisor_node_get_field(robot, "rotation");
    if (movie != NULL)
        wb_supervisor_movie_start_recording(movie, 1280, 720, 0, 90, 1, false);
    if (animation != NULL && !wb_supervisor_animation_start_recording(animation)) {
        fprintf(stderr, "spike: cannot record the animation %s\n", animation);
        status = 1;
    }
    started = wall_ms();
    for (;;) {
        t = ms / ROUND_MS;
        if (quit && t > cycle)
            break;
        if (!quit)
            t = fmod(t, cycle);
        t -= HOLD_ROUNDS;
        t = t < 0.0 ? 0.0 : t > last ? last : t;
        place(translation, rotation, pose_at(t));
        show_round(t);
        if (wb_robot_step(step) == -1) {
            wb_robot_cleanup();
            return 0;
        }
        ms += step;
        steps++;
    }
    printf("spike: %d steps, %.0f ms simulated in %.0f ms\n", steps, ms, wall_ms() - started);

    if (shot != NULL)
        wb_supervisor_export_image(shot, 100);
    if (animation != NULL && status == 0 && !wb_supervisor_animation_stop_recording()) {
        fprintf(stderr, "spike: cannot finish the animation %s\n", animation);
        status = 1;
    }
    if (movie != NULL) {
        wb_supervisor_movie_stop_recording();
        while (!wb_supervisor_movie_is_ready() && wb_robot_step(step) != -1)
            ;
        if (wb_supervisor_movie_failed()) {
            fprintf(stderr, "spike: the movie %s failed\n", movie);
            status = 1;
        }
    }
    wb_robot_step(step);
    if (!check_final(translation, rotation))
        status = 1;
    wb_supervisor_simulation_quit(status);
    while (wb_robot_step(step) != -1)
        ;
    wb_robot_cleanup();
    return status;
}
