/*
 * The smallest useful robot: it keeps its right hand on the wall.
 *
 * That always reaches the station in a maze without loops. In a maze with
 * loops it can circle an island of walls forever; see the explorer example
 * for a robot that maps the maze instead.
 */
#include <stdbool.h>
#include <stdio.h>

#include "robot.h"

/*
 * A wall right next to the robot reads half a cell (plus noise); the next
 * one along reads at least one and a half. One cell tells them apart.
 */
static bool wall_near(int32_t mm, int cell_mm) {
    return mm != SENSOR_NO_READING && mm < cell_mm;
}

/*
 * The robot's program: one move per round. It turns right wherever the right
 * is open (and then drives into the opening), else goes straight, else turns
 * left. It never returns.
 */
void app_main(void) {
    robot_init();
    MatchInfo info = robot_get_info();
    bool must_advance = false; /* just turned toward an opening: drive into it */

    printf("wall follower: %dx%d maze, %d mm cells\n", info.maze_width, info.maze_height,
           info.cell_mm);

    for (;;) {
        /* One iteration per round: the readings arrive at the round's start. */
        SensorData s = robot_read_sensors();
        RobotStatus st = robot_get_status();

        if (st.at_station || st.motion != MOTION_IDLE || st.move_result == RESULT_PENDING) {
            continue; /* finished, or the last move is still under way */
        }
        bool front_open = !wall_near(s.front_mm, info.cell_mm);
        bool right_open = !wall_near(s.right_mm, info.cell_mm);

        if (must_advance) {
            must_advance = false;
            if (front_open) {
                robot_move(MOVE_FORWARD);
                continue;
            }
        }
        if (right_open) {
            must_advance = true;
            robot_move(TURN_RIGHT);
        } else if (front_open) {
            robot_move(MOVE_FORWARD);
        } else {
            robot_move(TURN_LEFT);
        }
    }
}
