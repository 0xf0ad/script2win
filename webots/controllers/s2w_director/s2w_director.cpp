/*
 * s2w_director: the supervisor of the worlds s2w-webots writes. It reads the
 * replay named in its controller arguments and moves each robot where the
 * viewer draws it, round by round, gliding between the ends of rounds. It
 * decides nothing about the match: all it shows comes from the replay.
 *
 * It draws what the robots do as the viewer does, with markers the world
 * holds hidden: a speaker's reach, a jammer's rings, scrambled sensors, a
 * hammer's strike and its victim, the robot a hacker located, and, if asked
 * for, the sensors' rays and the radar's ring.
 *
 * Keys, with the 3D view focused: space pauses or plays (from the start again
 * once it has ended); the left and right arrows step one round, ten with
 * shift; Home and End jump to the start and the end; + and - change the
 * speed: 2 to 100 rounds a second of simulated time, 10 to begin with, as in
 * the viewer; R shows or hides the sensor readings.
 *
 * Its controller arguments are [--follow] [--speed N] [--readings]
 * [--movie FILE | --animation FILE] [--header HASH] REPLAY: --speed starts
 * at N rounds a second rather than 10, --readings with the readings shown.
 * HASH is
 * the hash of the header line of the replay the world was made from; it
 * refuses a replay whose header differs, as one of another match recorded
 * over it since would.
 *
 * Given --follow (s2w-webots --follow), it follows
 * the replay while s2w --match is still writing it: it reads the file again at
 * each step, takes only whole lines, and when it reaches the newest round
 * waits there for the next; End jumps to the newest and goes on following.
 * It only reads the file, so it can fall behind the match but never slow it.
 *
 * Given --movie FILE.mp4 or --animation FILE.html (s2w-webots --movie or
 * --animation), it plays the match once from the start, without keys,
 * records it, and quits Webots once the file is written. An animation gets
 * no labels: Webots would store the full path of their font in it.
 *
 * With S2W_DIRECTOR_CHECK=1 in its environment it plays every round once, one
 * round per step, with the readings shown, reads each robot's pose and each
 * marker back from Webots after each, and compares them with the replay;
 * following, it checks each round once its line is written, until the
 * replay ends. It then quits Webots, with status 0 if all matched, 1 if not
 * and 2 if it could not play the replay.
 *
 * C-style C++ on Webots' C API, without exceptions or RTTI.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <webots/keyboard.h>
#include <webots/robot.h>
#include <webots/supervisor.h>

#include "s2w/match/webots.h"

/* A recorded movie's size and quality (0 to 100). */
static const int MOVIE_WIDTH = 1280;
static const int MOVIE_HEIGHT = 720;
static const int MOVIE_QUALITY = 90;

/* How long the first round is shown before the match starts to play. */
static const int HOLD_MS = 1000;

static const double FULL_TURN = 6.28318530717958647692;

/* The smallest size a marker is given, in cells: Webots refuses 0. */
static const double MIN_SIZE = 0.001;

/* How long a jammer's rings take to spread, in seconds of simulated time. */
static const double PULSE_SECONDS = 0.9;

/* Checking a followed replay fails if it gets no new line for this long. */
static const int QUIET_SECONDS = 60;

/* How long to wait between reads of a followed replay that has nothing new. */
static const struct timespec NAP = {0, 10000000};

/* Labels: the top line, one per robot below it, then the outcome. */
static const double LABEL_SIZE = 0.05;
static const double LABEL_LINE = 0.034;
static const int INK = 0x233a4f; /* the viewer's text */

/* A marker in the world, and what was last written to it (NAN: nothing yet). */
typedef struct Marker {
    S2wWebotsMarkerShape shape;
    double height;            /* above the floor, in metres */
    WbFieldRef translation;
    WbFieldRef rotation;
    WbFieldRef transparency;
    WbFieldRef size;          /* a disc's or ring's radius, a bar's size */
    double bar[2];            /* a bar's width and height, in metres */
    double at[2];             /* last written: where, */
    double angle;             /* which way, */
    double extent;            /* how big, in cells, */
    double clear;             /* and how transparent */
} Marker;

