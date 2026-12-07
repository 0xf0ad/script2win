/*
 * Maze generation.
 *
 * Randomised Kruskal: walls are knocked down in random order whenever they
 * separate two cells not yet connected, which gives a uniformly shuffled
 * perfect maze (exactly one path between any two cells). Loops are then
 * added by knocking down a share of the walls still standing. Finally the
 * station goes in a random cell and the two starts in two other random cells
 * at the same path distance from it.
 */
#include "s2w/sim/maze.h"

#include <stdio.h>
#include <string.h>

#include "s2w/sim/rng.h"

static const int DX[4] = {0, 1, 0, -1};
static const int DY[4] = {-1, 0, 1, 0};

int s2w_dir_dx(int dir) { return DX[dir & 3]; }
int s2w_dir_dy(int dir) { return DY[dir & 3]; }
int s2w_dir_right(int dir) { return (dir + 1) & 3; }
int s2w_dir_left(int dir) { return (dir + 3) & 3; }
int s2w_dir_opposite(int dir) { return (dir + 2) & 3; }

static int cell_index(const S2wMaze *m, int x, int y) {
    return y * m->width + x;
}

void s2w_maze_init_closed(S2wMaze *maze, int width, int height) {
    maze->width = width;
    maze->height = height;
    maze->open.assign((size_t)width * height, 0);
    maze->station.x = width / 2;
    maze->station.y = height / 2;
    maze->station.dir = S2W_NORTH;
    maze->start_count = 2;
    for (int i = 0; i < S2W_MAZE_MAX_STARTS; i++)
        maze->start[i] = maze->station;
}

bool s2w_maze_contains(const S2wMaze *maze, int x, int y) {
    return x >= 0 && y >= 0 && x < maze->width && y < maze->height;
}

bool s2w_maze_is_open(const S2wMaze *maze, int x, int y, int dir) {
    if (!s2w_maze_contains(maze, x, y))
        return false;
    return (maze->open[cell_index(maze, x, y)] >> (dir & 3)) & 1;
}

bool s2w_maze_set_open(S2wMaze *maze, int x, int y, int dir, bool open) {
    int nx = x + DX[dir & 3];
    int ny = y + DY[dir & 3];
    uint8_t here = (uint8_t)(1u << (dir & 3));
    uint8_t there = (uint8_t)(1u << s2w_dir_opposite(dir));

    if (!s2w_maze_contains(maze, x, y) || !s2w_maze_contains(maze, nx, ny))
        return false;
    if (open) {
        maze->open[cell_index(maze, x, y)] |= here;
        maze->open[cell_index(maze, nx, ny)] |= there;
    } else {
        maze->open[cell_index(maze, x, y)] &= (uint8_t)~here;
        maze->open[cell_index(maze, nx, ny)] &= (uint8_t)~there;
    }
    return true;
}

/* Walls are numbered cell * 2 + (0: the cell's east wall, 1: its south wall). */
static void open_wall(S2wMaze *m, int wall) {
    int cell = wall / 2;

    s2w_maze_set_open(m, cell % m->width, cell / m->width, wall % 2 == 0 ? S2W_EAST : S2W_SOUTH,
                      true);
}

static bool wall_is_open(const S2wMaze *m, int wall) {
    int cell = wall / 2;

    return s2w_maze_is_open(m, cell % m->width, cell / m->width,
                            wall % 2 == 0 ? S2W_EAST : S2W_SOUTH);
}

static void shuffle(std::vector<int> *items, S2wRng *rng) {
    for (size_t i = items->size(); i > 1; i--) {
        size_t j = s2w_rng_below(rng, (uint32_t)i);
        int t = (*items)[i - 1];

        (*items)[i - 1] = (*items)[j];
        (*items)[j] = t;
    }
}

/* Union-find root, with path halving. */
static int find_root(std::vector<int> *parent, int i) {
    while ((*parent)[i] != i) {
        (*parent)[i] = (*parent)[(*parent)[i]];
        i = (*parent)[i];
    }
    return i;
}

static void report(char *error, size_t error_size, const char *message) {
    snprintf(error, error_size, "%s", message);
}

/* A random open direction out of (x, y): a robot placed there can drive off. */
static int random_open_dir(const S2wMaze *m, int x, int y, S2wRng *rng) {
    int dirs[4];
    int count = 0;

    for (int d = 0; d < 4; d++)
        if (s2w_maze_is_open(m, x, y, d))
            dirs[count++] = d;
    return dirs[s2w_rng_below(rng, (uint32_t)count)];
}

