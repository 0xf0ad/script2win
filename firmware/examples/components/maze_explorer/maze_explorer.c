/*
 * The explorer's mapping and route planning (see maze_explorer.h), shared by
 * the example robots.
 */
#include "maze_explorer.h"

#include <stdlib.h>

static const int DX[4] = {0, 1, 0, -1};
static const int DY[4] = {-1, 0, 1, 0};

/* The direction a quarter turn clockwise from d, and the one opposite d. */
static int right_of(int d) { return (d + 1) & 3; }
static int opposite(int d) { return (d + 2) & 3; }

/*
 * Starts in the middle of an empty map, facing north. Starting anywhere in a
 * maze of side n, the robot stays within n-1 cells of its start, so a map of
 * side 2n+1 always holds it.
 */
bool explorer_init(Explorer *a, int cell_mm, int max_side, int patience) {
    size_t cells;

    a->cell_mm = cell_mm;
    a->side = 2 * max_side + 1;
    cells = (size_t)a->side * (size_t)a->side;
    if (cells > 65535) {
        return false; /* the queue holds 16-bit cell numbers */
    }
    a->walls = calloc(cells, 1);
    a->visited = calloc(cells, 1);
    a->avoid_until = calloc(cells, sizeof *a->avoid_until);
    a->stamp = calloc(cells, sizeof *a->stamp);
    a->first_step = calloc(cells, 1);
    a->queue = calloc(cells, sizeof *a->queue);
    a->depth = NULL;
    a->radar = NULL;
    a->search = 0;
    a->x = max_side;
    a->y = max_side;
    a->dir = EXPLORER_NORTH;
    a->pending = STOP;
    a->patience = patience;
    a->blocked = 0;
    a->retreat_dir = -1;
    a->hold = 0;
    return a->walls && a->visited && a->avoid_until && a->stamp && a->first_step && a->queue;
}

/* Adds the per-cell radar readings and route lengths that plan_by_radar() needs. */
bool explorer_use_radar(Explorer *a) {
    size_t cells = (size_t)a->side * (size_t)a->side;
    uint16_t *depth = calloc(cells, sizeof *depth);
    int32_t *radar = calloc(cells, sizeof *radar);

    if (depth == NULL || radar == NULL) {
        free(depth);
        free(radar);
        return false;
    }
    a->depth = depth;
    a->radar = radar;
    return true;
}

/* True if cell (x, y) lies inside the map. */
static bool on_map(const Explorer *a, int x, int y) {
    return x >= 0 && y >= 0 && x < a->side && y < a->side;
}

/* Where cell (x, y) is in the map's per-cell arrays: row by row from the top left. */
static int map_index(const Explorer *a, int x, int y) {
    return y * a->side + x;
}

/* True if the side of (x, y) toward dir has been seen, with no wall in it. */
static bool known_open(const Explorer *a, int x, int y, int dir) {
    uint8_t w = a->walls[map_index(a, x, y)];

    return (w & (16u << dir)) && !(w & (1u << dir));
}

/*
 * Records the wall between (x, y) and its neighbour toward dir. A passage
 * once seen open stays open unless a bump (`proven`) says otherwise.
 */
static void note_wall(Explorer *a, int x, int y, int dir, bool wall, bool proven) {
    int nx = x + DX[dir];
    int ny = y + DY[dir];
    int back = opposite(dir);
    uint8_t *here = &a->walls[map_index(a, x, y)];

    if (wall && !proven && known_open(a, x, y, dir)) {
        return;
    }
    *here = (uint8_t)((*here & ~(1u << dir)) | (wall ? 1u << dir : 0) | (16u << dir));
    if (on_map(a, nx, ny)) {
        uint8_t *there = &a->walls[map_index(a, nx, ny)];

        *there = (uint8_t)((*there & ~(1u << back)) | (wall ? 1u << back : 0) | (16u << back));
    }
}

/* The movement that heads toward absolute direction `dir` from the current heading. */
static Movement toward(const Explorer *a, int dir) {
    if (dir == a->dir) {
        return MOVE_FORWARD;
    }
    if (dir == opposite(a->dir)) {
        return MOVE_BACKWARD;
    }
    return dir == right_of(a->dir) ? TURN_RIGHT : TURN_LEFT;
}