typedef struct Director {
    S2wWebotsReplay replay;
    bool follow;              /* the replay is followed while s2w --match writes it */
    S2wWebotsTail tail;       /* ... from here */
    char trouble[300];        /* why it stopped following early; "" if it has not */
    double cell;              /* a cell's side, in metres */
    WbFieldRef translation[S2W_MAX_ROBOTS];
    WbFieldRef rotation[S2W_MAX_ROBOTS];
    Marker marker[S2W_MAX_ROBOTS][S2W_MARKERS];
    S2wWebotsMarker now[S2W_MAX_ROBOTS][S2W_MARKERS]; /* the markers at time t */
    int step;        /* basicTimeStep, in milliseconds */
    double t;        /* where playing has got to, in rounds: round r ends at t = r */
    int speed;       /* an index into s2w_webots_speeds */
    bool playing;
    bool readings;   /* the sensors' rays and the radar's rings are shown */
    int hold_ms;     /* left of the first round's hold */
    char label[S2W_MAX_ROBOTS + 2][320]; /* what each label shows */
} Director;

/* What check() and check_following() count. */
typedef struct Tally {
    int wrong;         /* poses that differ from the replay */
    int wrong_markers; /* markers that do */
    int effects;       /* ability markers shown and checked */
    int sensed;        /* reading markers shown and checked */
} Tally;

/* Shows `text` as the director's only label: what went wrong, for the GUI. */
static void show_problem(const char *text) {
    wb_supervisor_set_label(0, text, 0.01, 0.01, LABEL_SIZE, 0xb52f4e, 0.0, "Arial");
}

/* The last round, as an index. */
static int last_round(const Director *d) {
    return d->replay.rounds - 1;
}

/* Whether more rounds may come: the replay is followed and has not ended. */
static bool live(const Director *d) {
    return d->follow && !d->replay.closed && d->trouble[0] == '\0';
}

/* Reads the lines s2w --match has written since the last step, when following. */
static void read_more(Director *d) {
    char error[256];

    if (live(d) && s2w_webots_tail(&d->tail, &d->replay, error, sizeof error) < 0) {
        fprintf(stderr, "s2w_director: %s\n", error);
        snprintf(d->trouble, sizeof d->trouble, "Stopped following the replay: %s.", error);
    }
}

/* The round being shown: the one that ends at t, or the next after it (as the viewer). */
static int current_round(const Director *d) {
    int r = (int)ceil(d->t - 1e-9);

    return r < 0 ? 0 : r > last_round(d) ? last_round(d) : r;
}

/* Sets a marker's size: `size` cells. */
static void write_size(const Director *d, const Marker *k, double size) {
    double box[3];

    if (k->shape != S2W_MARKER_BAR) {
        wb_supervisor_field_set_sf_float(k->size, size * d->cell);
        return;
    }
    box[0] = size * d->cell;
    box[1] = k->bar[0];
    box[2] = k->bar[1];
    wb_supervisor_field_set_sf_vec3f(k->size, box);
}

/*
 * Shows, moves or hides one marker. Only fields that change are written,
 * which keeps the work per step, and recorded animations, small.
 */
static void write_marker(const Director *d, Marker *k, const S2wWebotsMarker *m) {
    double cells[3] = {m->x, m->y, m->angle}, world[3], clear = m->shown ? 1 - m->opacity : 1;
    double size = m->size > MIN_SIZE ? m->size : MIN_SIZE;

    if (m->shown) {
        s2w_webots_world_pose(&d->replay.scene, cells, world);
        if (world[0] != k->at[0] || world[1] != k->at[1]) {
            double translation[3] = {world[0], world[1], k->height};

            wb_supervisor_field_set_sf_vec3f(k->translation, translation);
            k->at[0] = world[0];
            k->at[1] = world[1];
        }
        if (k->shape == S2W_MARKER_BAR && world[2] != k->angle) {
            double rotation[4] = {0, 0, 1, world[2]};

            wb_supervisor_field_set_sf_rotation(k->rotation, rotation);
            k->angle = world[2];
        }
        if (size != k->extent) {
            write_size(d, k, size);
            k->extent = size;
        }
    }
    if (clear != k->clear) {
        wb_supervisor_field_set_sf_float(k->transparency, clear);
        k->clear = clear;
    }
}