/*
 * Puts the station in a random cell and the starts in different random cells
 * at the same path distance D from it. D is the largest distance shared by
 * at least as many cells as there are starts, scaled by start_percent: the
 * largest such distance at or below that, or else the smallest. If no
 * distance is shared by enough cells (a single corridor seen from its end),
 * the next random station is tried. Returns false if no station works.
 */
static bool place_station_and_starts(S2wMaze *m, int start_percent, int starts, S2wRng *rng) {
    int cells = m->width * m->height;
    std::vector<int> order(cells);
    std::vector<int> distance;
    std::vector<int> count;

    for (int i = 0; i < cells; i++)
        order[i] = i;
    shuffle(&order, rng);
    for (int k = 0; k < cells; k++) {
        std::vector<int> candidates;
        int station = order[k];
        int largest = 0;
        int smallest = 0;
        int limit;
        int want = 0;

        s2w_maze_distances(m, station % m->width, station / m->width, &distance);
        count.assign(cells, 0);
        for (int i = 0; i < cells; i++)
            if (distance[i] > 0)
                count[distance[i]]++;
        for (int d = 1; d < cells; d++)
            if (count[d] >= starts) {
                largest = d;
                if (smallest == 0)
                    smallest = d;
            }
        if (largest == 0)
            continue;
        limit = largest * start_percent / 100;
        for (int d = 1; d <= limit; d++)
            if (count[d] >= starts)
                want = d;
        if (want == 0)
            want = smallest;

        for (int i = 0; i < cells; i++)
            if (distance[i] == want)
                candidates.push_back(i);
        {
            /*
             * Different candidates, uniformly: the k-th start is the j-th of
             * the n - k candidates not taken yet, j drawn at random.
             */
            uint32_t n = (uint32_t)candidates.size();
            std::vector<bool> taken(n, false);
            int start[S2W_MAZE_MAX_STARTS];

            for (int k = 0; k < starts; k++) {
                uint32_t j = s2w_rng_below(rng, n - (uint32_t)k);
                uint32_t c = 0;

                while (taken[c] || j > 0) {
                    if (!taken[c])
                        j--;
                    c++;
                }
                taken[c] = true;
                start[k] = candidates[c];
            }
            m->station.x = station % m->width;
            m->station.y = station / m->width;
            m->station.dir = S2W_NORTH;
            m->start_count = starts;
            for (int r = 0; r < starts; r++) {
                m->start[r].x = start[r] % m->width;
                m->start[r].y = start[r] / m->width;
                m->start[r].dir = random_open_dir(m, m->start[r].x, m->start[r].y, rng);
            }
            for (int r = starts; r < S2W_MAZE_MAX_STARTS; r++)
                m->start[r] = m->station;
        }
        return true;
    }
    return false;
}

int s2w_maze_generate(S2wMaze *maze, const S2wMazeConfig *c, char *error, size_t error_size) {
    std::vector<int> walls;
    std::vector<int> parent;
    S2wRng rng;
    int cells;

    if (c->width < S2W_MAZE_MIN_SIDE || c->height < S2W_MAZE_MIN_SIDE ||
        c->width > S2W_MAZE_MAX_SIDE || c->height > S2W_MAZE_MAX_SIDE) {
        report(error, error_size, "maze sides must be between 3 and 255");
        return -1;
    }
    if (c->loop_percent < 0 || c->loop_percent > 100) {
        report(error, error_size, "loop_percent must be between 0 and 100");
        return -1;
    }
    if (c->start_percent < 1 || c->start_percent > 100) {
        report(error, error_size, "start_percent must be between 1 and 100");
        return -1;
    }
    if (c->starts < 2 || c->starts > S2W_MAZE_MAX_STARTS) {
        snprintf(error, error_size, "a maze has 2 to %d starts", S2W_MAZE_MAX_STARTS);
        return -1;
    }

    s2w_maze_init_closed(maze, c->width, c->height);
    s2w_rng_seed(&rng, c->seed, S2W_STREAM_MAZE);
    cells = c->width * c->height;

    /* Every interior wall, once: each cell's east and south walls. */
    for (int i = 0; i < cells; i++) {
        if (i % c->width + 1 < c->width)
            walls.push_back(i * 2);
        if (i / c->width + 1 < c->height)
            walls.push_back(i * 2 + 1);
    }
    shuffle(&walls, &rng);

    /* Kruskal: knock a wall down if it separates two unconnected regions. */
    parent.resize(cells);
    for (int i = 0; i < cells; i++)
        parent[i] = i;
    for (size_t w = 0; w < walls.size(); w++) {
        int a = walls[w] / 2;
        int b = a + (walls[w] % 2 == 0 ? 1 : c->width);
        int ra = find_root(&parent, a);
        int rb = find_root(&parent, b);

        if (ra != rb) {
            parent[ra] = rb;
            open_wall(maze, walls[w]);
        }
    }

    /* Loops: knock down a share of the walls still standing. */
    if (c->loop_percent > 0) {
        std::vector<int> standing;

        for (size_t w = 0; w < walls.size(); w++)
            if (!wall_is_open(maze, walls[w]))
                standing.push_back(walls[w]);
        shuffle(&standing, &rng);
        for (size_t i = 0; i < standing.size() * (size_t)c->loop_percent / 100; i++)
            open_wall(maze, standing[i]);
    }

    if (!place_station_and_starts(maze, c->start_percent, c->starts, &rng)) {
        snprintf(error, error_size, "no %d cells are equally far from any station; try a "
                 "larger maze", c->starts);
        return -1;
    }
    return 0;
}