/* Updates the pose (or the map) once the outcome of the last movement is known. */
static void apply_outcome(Explorer *a, ActionResult result, uint32_t round) {
    Movement act = a->pending;
    int dir = act == MOVE_BACKWARD ? opposite(a->dir) : a->dir;
    int nx = a->x + DX[dir];
    int ny = a->y + DY[dir];

    a->pending = STOP;
    if (act == TURN_LEFT || act == TURN_RIGHT) {
        if (result == RESULT_OK) {
            a->dir = act == TURN_LEFT ? (a->dir + 3) & 3 : right_of(a->dir);
        }
    } else if (result == RESULT_OK) {
        a->x = nx;
        a->y = ny;
        a->blocked = 0;
    } else if (result == RESULT_BUMPED) {
        note_wall(a, a->x, a->y, dir, true, true); /* misread the wall: fix the map */
    } else if (result == RESULT_BLOCKED && on_map(a, nx, ny)) {
        /* A robot is there: plan around that cell, longer with every refusal in a row. */
        a->blocked++;
        a->avoid_until[map_index(a, nx, ny)] = round + (uint32_t)(a->patience * a->blocked);
    }
}

/* What the radar read in a visited cell, or "far" if nothing. */
static int64_t radar_at(const Explorer *a, int cell) {
    int32_t mm = a->radar[cell];

    return mm < 0 ? INT32_MAX : mm;
}

/*
 * The radar version of plan(): of the cells not yet visited, the one whose
 * route plus straight-line distance to the station is shortest. Its distance
 * is taken as what the radar read in the visited cell next to it. Ties go to
 * the cell found first, as in plan().
 */
static int plan_by_radar(Explorer *a, bool avoid, uint32_t round) {
    static const int preference[4] = {0, 1, 3, 2};
    int start = map_index(a, a->x, a->y);
    int head = 0;
    int tail = 0;
    int best = -1;
    int64_t best_score = 0;

    a->search++;
    a->stamp[start] = a->search;
    a->depth[start] = 0;
    a->queue[tail++] = (uint16_t)start;
    while (head < tail) {
        int cell = a->queue[head++];
        int x = cell % a->side;
        int y = cell / a->side;

        for (int i = 0; i < 4; i++) {
            int dir = cell == start ? (a->dir + preference[i]) & 3 : i;
            int nx = x + DX[dir];
            int ny = y + DY[dir];
            int next;

            if (!known_open(a, x, y, dir) || !on_map(a, nx, ny)) {
                continue;
            }
            next = map_index(a, nx, ny);
            if (a->stamp[next] == a->search || (avoid && a->avoid_until[next] > round)) {
                continue;
            }
            a->stamp[next] = a->search;
            a->first_step[next] = (uint8_t)(cell == start ? dir : a->first_step[cell]);
            a->depth[next] = (uint16_t)(a->depth[cell] + 1);
            if (!a->visited[next]) {
                int64_t score = (int64_t)a->depth[next] * a->cell_mm + radar_at(a, cell);

                if (best < 0 || score < best_score) {
                    best = next;
                    best_score = score;
                }
                continue; /* not mapped yet: no known way on */
            }
            a->queue[tail++] = (uint16_t)next;
        }
    }
    return best < 0 ? -1 : a->first_step[best];
}

/*
 * Breadth-first search through mapped passages for the nearest cell not yet
 * visited. Returns the direction of the first step, or -1 if none is
 * reachable. With `avoid`, cells a robot was recently found in are left out.
 */
static int plan(Explorer *a, bool avoid, uint32_t round) {
    /* From the robot's own cell, try straight on first, to save turns. */
    static const int preference[4] = {0, 1, 3, 2};
    int start = map_index(a, a->x, a->y);
    int head = 0;
    int tail = 0;

    if (a->radar != NULL) {
        return plan_by_radar(a, avoid, round);
    }
    a->search++;
    a->stamp[start] = a->search;
    a->queue[tail++] = (uint16_t)start;
    while (head < tail) {
        int cell = a->queue[head++];
        int x = cell % a->side;
        int y = cell / a->side;

        for (int i = 0; i < 4; i++) {
            int dir = cell == start ? (a->dir + preference[i]) & 3 : i;
            int nx = x + DX[dir];
            int ny = y + DY[dir];
            int next;

            if (!known_open(a, x, y, dir) || !on_map(a, nx, ny)) {
                continue;
            }
            next = map_index(a, nx, ny);
            if (a->stamp[next] == a->search || (avoid && a->avoid_until[next] > round)) {
                continue;
            }
            a->stamp[next] = a->search;
            a->first_step[next] = (uint8_t)(cell == start ? dir : a->first_step[cell]);
            if (!a->visited[next]) {
                return a->first_step[next];
            }
            a->queue[tail++] = (uint16_t)next;
        }
    }
    return -1;
}