/*
 * Moves every robot and marker to where they are at time t, with the
 * jammers' rings `pulse` of the way out; Webots applies it at the next step.
 */
static void place(Director *d, double t, double pulse) {
    double poses[S2W_MAX_ROBOTS][3];
    int n = d->replay.scene.robot_count;

    s2w_webots_poses_at(&d->replay, t, poses);
    for (int i = 0; i < n; i++) {
        double world[3], translation[3], rotation[4] = {0, 0, 1, 0};

        s2w_webots_world_pose(&d->replay.scene, poses[i], world);
        translation[0] = world[0];
        translation[1] = world[1];
        translation[2] = 0;
        rotation[3] = world[2];
        wb_supervisor_field_set_sf_vec3f(d->translation[i], translation);
        wb_supervisor_field_set_sf_rotation(d->rotation[i], rotation);
    }
    s2w_webots_markers(&d->replay, t, pulse, d->readings, d->now);
    for (int i = 0; i < n; i++)
        for (int m = 0; m < S2W_MARKERS; m++)
            write_marker(d, &d->marker[i][m], &d->now[i][m]);
}

/*
 * One robot's line: its slot and name, its battery, whether it has arrived,
 * and at the end of the match, how far from the station it stopped if it did
 * not arrive.
 */
static void robot_line(const Director *d, int i, int round, char *out, size_t size) {
    const S2wWebotsRow *row = s2w_webots_row(&d->replay, round, i);
    int64_t full = d->replay.full_battery;
    int left = d->replay.path_left[i];
    char battery[48] = "", state[64] = "";

    if (full > 0)
        snprintf(battery, sizeof battery, "  battery %d%%",
                 (int)(row->battery < 0 ? 0 : row->battery * 100 / full));
    if (row->finished >= 0 && row->finished <= round)
        snprintf(state, sizeof state, "  arrived, round %lld", (long long)row->finished);
    else if (round == last_round(d) && d->replay.ended && left > 0)
        snprintf(state, sizeof state, "  %d %s away", left, left == 1 ? "cell" : "cells");
    else if (full > 0 && row->battery <= 0)
        snprintf(state, sizeof state, "  out of energy");
    snprintf(out, size, "%d %s%s%s", i, d->replay.scene.name[i], battery, state);
}

/* The outcome, in the viewer's words when it has no fuller sentence for it. */
static void outcome_line(const Director *d, char *out, size_t size) {
    const S2wWebotsReplay *r = &d->replay;

    if (live(d))
        snprintf(out, size, "The match is still being played.");
    else if (!r->ended)
        snprintf(out, size, "The recording stops in round %d, with no result.", last_round(d));
    else if (r->winner >= 0)
        snprintf(out, size, "%d %s wins: %s.", r->winner, r->scene.name[r->winner], r->reason);
    else
        snprintf(out, size, "A draw: %s.", r->reason);
}

/* Sets label `id`, on line `line` from the top, to `text`, unless it shows that already. */
static void set_label(Director *d, int id, double line, int colour, const char *text) {
    if (strcmp(d->label[id], text) == 0)
        return;
    snprintf(d->label[id], sizeof d->label[id], "%s", text);
    wb_supervisor_set_label(id, text, 0.01, 0.01 + LABEL_LINE * line, LABEL_SIZE, colour, 0.0,
                            "Arial");
}

