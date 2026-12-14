/*
 * The explorer's mapping and route planning (see maze_explorer.h), shared by
 * the example robots.
 *
 * The map is a grid of cells in the robot's own frame: it starts in the
 * middle, facing "north". Each cell has a walls byte, which says for each of
 * its four sides whether it has been seen and whether there is a wall, and
 * remembers whether the robot has been in it.
 */
#include "maze_explorer.h"

#include <stdlib.h>

/* One step north, east, south and west: directions are numbered clockwise. */
static const int DX[4] = {0, 1, 0, -1};
static const int DY[4] = {-1, 0, 1, 0};

/* A walls byte: bit d is set if there is a wall toward d, bit 4 + d once that side is seen. */
#define WALL(d) (1u << (d))
#define KNOWN(d) (16u << (d))

/* The direction a quarter turn clockwise from d, anticlockwise, and the opposite one. */
static int right_of(int d) { return (d + 1) & 3; }
static int left_of(int d) { return (d + 3) & 3; }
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
    a->avoid_until = calloc(cells, sizeof(*a->avoid_until));
    a->stamp = calloc(cells, sizeof(*a->stamp));
    a->first_step = calloc(cells, 1);
    a->queue = calloc(cells, sizeof(*a->queue));
    a->radar = NULL;
    a->search = 0;
    a->x = max_side;
    a->y = max_side;
    a->dir = EXPLORER_NORTH;
    a->pending = STOP;
    a->patience = patience;
    a->blocked = 0;
    a->retreat_dir = -1;
    a->stepped_dir = -1;
    a->hold = 0;
    return a->walls && a->visited && a->avoid_until && a->stamp && a->first_step && a->queue;
}

/* Keeps the radar's reading in every cell visited, for plan() to steer by. */
bool explorer_use_radar(Explorer *a) {
    a->radar = calloc((size_t)a->side * (size_t)a->side, sizeof(*a->radar));
    return a->radar != NULL;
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

    return (w & KNOWN(dir)) && !(w & WALL(dir));
}

/* Marks the side toward dir of a walls byte as seen, with a wall or without. */
static void set_side(uint8_t *w, int dir, bool wall) {
    *w = (uint8_t)((*w & ~WALL(dir)) | KNOWN(dir) | (wall ? WALL(dir) : 0));
}

/*
 * Records the wall between (x, y) and its neighbour toward dir, on both
 * sides. A passage once seen open stays open unless a bump (`proven`) says
 * otherwise: a "wall" there is more likely a robot standing in it.
 */
static void note_wall(Explorer *a, int x, int y, int dir, bool wall, bool proven) {
    int nx = x + DX[dir];
    int ny = y + DY[dir];

    if (wall && !proven && known_open(a, x, y, dir)) {
        return;
    }
    set_side(&a->walls[map_index(a, x, y)], dir, wall);
    if (on_map(a, nx, ny)) {
        set_side(&a->walls[map_index(a, nx, ny)], opposite(dir), wall);
    }
}

/*
 * True if a reading shows a wall right next to the robot: that reads half a
 * cell (plus noise), the next wall along at least one and a half.
 */
static bool wall_near(int32_t mm, int cell_mm) {
    return mm != SENSOR_NO_READING && mm < cell_mm;
}

/* Maps the four sides of the robot's cell from this round's readings, and marks it visited. */
static void map_cell(Explorer *a, const SensorData *s) {
    /* Relative to the heading: front, right, back, left. */
    const int32_t readings[4] = {s->front_mm, s->right_mm, s->back_mm, s->left_mm};
    int cell = map_index(a, a->x, a->y);

    for (int rel = 0; rel < 4; rel++) {
        note_wall(a, a->x, a->y, (a->dir + rel) & 3, wall_near(readings[rel], a->cell_mm), false);
    }
    a->visited[cell] = 1;
    if (a->radar != NULL) {
        a->radar[cell] = s->radar_mm;
    }
}

/*
 * Nothing is left to explore, yet there was no station: a robot stood in a
 * passage the first time it was seen, and it was mapped as a wall. Forgets
 * every wall and every visit, keeping only the passages known to be open,
 * so that exploring starts again.
 */