/*
 * True if a reading shows a wall right next to the robot: that reads half a
 * cell (plus noise), the next wall along at least one and a half.
 */
static bool wall_near(int32_t mm, int cell_mm) {
    return mm != SENSOR_NO_READING && mm < cell_mm;
}

/*
 * One round's decision (see maze_explorer.h); STOP at the station or while a
 * move is under way. Otherwise it takes the last move's outcome into its pose,
 * maps the four walls around its cell, and then, the first that applies:
 * finishes stepping aside (and stays there a while), heads for the next
 * unexplored cell around any robot in the way, explores again if no cell is
 * left at all, or waits for the robot in the way, stepping aside after a
 * second refusal in a row.
 */
Movement explorer_act(Explorer *a, const SensorData *s, const RobotStatus *st) {
    const int32_t readings[4] = {s->front_mm, s->right_mm, s->back_mm, s->left_mm};
    int x;
    int y;
    int dir;

    if (st->at_station || st->motion != MOTION_IDLE || st->move_result == RESULT_PENDING) {
        return STOP;
    }
    if (a->pending != STOP) {
        apply_outcome(a, st->move_result, st->round);
    }
    x = a->x;
    y = a->y;
    if (!on_map(a, x, y)) {
        return STOP; /* the maze is bigger than the map */
    }

    /* Map the four walls around this cell; readings[rel] is relative to the heading. */
    for (int rel = 0; rel < 4; rel++) {
        note_wall(a, x, y, (a->dir + rel) & 3, wall_near(readings[rel], a->cell_mm), false);
    }
    a->visited[map_index(a, x, y)] = 1;
    if (a->radar != NULL) {
        a->radar[map_index(a, x, y)] = s->radar_mm;
    }

    /* Finish stepping aside, however many turns it takes, then let the robot pass. */
    if (a->retreat_dir < 0 && a->hold > 0) {
        a->hold--;
        return STOP;
    }
    if (a->retreat_dir >= 0) {
        a->pending = toward(a, a->retreat_dir);
        if (a->pending == MOVE_FORWARD || a->pending == MOVE_BACKWARD) {
            a->retreat_dir = -1;
        }
        return a->pending;
    }

    /* Head for the nearest unexplored cell, around any robot in the way. */
    dir = plan(a, true, st->round);
    if (dir >= 0) {
        a->pending = toward(a, dir);
        return a->pending;
    }

    if (plan(a, false, st->round) < 0) {
        /*
         * Nothing left to explore, and no station: a robot stood in a passage
         * the first time it was seen, and it was mapped as a wall. Forget the
         * walls (keeping the passages known to be open) and explore again.
         */
        for (int i = 0; i < a->side * a->side; i++) {
            unsigned known = a->walls[i] >> 4;
            unsigned open = known & ~a->walls[i] & 15u;

            a->walls[i] = (uint8_t)(open << 4);
            a->visited[i] = 0;
        }
        return STOP;
    }

    /*
     * The only way on is through a robot. After the first refusal, wait for it
     * to move; after a second one in a row, step aside to make room.
     */
    if (a->blocked >= 2) {
        static const int preference[4] = {2, 1, 3, 0}; /* back first: away from it */

        for (int i = 0; i < 4; i++) {
            int d = (a->dir + preference[i]) & 3;
            int nx = x + DX[d];
            int ny = y + DY[d];

            if (known_open(a, x, y, d) && on_map(a, nx, ny) &&
                a->avoid_until[map_index(a, nx, ny)] <= st->round) {
                a->retreat_dir = d;
                a->hold = a->patience * a->blocked;
                a->pending = toward(a, d);
                if (a->pending == MOVE_FORWARD || a->pending == MOVE_BACKWARD) {
                    a->retreat_dir = -1;
                }
                return a->pending;
            }
        }
    }
    return STOP;
}