void s2w_maze_distances(const S2wMaze *maze, int x, int y, std::vector<int> *distances) {
    std::vector<int> queue;

    distances->assign(maze->open.size(), -1);
    if (!s2w_maze_contains(maze, x, y))
        return;
    queue.push_back(cell_index(maze, x, y));
    (*distances)[queue[0]] = 0;
    for (size_t head = 0; head < queue.size(); head++) {
        int cell = queue[head];
        int cx = cell % maze->width;
        int cy = cell / maze->width;

        for (int d = 0; d < 4; d++) {
            int next;

            if (!s2w_maze_is_open(maze, cx, cy, d))
                continue;
            next = cell_index(maze, cx + DX[d], cy + DY[d]);
            if ((*distances)[next] < 0) {
                (*distances)[next] = (*distances)[cell] + 1;
                queue.push_back(next);
            }
        }
    }
}

static void put(std::vector<char> *out, const char *text) {
    out->insert(out->end(), text, text + strlen(text));
}

void s2w_maze_render(const S2wMaze *maze, const S2wPose *robots, int count,
                     std::vector<char> *out) {
    static const char heading[4] = {'^', '>', 'v', '<'};

    out->clear();
    for (int y = 0; y < maze->height; y++) {
        /* The wall line above row y, then the row itself. */
        for (int x = 0; x < maze->width; x++)
            put(out, s2w_maze_is_open(maze, x, y, S2W_NORTH) ? "+   " : "+---");
        put(out, "+\n");
        for (int x = 0; x < maze->width; x++) {
            char cell[5] = "    ";

            cell[0] = s2w_maze_is_open(maze, x, y, S2W_WEST) ? ' ' : '|';
            if (x == maze->station.x && y == maze->station.y)
                cell[2] = '*';
            for (int i = 0; i < count; i++)
                if (robots[i].x == x && robots[i].y == y)
                    cell[2] = heading[robots[i].dir & 3];
            put(out, cell);
        }
        put(out, "|\n");
    }
    for (int x = 0; x < maze->width; x++)
        put(out, "+---");
    put(out, "+\n");
}

uint64_t s2w_maze_digest(const S2wMaze *maze) {
    uint64_t hash = 14695981039346656037ull;
    int32_t fields[10] = {maze->width,       maze->height,       maze->station.x,
                          maze->station.y,   maze->start[0].x,   maze->start[0].y,
                          maze->start[0].dir, maze->start[1].x,  maze->start[1].y,
                          maze->start[1].dir};
    const unsigned char *bytes = (const unsigned char *)fields;

    /* FNV-1a over the fields (little-endian hosts), the passage bits, then any more starts. */
    for (size_t i = 0; i < sizeof fields; i++)
        hash = (hash ^ bytes[i]) * 1099511628211ull;
    for (size_t i = 0; i < maze->open.size(); i++)
        hash = (hash ^ maze->open[i]) * 1099511628211ull;
    for (int s = 2; s < maze->start_count; s++) {
        int32_t more[3] = {maze->start[s].x, maze->start[s].y, maze->start[s].dir};

        bytes = (const unsigned char *)more;
        for (size_t i = 0; i < sizeof more; i++)
            hash = (hash ^ bytes[i]) * 1099511628211ull;
    }
    return hash;
}
