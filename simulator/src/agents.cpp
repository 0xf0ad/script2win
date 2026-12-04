/* Native test agents and a runner for them. */
#include "s2w/sim/agents.h"

/*
 * A wall right next to the robot reads cell/2 (plus noise); the next one
 * along reads at least 1.5 cells. Halfway between tells them apart while the
 * noise stays below half a cell. A reading of S2W_NO_READING means open.
 */
static bool wall_near(int32_t mm, int cell_mm) {
    return mm != S2W_NO_READING && mm < cell_mm;
}

/* Readings indexed by direction relative to the heading: 0 front, 1 right, 2 back, 3 left. */
static int32_t reading(const S2wSensors *s, int relative) {
    switch (relative & 3) {
    case 0: return s->front_mm;
    case 1: return s->right_mm;
    case 2: return s->back_mm;
    default: return s->left_mm;
    }
}

/* ---- wall follower ----------------------------------------------------- */

void s2w_wall_follower_init(S2wWallFollower *a, int cell_mm, bool right_hand) {
    a->cell_mm = cell_mm;
    a->right_hand = right_hand;
    a->must_advance = false;
}

S2wAction s2w_wall_follower_act(void *state, const S2wObservation *o) {
    S2wWallFollower *a = (S2wWallFollower *)state;
    bool front_open = !wall_near(o->sensors.front_mm, a->cell_mm);
    bool hand_open = !wall_near(a->right_hand ? o->sensors.right_mm : o->sensors.left_mm,
                                a->cell_mm);

    if (o->at_station || o->motion != S2W_IDLE)
        return S2W_STOP;
    if (a->must_advance) {
        a->must_advance = false;
        if (front_open)
            return S2W_FORWARD;
    }
    if (hand_open) {
        a->must_advance = true;
        return a->right_hand ? S2W_TURN_RIGHT : S2W_TURN_LEFT;
    }
    if (front_open)
        return S2W_FORWARD;
    return a->right_hand ? S2W_TURN_LEFT : S2W_TURN_RIGHT;
}

/* ---- explorer ---------------------------------------------------------- */

void s2w_explorer_init(S2wExplorer *a, int cell_mm, int max_side, int patience) {
    /* Starting anywhere in a maze of side n, the robot stays within n-1 cells of its start. */
    size_t cells;

    a->cell_mm = cell_mm;
    a->side = 2 * max_side + 1;
    cells = (size_t)a->side * a->side;
    a->walls.assign(cells, 0);
    a->visited.assign(cells, 0);
    a->avoid_until.assign(cells, 0);
    a->stamp.assign(cells, 0);
    a->first_step.assign(cells, 0);
    a->search = 0;
    a->pose.x = max_side;
    a->pose.y = max_side;
    a->pose.dir = S2W_NORTH;
    a->pending = S2W_STOP;
    a->patience = patience;
    a->blocked = 0;
    a->retreat_dir = -1;
    a->hold = 0;
}

static bool on_map(const S2wExplorer *a, int x, int y) {
    return x >= 0 && y >= 0 && x < a->side && y < a->side;
}

static int map_index(const S2wExplorer *a, int x, int y) {
    return y * a->side + x;
}

static bool known_open(const S2wExplorer *a, int x, int y, int dir);

/*
 * Records the wall between (x, y) and its neighbour toward dir. A robot next
 * to this one reads like a wall, but nothing can make a wall read open, so a
 * passage once seen open stays open unless a bump (`proven`) says otherwise.
 */
static void note_wall(S2wExplorer *a, int x, int y, int dir, bool wall, bool proven) {
    int nx = x + s2w_dir_dx(dir);
    int ny = y + s2w_dir_dy(dir);
    int back = s2w_dir_opposite(dir);
    uint8_t *here = &a->walls[map_index(a, x, y)];

    if (wall && !proven && known_open(a, x, y, dir))
        return;
    *here = (uint8_t)((*here & ~(1u << dir)) | (wall ? 1u << dir : 0) | (16u << dir));
    if (on_map(a, nx, ny)) {
        uint8_t *there = &a->walls[map_index(a, nx, ny)];

        *there = (uint8_t)((*there & ~(1u << back)) | (wall ? 1u << back : 0) | (16u << back));
    }
}

static bool known_open(const S2wExplorer *a, int x, int y, int dir) {
    uint8_t w = a->walls[map_index(a, x, y)];

    return (w & (16u << dir)) && !(w & (1u << dir));
}

/* The action that heads toward absolute direction `dir` from the current heading. */
static S2wAction toward(const S2wExplorer *a, int dir) {
    if (dir == a->pose.dir)
        return S2W_FORWARD;
    if (dir == s2w_dir_opposite(a->pose.dir))
        return S2W_BACKWARD;
    return dir == s2w_dir_right(a->pose.dir) ? S2W_TURN_RIGHT : S2W_TURN_LEFT;
}

/* Updates the local pose (or map) once the outcome of the last action is known. */
static void apply_outcome(S2wExplorer *a, S2wResult result, uint32_t round) {
    S2wAction act = a->pending;
    int dir = act == S2W_BACKWARD ? s2w_dir_opposite(a->pose.dir) : a->pose.dir;
    int nx = a->pose.x + s2w_dir_dx(dir);
    int ny = a->pose.y + s2w_dir_dy(dir);

    a->pending = S2W_STOP;
    if (act == S2W_TURN_LEFT || act == S2W_TURN_RIGHT) {
        if (result == S2W_RESULT_OK)
            a->pose.dir = act == S2W_TURN_LEFT ? s2w_dir_left(a->pose.dir)
                                               : s2w_dir_right(a->pose.dir);
    } else if (result == S2W_RESULT_OK) {
        a->pose.x = nx;
        a->pose.y = ny;
        a->blocked = 0;
    } else if (result == S2W_RESULT_BUMPED) {
        note_wall(a, a->pose.x, a->pose.y, dir, true, true); /* misread the wall: fix the map */
    } else if (result == S2W_RESULT_BLOCKED && on_map(a, nx, ny)) {
        /* A robot is there: plan around that cell, longer with every refusal in a row. */
        a->blocked++;
        a->avoid_until[map_index(a, nx, ny)] = round + (uint32_t)(a->patience * a->blocked);
    }
}