/* Shows the round, the speed and the robots, and at the end the outcome. */
static void show_labels(Director *d) {
    int n = d->replay.scene.robot_count, round;
    char text[320];

    if (d->replay.rounds == 0) {
        set_label(d, 0, 0, INK, "Waiting for the match's first round");
        return;
    }
    round = current_round(d);
    snprintf(text, sizeof text, "Round %d of %d%s  %d rounds/s%s%s%s", round, last_round(d),
             live(d) ? " so far" : "", s2w_webots_speeds[d->speed], d->playing ? "" : "  paused",
             live(d) && d->playing && d->t >= last_round(d) ? "  waiting for the next" : "",
             d->readings ? "  readings" : "");
    set_label(d, 0, 0, INK, text);
    for (int i = 0; i < n; i++) {
        robot_line(d, i, round, text, sizeof text);
        set_label(d, 1 + i, 1 + i, (int)s2w_webots_robot_colour(i), text);
    }
    text[0] = '\0';
    if (d->trouble[0] != '\0')
        snprintf(text, sizeof text, "%s", d->trouble);
    else if (round == last_round(d))
        outcome_line(d, text, sizeof text);
    set_label(d, 1 + n, 1.5 + n, INK, text);
}

/* Jumps to the end of round r and pauses there. */
static void seek(Director *d, int r) {
    d->t = r < 0 ? 0 : r > last_round(d) ? last_round(d) : r;
    d->playing = false;
    d->hold_ms = 0;
}

/* Acts on the keys pressed since the last step. */
static void read_keys(Director *d) {
    for (int key = wb_keyboard_get_key(); key != -1; key = wb_keyboard_get_key()) {
        int jump = key & WB_KEYBOARD_SHIFT ? 10 : 1;

        switch (key & WB_KEYBOARD_KEY) {
        case ' ':
            if (!d->playing && d->t >= last_round(d) && !live(d))
                d->t = 0;
            d->playing = !d->playing;
            d->hold_ms = 0;
            break;
        case WB_KEYBOARD_RIGHT:
            seek(d, current_round(d) + jump);
            break;
        case WB_KEYBOARD_LEFT:
            seek(d, current_round(d) - jump);
            break;
        case WB_KEYBOARD_HOME:
            seek(d, 0);
            break;
        case WB_KEYBOARD_END:
            seek(d, last_round(d));
            d->playing = live(d); /* following: on from the newest round */
            break;
        case '+':
        case '=':
            d->speed += d->speed + 1 < S2W_WEBOTS_SPEEDS;
            break;
        case '-':
            d->speed -= d->speed > 0;
            break;
        case 'R':
        case 'r':
            d->readings = !d->readings;
            break;
        default:
            break;
        }
    }
}

/* Moves playing on by one step of simulated time. */
static void advance(Director *d) {
    if (!d->playing)
        return;
    if (d->hold_ms > 0) {
        d->hold_ms -= d->step;
        return;
    }
    d->t += d->step / 1000.0 * s2w_webots_speeds[d->speed];
    if (d->t >= last_round(d)) {
        d->t = last_round(d);
        d->playing = live(d); /* following: wait there for the next round */
    }
}

/* The heading a rotation read back from Webots stands for, about +Z. */
static double heading_of(const double *rotation) {
    return fabs(rotation[3]) < 1e-12 ? 0 : rotation[2] * rotation[3];
}

/*
 * Compares where Webots has robot i with where the director placed it at the
 * end of round r, `want` in cells, and, for a robot at rest, that cell and
 * heading with its row in the replay. Returns true if both match.
 */
static bool pose_matches(const Director *d, int i, int r, const double want_cells[3]) {
    const S2wWebotsRow *row = s2w_webots_row(&d->replay, r, i);
    const double *at = wb_supervisor_field_get_sf_vec3f(d->translation[i]);
    const double *turn = wb_supervisor_field_get_sf_rotation(d->rotation[i]);
    double cells[3], want[3], heading = heading_of(turn);
    bool ok;

    s2w_webots_pose_at(&d->replay, i, r, cells);
    if (row->motion == S2W_IDLE) {
        ok = cells[0] == row->x && cells[1] == row->y && cells[2] == row->dir;
        if (!ok)
            return false;
    }
    s2w_webots_world_pose(&d->replay.scene, want_cells, want);
    ok = fabs(at[0] - want[0]) < 1e-9 && fabs(at[1] - want[1]) < 1e-9 && fabs(at[2]) < 1e-9 &&
         (fabs(turn[3]) < 1e-12 || fabs(fabs(turn[2]) - 1) < 1e-9) &&
         fabs(remainder(heading - want[2], FULL_TURN)) < 1e-9;
    if (!ok)
        printf("s2w_director: round %d robot %d is at %.9g %.9g heading %.9g; the replay "
               "says %.9g %.9g heading %.9g\n",
               r, i, at[0], at[1], heading, want[0], want[1], want[2]);
    return ok;
}

