/*
 * Grid mazes for the world simulator.
 *
 * Cells are addressed (x, y) with x growing east and y growing south; (0, 0)
 * is the north-west corner. A generated maze is random, the broadcast station
 * is in a random cell, and the starts (two or more) are other random cells,
 * all at the same path distance from the station. Everything follows from the
 * seed.
 */
#ifndef S2W_SIM_MAZE_H
#define S2W_SIM_MAZE_H

#include <stddef.h>
#include <stdint.h>

#include <vector>

#define S2W_MAZE_MIN_SIDE 3
#define S2W_MAZE_MAX_SIDE 255
#define S2W_MAZE_MAX_STARTS 8

/* Compass directions, clockwise; turning right adds 1 (mod 4). */
enum {
    S2W_NORTH = 0,
    S2W_EAST = 1,
    S2W_SOUTH = 2,
    S2W_WEST = 3,
};

typedef struct S2wPose {
    int x;
    int y;
    int dir; /* S2W_NORTH .. S2W_WEST */
} S2wPose;

typedef struct S2wMazeConfig {
    int width;          /* 3 .. 255 */
    int height;         /* 3 .. 255 */
    uint64_t seed;
    int loop_percent;   /* 0: a perfect maze (one path); up to 100: walls removed for loops */
    int start_percent;  /* how far the starts are from the station, as a percentage of
                           the largest path distance enough cells share; 1 .. 100 */
    int starts;         /* how many starts to place: 2 .. S2W_MAZE_MAX_STARTS */
} S2wMazeConfig;

/*
 * A maze. It holds a std::vector, so create it as a normal variable and never
 * memset() it.
 */
typedef struct S2wMaze {
    int width;
    int height;
    std::vector<uint8_t> open; /* per cell: bit d set = passage toward direction d */
    S2wPose station;           /* the finish; its dir is unused */
    int start_count;           /* starts placed: 2 .. S2W_MAZE_MAX_STARTS */
    S2wPose start[S2W_MAZE_MAX_STARTS]; /* different cells, the same path distance from
                                           the station */
} S2wMaze;

/* Direction helpers. */
int s2w_dir_dx(int dir);
int s2w_dir_dy(int dir);
int s2w_dir_right(int dir);
int s2w_dir_left(int dir);
int s2w_dir_opposite(int dir);

/*
 * A width x height grid with every wall in place, the station in the middle,
 * and two starts on the station (for hand-built mazes).
 */
void s2w_maze_init_closed(S2wMaze *maze, int width, int height);

/* Generates a maze. Returns 0, or -1 with the reason in `error`. */
int s2w_maze_generate(S2wMaze *maze, const S2wMazeConfig *config, char *error,
                      size_t error_size);

bool s2w_maze_contains(const S2wMaze *maze, int x, int y);

/* True if one can move from (x, y) toward `dir`. The outer boundary is always closed. */
bool s2w_maze_is_open(const S2wMaze *maze, int x, int y, int dir);

/*
 * Opens or closes the wall between (x, y) and its neighbour toward `dir`, on
 * both sides. Returns false (and changes nothing) for the outer boundary.
 */
bool s2w_maze_set_open(S2wMaze *maze, int x, int y, int dir, bool open);

/* Path length in cells from (x, y) to every cell, by breadth-first search; -1 if unreachable. */
void s2w_maze_distances(const S2wMaze *maze, int x, int y, std::vector<int> *distances);

/*
 * Draws the maze as text into `out`: "+---+" walls, "*" the station, and the
 * robots as ^ > v < by heading (robots may be NULL when count is 0).
 */
void s2w_maze_render(const S2wMaze *maze, const S2wPose *robots, int count,
                     std::vector<char> *out);

/*
 * A fingerprint of the layout, station and starts, for regression tests and
 * replays. A maze with two starts has the same fingerprint as before mazes
 * could have more.
 */
uint64_t s2w_maze_digest(const S2wMaze *maze);

#endif
