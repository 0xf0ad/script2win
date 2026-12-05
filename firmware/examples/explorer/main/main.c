/*
 * Explorer robot: maps the maze from its distance sensors and always heads
 * for the nearest cell it has not visited, by the shortest route through its
 * map (firmware/examples/components/maze_explorer). It is never told where
 * it is, so it counts its own moves. It reaches every reachable cell, so it
 * finds the station in any maze, loops or not.
 *
 * It makes exactly the same decisions as the simulator's native explorer
 * (simulator/src/agents.cpp); the tests compare the two.
 */
#include <stdio.h>

#include "maze_explorer.h"
#include "robot.h"

/*
 * The robot's program: sizes the map for this maze, then each round hands the
 * readings to the explorer and sends the move it picks. It never returns; with
 * a maze too big for the map it just lets the rounds pass.
 */
void app_main(void) {
    static Explorer explorer;
    MatchInfo info;
    int max_side;

    robot_init();
    info = robot_get_info();
    max_side = info.maze_width > info.maze_height ? info.maze_width : info.maze_height;
    if (!explorer_init(&explorer, info.cell_mm, max_side, 8)) {
        printf("explorer: a %dx%d maze is too big for this robot's map\n", info.maze_width,
               info.maze_height);
        for (;;) {
            robot_wait_round();
        }
    }
    printf("explorer: %dx%d maze, map %dx%d\n", info.maze_width, info.maze_height,
           explorer.side, explorer.side);

    for (;;) {
        /* One decision per round, on readings taken at the round's start. */
        SensorData s = robot_read_sensors();
        RobotStatus st = robot_get_status();
        Movement m = explorer_act(&explorer, &s, &st);

        if (m != STOP) {
            robot_move(m);
        }
    }
}