/* Compares a marker in Webots with the replay: hidden, or shown where and as it says. */
static bool marker_matches(const Director *d, const Marker *k, const S2wWebotsMarker *m) {
    double clear = wb_supervisor_field_get_sf_float(k->transparency);
    double cells[3] = {m->x, m->y, m->angle}, want[3];
    double size = m->size > MIN_SIZE ? m->size : MIN_SIZE;
    const double *at, *v;

    if (!m->shown)
        return clear == 1;
    s2w_webots_world_pose(&d->replay.scene, cells, want);
    at = wb_supervisor_field_get_sf_vec3f(k->translation);
    if (fabs(clear - (1 - m->opacity)) > 1e-9 || fabs(at[0] - want[0]) > 1e-9 ||
        fabs(at[1] - want[1]) > 1e-9 || fabs(at[2] - k->height) > 1e-9)
        return false;
    if (k->shape != S2W_MARKER_BAR)
        return fabs(wb_supervisor_field_get_sf_float(k->size) - size * d->cell) < 1e-9;
    v = wb_supervisor_field_get_sf_vec3f(k->size);
    if (fabs(v[0] - size * d->cell) > 1e-9 || v[1] != k->bar[0] || v[2] != k->bar[1])
        return false;
    v = wb_supervisor_field_get_sf_rotation(k->rotation);
    return (fabs(v[3]) < 1e-12 || fabs(fabs(v[2]) - 1) < 1e-9) &&
           fabs(remainder(heading_of(v) - want[2], FULL_TURN)) < 1e-9;
}

/*
 * Shows round r, with the readings, and checks every pose and marker. Each
 * read back waits for Webots, so a marker is read only when it is shown or
 * has just been hidden: one that stays hidden is not written to, so cannot
 * change. Returns false if Webots stopped.
 */
static bool check_round(Director *d, int r, Tally *tally) {
    static bool was_shown[S2W_MAX_ROBOTS][S2W_MARKERS];
    double poses[S2W_MAX_ROBOTS][3];
    int n = d->replay.scene.robot_count;

    d->readings = true;
    place(d, r, 0.5);
    if (wb_robot_step(d->step) == -1)
        return false;
    s2w_webots_poses_at(&d->replay, r, poses);
    for (int i = 0; i < n; i++) {
        tally->wrong += !pose_matches(d, i, r, poses[i]);
        for (int m = 0; m < S2W_MARKERS; m++) {
            const S2wWebotsMarker *want = &d->now[i][m];
            bool read = want->shown || was_shown[i][m] || r == 0;

            was_shown[i][m] = want->shown;
            if (read && !marker_matches(d, &d->marker[i][m], want)) {
                if (tally->wrong_markers++ < 20)
                    printf("s2w_director: round %d robot %d: marker %d is not as the replay "
                           "draws it\n", r, i, m);
            } else if (read && want->shown) {
                tally->effects += m < S2W_MARKER_RAY;
                tally->sensed += m >= S2W_MARKER_RAY;
            }
        }
    }
    return true;
}

/* Says what the check found; returns the exit status. */
static int report(const Director *d, const Tally *tally) {
    int n = d->replay.scene.robot_count;

    if (tally->wrong == 0 && tally->wrong_markers == 0)
        printf("s2w_director: all %d robots were where the replay says, in all %d rounds, and "
               "so were their markers: %d for abilities, %d for readings\n", n, d->replay.rounds,
               tally->effects, tally->sensed);
    else
        printf("s2w_director: %d poses and %d markers differ from the replay\n", tally->wrong,
               tally->wrong_markers);
    fflush(stdout);
    return tally->wrong == 0 && tally->wrong_markers == 0 ? 0 : 1;
}