/*
 * Breadth-first search through mapped passages for the nearest cell not yet
 * visited. Returns the direction of the first step, or -1 if none is
 * reachable. With `avoid`, cells a robot was recently found in are left out.
 */
static int plan(S2wExplorer *a, bool avoid, uint32_t round) {
    /* From the robot's own cell, try straight on first, to save turns. */
    static const int preference[4] = {0, 1, 3, 2};
    std::vector<int> queue;
    int start = map_index(a, a->pose.x, a->pose.y);

    a->search++;
    a->stamp[start] = a->search;
    queue.push_back(start);
    for (size_t head = 0; head < queue.size(); head++) {
        int cell = queue[head];
        int x = cell % a->side;
        int y = cell / a->side;

        for (int i = 0; i < 4; i++) {
            int dir = cell == start ? (a->pose.dir + preference[i]) & 3 : i;
            int nx = x + s2w_dir_dx(dir);
            int ny = y + s2w_dir_dy(dir);
            int next;

            if (!known_open(a, x, y, dir) || !on_map(a, nx, ny))
                continue;
            next = map_index(a, nx, ny);
            if (a->stamp[next] == a->search || (avoid && a->avoid_until[next] > round))
                continue;
            a->stamp[next] = a->search;
            a->first_step[next] = (uint8_t)(cell == start ? dir : a->first_step[cell]);
            if (!a->visited[next])
                return a->first_step[next];
            queue.push_back(next);
        }
    }
    return -1;
}

S2wAction s2w_explorer_act(void *state, const S2wObservation *o) {
    S2wExplorer *a = (S2wExplorer *)state;
    int x;
    int y;
    int dir;

    if (o->at_station || o->motion != S2W_IDLE)
        return S2W_STOP;
    if (a->pending != S2W_STOP)
        apply_outcome(a, o->last_result, o->round);
    x = a->pose.x;
    y = a->pose.y;
    if (!on_map(a, x, y))
        return S2W_STOP; /* the maze is bigger than max_side promised */

    /* Map the four walls around this cell. */
    for (int rel = 0; rel < 4; rel++)
        note_wall(a, x, y, (a->pose.dir + rel) & 3, wall_near(reading(&o->sensors, rel), a->cell_mm),
                  false);
    a->visited[map_index(a, x, y)] = 1;

    /* Finish stepping aside, however many turns it takes, then let the robot pass. */
    if (a->retreat_dir < 0 && a->hold > 0) {
        a->hold--;
        return S2W_STOP;
    }
    if (a->retreat_dir >= 0) {
        a->pending = toward(a, a->retreat_dir);
        if (a->pending == S2W_FORWARD || a->pending == S2W_BACKWARD)
            a->retreat_dir = -1;
        return a->pending;
    }

    /* Head for the nearest unexplored cell, around any robot in the way. */
    dir = plan(a, true, o->round);
    if (dir >= 0) {
        a->pending = toward(a, dir);
        return a->pending;
    }

    if (plan(a, false, o->round) < 0) {
        /*
         * Nothing left to explore, and no station: a robot stood in a passage
         * the first time it was seen, and it was mapped as a wall. Forget the
         * walls (keeping the passages known to be open) and explore again.
         */
        for (size_t i = 0; i < a->walls.size(); i++) {
            unsigned known = a->walls[i] >> 4;
            unsigned open = known & ~a->walls[i] & 15u;

            a->walls[i] = (uint8_t)(open << 4);
        }
        a->visited.assign(a->visited.size(), 0);
        return S2W_STOP;
    }

    /*
     * The only way on is through a robot. After the first refusal, wait for it
     * to move; after a second one in a row, step aside to make room.
     */
    if (a->blocked >= 2) {
        static const int preference[4] = {2, 1, 3, 0}; /* back first: away from it */

        for (int i = 0; i < 4; i++) {
            int d = (a->pose.dir + preference[i]) & 3;
            int nx = x + s2w_dir_dx(d);
            int ny = y + s2w_dir_dy(d);

            if (known_open(a, x, y, d) && on_map(a, nx, ny) &&
                a->avoid_until[map_index(a, nx, ny)] <= o->round) {
                a->retreat_dir = d;
                a->hold = a->patience * a->blocked;
                a->pending = toward(a, d);
                if (a->pending == S2W_FORWARD || a->pending == S2W_BACKWARD)
                    a->retreat_dir = -1;
                return a->pending;
            }
        }
    }
    return S2W_STOP;
}

/* ---- runner ------------------------------------------------------------ */

bool s2w_run(S2wWorld *w, const S2wController *controllers, void *const *states,
             uint32_t max_rounds) {
    while (!s2w_world_over(w) && w->round < max_rounds) {
        S2wAction actions[S2W_MAX_ROBOTS];

        for (int i = 0; i < w->robot_count; i++) {
            S2wObservation o;

            /* Arrived or out of energy: its controller is not asked again. */
            actions[i] = S2W_STOP;
            if (!s2w_world_racing(w, i) || !s2w_world_has_power(w, i))
                continue;
            s2w_world_observe(w, i, &o);
            actions[i] = controllers[i](states[i], &o);
        }
        s2w_world_step(w, actions, NULL);
    }
    return s2w_world_all_finished(w);
}