static void forget_walls(Explorer *a) {
    for (int i = 0; i < a->side * a->side; i++) {
        uint8_t w = a->walls[i];
        uint8_t open = (uint8_t)((w >> 4) & ~w & 15u); /* bit d: side d seen, no wall */

        a->walls[i] = (uint8_t)(open << 4);
        a->visited[i] = 0;
    }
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
            a->dir = act == TURN_LEFT ? left_of(a->dir) : right_of(a->dir);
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
 * Breadth-first search from the robot's cell, through passages known to be
 * open, for a cell it has not visited. Returns the direction of the first
 * step toward it, or -1 if there is none. With `avoid`, cells a robot was
 * recently found in are left out.
 *
 * Which cell: without the radar, the nearest, which is the first one found.
 * With it, the one whose route plus straight-line distance to the station is
 * shortest, that distance being what the radar read in the visited cell next
 * to it; ties go to the cell found first.
 */
static int plan(Explorer *a, bool avoid, uint32_t round) {
    /* From the robot's own cell, try straight on first, to save turns. */
    static const int preference[4] = {0, 1, 3, 2};
    int start = map_index(a, a->x, a->y);
    int head = 0;         /* the queue: cells reached, waiting to be searched from */
    int tail = 0;
    int ring_end = 1;     /* where the cells one step further away start in the queue */
    int steps = 1;        /* steps from the start to the cells being reached now */
    int best = -1;
    int64_t best_score = 0;

    /* A new search number: no cell's stamp holds it yet, so none is reached yet. */
    a->search++;
    a->stamp[start] = a->search;
    a->queue[tail++] = (uint16_t)start;
    while (head < tail) {
        int cell;
        int x;
        int y;

        if (head == ring_end) {
            steps++;
            ring_end = tail;
        }
        cell = a->queue[head++];
        x = cell % a->side;
        y = cell / a->side;
        for (int i = 0; i < 4; i++) {
            int dir = cell == start ? (a->dir + preference[i]) & 3 : i;
            int nx = x + DX[dir];
            int ny = y + DY[dir];
            int next;
            int64_t score;

            if (!known_open(a, x, y, dir) || !on_map(a, nx, ny)) {
                continue;
            }
            next = map_index(a, nx, ny);
            if (a->stamp[next] == a->search || (avoid && a->avoid_until[next] > round)) {
                continue; /* reached already, or a robot was just there */
            }
            a->stamp[next] = a->search;
            a->first_step[next] = (uint8_t)(cell == start ? dir : a->first_step[cell]);
            if (a->visited[next]) {
                a->queue[tail++] = (uint16_t)next; /* mapped: search on from there */
                continue;
            }
            if (a->radar == NULL) {
                return a->first_step[next];
            }
            score = (int64_t)steps * a->cell_mm + radar_at(a, cell);
            if (best < 0 || score < best_score) {
                best = next;
                best_score = score;
            }
        }
    }
    return best < 0 ? -1 : a->first_step[best];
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

/* Heads toward `dir`, a turn first if it is to the side; kept in `pending` for its verdict. */
static Movement go(Explorer *a, int dir) {
    a->pending = toward(a, dir);
    return a->pending;
}

/*
 * The only way on is through a robot that has refused it twice in a row:
 * picks a free side to step aside to, back first, and how long to stay
 * there. False if there is none.
 */
static bool choose_retreat(Explorer *a, uint32_t round) {
    static const int preference[4] = {2, 1, 3, 0}; /* back, right, left, ahead */

    for (int i = 0; i < 4; i++) {
        int d = (a->dir + preference[i]) & 3;
        int nx = a->x + DX[d];
        int ny = a->y + DY[d];

        if (known_open(a, a->x, a->y, d) && on_map(a, nx, ny) &&
            a->avoid_until[map_index(a, nx, ny)] <= round) {
            a->retreat_dir = d;
            a->hold = a->patience * a->blocked;
            return true;
        }
    }
    return false;
}

/* Steps aside, turning first if needed; once the step is sent, `hold` takes over. */
static Movement step_aside(Explorer *a) {
    Movement m = go(a, a->retreat_dir);

    if (m == MOVE_FORWARD || m == MOVE_BACKWARD) {
        a->stepped_dir = a->retreat_dir;
        a->retreat_dir = -1;
    }
    return m;
}

/*
 * One round's decision (see maze_explorer.h). STOP at the station or while a
 * movement is under way. Otherwise it takes the last movement's outcome into
 * its pose, maps the cell it is in, and then does the first that applies:
 * finish stepping aside and stay there a while; head for the next unexplored
 * cell around any robot in the way; start exploring again if the map has no
 * unexplored cell left at all; wait for the robot in the way, stepping aside
 * after its second refusal in a row.
 */
Movement explorer_act(Explorer *a, const SensorData *s, const RobotStatus *st) {
    int dir;

    a->stepped_dir = -1;
    if (st->at_station || st->motion != MOTION_IDLE || st->move_result == RESULT_PENDING) {
        return STOP;
    }
    if (a->pending != STOP) {
        apply_outcome(a, st->move_result, st->round);
    }
    if (!on_map(a, a->x, a->y)) {
        return STOP; /* the maze is bigger than the map */
    }
    map_cell(a, s);

    if (a->retreat_dir >= 0) {
        return step_aside(a);
    }
    if (a->hold > 0) {
        a->hold--;
        return STOP;
    }
    dir = plan(a, true, st->round);
    if (dir >= 0) {
        return go(a, dir);
    }
    if (plan(a, false, st->round) < 0) {
        forget_walls(a);
        return STOP;
    }
    if (a->blocked >= 2 && choose_retreat(a, st->round)) {
        return step_aside(a);
    }
    return STOP; /* wait for the robot in the way */
}

/*
 * Forgets the movement explorer_act() just returned, which was not sent. If
 * it was the step aside, that is returned again at the next decision, and the
 * hold starts only after it.
 */
void explorer_cancel(Explorer *a) {
    a->pending = STOP;
    if (a->stepped_dir >= 0) {
        a->retreat_dir = a->stepped_dir;
        a->stepped_dir = -1;
    }
}