/* Plays every round once, one per step, and checks each. Returns the exit status. */
static int check(Director *d) {
    Tally tally = {0, 0, 0, 0};

    for (int r = 0; r <= last_round(d); r++)
        if (!check_round(d, r, &tally))
            return 2;
    return report(d, &tally);
}

/*
 * Checks each round of a followed replay once its line is written, until the
 * replay ends. Returns the exit status: 2 also if no line comes for
 * QUIET_SECONDS.
 */
static int check_following(Director *d) {
    Tally tally = {0, 0, 0, 0};
    int r = 0, reads = d->replay.rounds > 0, naps = 0, before, got; /* counting the first */
    char error[256];

    for (;;) {
        before = d->replay.rounds;
        got = s2w_webots_tail(&d->tail, &d->replay, error, sizeof error);
        if (got < 0) {
            printf("s2w_director: %s\n", error);
            return 2;
        }
        reads += d->replay.rounds > before;
        for (; r < d->replay.rounds; r++)
            if (!check_round(d, r, &tally))
                return 2;
        if (d->replay.closed)
            break;
        naps = got > 0 ? 0 : naps + 1;
        if (naps > QUIET_SECONDS * 100) {
            printf("s2w_director: no new line in the replay for %d seconds\n", QUIET_SECONDS);
            return 2;
        }
        nanosleep(&NAP, NULL);
        if (wb_robot_step(d->step) == -1)
            return 2;
    }
    if (d->replay.rounds == 0) {
        printf("s2w_director: the replay has no rounds\n");
        return 2;
    }
    printf("s2w_director: followed the replay as it was written: its rounds came in %d read%s\n",
           reads, reads == 1 ? "" : "s");
    return report(d, &tally);
}

/* Finds ROBOT0, ROBOT1, ... in the world, one per robot in the replay. */
static bool find_robots(Director *d, char *error, size_t error_size) {
    for (int i = 0; i < d->replay.scene.robot_count; i++) {
        char def[32];
        WbNodeRef node;

        snprintf(def, sizeof def, "ROBOT%d", i);
        node = wb_supervisor_node_get_from_def(def);
        if (node == NULL) {
            snprintf(error, error_size, "the world has no %s for robot %d of the replay; "
                     "run s2w-webots again", def, i);
            return false;
        }
        d->translation[i] = wb_supervisor_node_get_field(node, "translation");
        d->rotation[i] = wb_supervisor_node_get_field(node, "rotation");
    }
    return true;
}

/* The node in field `name` of `node`, or NULL. */
static WbNodeRef child(WbNodeRef node, const char *name) {
    WbFieldRef field = node == NULL ? NULL : wb_supervisor_node_get_field(node, name);

    if (field == NULL)
        return NULL;
    if (wb_supervisor_field_get_type(field) == WB_MF_NODE)
        return wb_supervisor_field_get_count(field) > 0 ? wb_supervisor_field_get_mf_node(field, 0)
                                                        : NULL;
    return wb_supervisor_field_get_sf_node(field);
}

/* Finds each robot's markers in the world's MARKERS group, in their order. */
static bool find_markers(Director *d, char *error, size_t error_size) {
    WbNodeRef group = wb_supervisor_node_get_from_def("MARKERS");
    WbFieldRef children = group == NULL ? NULL : wb_supervisor_node_get_field(group, "children");
    int n = d->replay.scene.robot_count;

    if (children == NULL || wb_supervisor_field_get_count(children) != n * S2W_MARKERS) {
        snprintf(error, error_size, "the world's markers do not fit the replay; run s2w-webots "
                 "again");
        return false;
    }
    for (int i = 0; i < n; i++)
        for (int m = 0; m < S2W_MARKERS; m++) {
            Marker *k = &d->marker[i][m];
            WbNodeRef pose = wb_supervisor_field_get_mf_node(children, i * S2W_MARKERS + m);
            WbNodeRef shape = child(pose, "children");
            WbNodeRef look = child(shape, "appearance"), geometry = child(shape, "geometry");

            k->shape = s2w_webots_marker_shape(m);
            k->height = s2w_webots_marker_height(m) * d->cell;
            k->translation = NULL;
            k->rotation = NULL;
            k->transparency = NULL;
            if (pose != NULL) {
                k->translation = wb_supervisor_node_get_field(pose, "translation");
                k->rotation = wb_supervisor_node_get_field(pose, "rotation");
            }
            if (look != NULL)
                k->transparency = wb_supervisor_node_get_field(look, "transparency");
            k->size = NULL;
            if (geometry != NULL)
                k->size = wb_supervisor_node_get_field(geometry, k->shape == S2W_MARKER_BAR ?
                                                       "size" : "radius");
            if (k->translation == NULL || k->rotation == NULL || k->transparency == NULL ||
                k->size == NULL) {
                snprintf(error, error_size, "robot %d's marker %d is not one s2w-webots writes; "
                         "run s2w-webots again", i, m);
                return false;
            }
            if (k->shape == S2W_MARKER_BAR) {
                const double *box = wb_supervisor_field_get_sf_vec3f(k->size);

                k->bar[0] = box[1];
                k->bar[1] = box[2];
            }
            k->at[0] = k->at[1] = k->angle = k->extent = NAN;
            k->clear = wb_supervisor_field_get_sf_float(k->transparency);
        }
    return true;
}

/*
 * Plays the whole match once, from the start, holding its first and last
 * rounds for HOLD_MS, and records it as `movie` or `animation`. Returns the
 * exit status: 1 if the recording failed, 2 if Webots stopped.
 */
static int record(Director *d, const char *movie, const char *animation) {
    int hold = HOLD_MS, status = 0;

    d->t = 0;
    d->playing = true;
    d->hold_ms = HOLD_MS;
    place(d, 0, 0.5);
    if (animation == NULL)
        show_labels(d);
    if (wb_robot_step(d->step) == -1)
        return 2;
    if (movie != NULL)
        wb_supervisor_movie_start_recording(movie, MOVIE_WIDTH, MOVIE_HEIGHT, 0, MOVIE_QUALITY, 1,
                                            false);
    if (animation != NULL && !wb_supervisor_animation_start_recording(animation)) {
        printf("s2w_director: cannot record the animation %s\n", animation);
        return 1;
    }
    for (;;) {
        place(d, d->t, d->playing ? fmod(wb_robot_get_time() / PULSE_SECONDS, 1.0) : 0.5);
        if (animation == NULL)
            show_labels(d);
        if (wb_robot_step(d->step) == -1)
            return 2;
        if (d->playing)
            advance(d);
        else if ((hold -= d->step) <= 0)
            break;
    }
    if (animation != NULL && !wb_supervisor_animation_stop_recording()) {
        printf("s2w_director: cannot finish the animation %s\n", animation);
        status = 1;
    }
    if (movie != NULL) {
        wb_supervisor_movie_stop_recording();
        while (!wb_supervisor_movie_is_ready())
            if (wb_robot_step(d->step) == -1)
                return 2;
        if (wb_supervisor_movie_failed()) {
            printf("s2w_director: the movie %s failed: Webots must render to record one\n",
                   movie);
            status = 1;
        }
    }
    if (status == 0)
        printf("s2w_director: recorded %d rounds as %s\n", d->replay.rounds,
               movie != NULL ? movie : animation);
    fflush(stdout);
    return status;
}

/*
 * Opens the replay to follow, and waits, stepping Webots, until its header
 * line is whole. Returns 0, or -1 with `error` set.
 */
static int start_following(Director *d, const char *path, char *error, size_t error_size) {
    if (s2w_webots_tail_open(path, &d->tail, error, error_size) != 0)
        return -1;
    set_label(d, 0, 0, INK, "Waiting for the replay's first line");
    for (;;) {
        if (s2w_webots_tail(&d->tail, &d->replay, error, error_size) < 0)
            return -1;
        if (d->tail.begun)
            return 0;
        nanosleep(&NAP, NULL);
        if (wb_robot_step(d->step) == -1) {
            snprintf(error, error_size, "Webots stopped before the replay had a first line");
            return -1;
        }
    }
}

/* Stops here: quits Webots with `status` when checking, else just steps until it closes. */
static int finish(const Director *d, bool checking, int status) {
    if (checking)
        wb_supervisor_simulation_quit(status);
    while (wb_robot_step(d->step) != -1)
        ;
    wb_robot_cleanup();
    return status;
}

/* The index in s2w_webots_speeds of `speed` rounds a second; the default's if it is none. */
static int speed_index(int speed) {
    int fallback = 0;

    for (int k = 0; k < S2W_WEBOTS_SPEEDS; k++) {
        if (s2w_webots_speeds[k] == speed)
            return k;
        if (s2w_webots_speeds[k] == S2W_WEBOTS_SPEED)
            fallback = k;
    }
    return fallback;
}

/* Whether the replay is the one the world was made from, if the world says (`hash`). */
static bool same_match(const Director *d, const char *hash, char *error, size_t error_size) {
    char mine[32];

    snprintf(mine, sizeof mine, "%016llx", (unsigned long long)d->replay.scene.header_hash);
    if (hash == NULL || strcmp(hash, mine) == 0)
        return true;
    snprintf(error, error_size, "the replay is of another match than this world was made for "
             "(its first line has changed); run s2w-webots again");
    return false;
}

int main(int argc, char **argv) {
    static Director d; /* large: it holds the replay */
    const char *checking = getenv("S2W_DIRECTOR_CHECK"), *path = NULL, *hash = NULL;
    const char *movie = NULL, *animation = NULL;
    bool check_mode = checking != NULL && strcmp(checking, "1") == 0;
    char error[1024], problem[1100];
    int status;

    wb_robot_init();
    d.step = (int)wb_robot_get_basic_time_step();
    d.speed = speed_index(S2W_WEBOTS_SPEED);
    d.playing = true;
    d.hold_ms = HOLD_MS;
    d.readings = false;
    d.tail.fd = -1;
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--follow") == 0)
            d.follow = true;
        else if (strcmp(argv[i], "--header") == 0 && i + 1 < argc)
            hash = argv[++i];
        else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc)
            d.speed = speed_index(atoi(argv[++i]));
        else if (strcmp(argv[i], "--readings") == 0)
            d.readings = true;
        else if (strcmp(argv[i], "--movie") == 0 && i + 1 < argc)
            movie = argv[++i];
        else if (strcmp(argv[i], "--animation") == 0 && i + 1 < argc)
            animation = argv[++i];
        else
            path = argv[i];
    if (path == NULL) {
        snprintf(error, sizeof error, "no replay: the world's director has no controllerArgs");
    } else if ((d.follow ? start_following(&d, path, error, sizeof error)
                         : s2w_webots_load(path, &d.replay, error, sizeof error)) == 0 &&
               same_match(&d, hash, error, sizeof error)) {
        d.cell = d.replay.scene.cell_mm / 1000.0;
        if (find_robots(&d, error, sizeof error) && find_markers(&d, error, sizeof error))
            error[0] = '\0';
    }
    if (error[0] != '\0') {
        fprintf(stderr, "s2w_director: %s\n", error);
        snprintf(problem, sizeof problem, "s2w_director: %s", error);
        show_problem(problem);
        s2w_webots_tail_close(&d.tail);
        return finish(&d, check_mode, 2);
    }
    if (check_mode || movie != NULL || animation != NULL) {
        if (check_mode)
            status = d.follow ? check_following(&d) : check(&d);
        else
            status = record(&d, movie, animation);
        s2w_webots_tail_close(&d.tail);
        return finish(&d, true, status);
    }

    wb_keyboard_enable(d.step);
    for (;;) {
        read_more(&d);
        if (d.replay.rounds > 0)
            place(&d, d.t, d.playing ? fmod(wb_robot_get_time() / PULSE_SECONDS, 1.0) : 0.5);
        show_labels(&d);
        if (wb_robot_step(d.step) == -1)
            break;
        if (d.replay.rounds > 0) {
            read_keys(&d);
            advance(&d);
        }
    }
    s2w_webots_tail_close(&d.tail);
    wb_robot_cleanup();
    return 0;
}
