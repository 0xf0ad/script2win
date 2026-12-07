/*
 * s2w-sim: generate a maze and run a native agent in it, without the emulator.
 *
 *   s2w-sim --seed 7 --size 21x15 --agent explore --robots 2
 *
 * Prints the maze, the shortest path from the starts, how the run went and the
 * final positions.
 */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "s2w/sim/agents.h"
#include "s2w/sim/world.h"

static const char usage[] =
    "usage: s2w-sim [options]\n"
    "  --seed N          maze and noise seed (default 1)\n"
    "  --size WxH        sides from 3 to 255 (default 15x15)\n"
    "  --loops P         percent of extra walls removed, 0 to 100 (default 10)\n"
    "  --agent NAME      explore, wall or none (default explore)\n"
    "  --robots N        1 to 8; all run the same agent (default 1)\n"
    "  --noise MM        distance sensor noise (default 10)\n"
    "  --move-rounds N   rounds per cell (default 4)\n"
    "  --turn-rounds N   rounds per quarter turn (default 2)\n"
    "  --battery N       energy units in a full battery; 0 for none (default 100000000)\n"
    "  --rounds N        give up after N rounds (default 2000)\n";

/* A whole non-negative number, or false. */
static bool parse_number(const char *text, long *value) {
    char *end;

    if (!isdigit((unsigned char)text[0]))   return false;
    errno = 0;
    *value = strtol(text, &end, 10);
    return errno == 0 && *end == '\0';
}

/* One robot's energy, in a line. */
static void print_energy(const S2wEnergy *e, int64_t full) {
    if (e->battery < 0)
        printf("  energy: no battery;");
    else if (e->empty_round >= 0)
        printf("  energy: ran out in round %" PRId64 ";", e->empty_round);
    else
        printf("  energy: %" PRId64 " of %" PRId64 " left;", e->battery, full);
    printf(" used %" PRId64 " moving and %" PRId64 " sensing\n", e->motor, e->sensors);
}

static void print(const std::vector<char> *text) {
    fwrite(text->data(), 1, text->size(), stdout);
}

int main(int argc, char **argv) {
    S2wWorldConfig config;
    S2wWorld world;
    const char *agent = "explore";
    long rounds = 2000;
    char error[256];

    s2w_world_config_init(&config);
    config.robot_count = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        long n = 0;
        bool ok = v != NULL;

        if (v == NULL) {
            fputs(usage, stderr);
            return 2;
        }
        i++;
        if (!strcmp(a, "--agent")) {
            agent = v;
        } else if (!strcmp(a, "--size")) {
            ok = sscanf(v, "%dx%d", &config.maze.width, &config.maze.height) == 2;
        } else if (!strcmp(a, "--seed")) {
            ok = parse_number(v, &n);
            config.maze.seed = (uint64_t)n;
        } else if (!strcmp(a, "--loops")) {
            ok = parse_number(v, &n);
            config.maze.loop_percent = (int)n;
        } else if (!strcmp(a, "--robots")) {
            ok = parse_number(v, &n);
            config.robot_count = (int)n;
        } else if (!strcmp(a, "--noise")) {
            ok = parse_number(v, &n);
            config.distance_noise_mm = (int)n;
        } else if (!strcmp(a, "--move-rounds")) {
            ok = parse_number(v, &n);
            config.move_rounds = (int)n;
        } else if (!strcmp(a, "--turn-rounds")) {
            ok = parse_number(v, &n);
            config.turn_rounds = (int)n;
        } else if (!strcmp(a, "--battery")) {
            ok = parse_number(v, &n);
            config.energy.battery = n;
        } else if (!strcmp(a, "--rounds")) {
            ok = parse_number(v, &rounds);
        } else {
            ok = false;
        }
        if (!ok) {
            fprintf(stderr, "s2w-sim: bad option %s %s\n", a, v);
            fputs(usage, stderr);
            return 2;
        }
    }
    if (strcmp(agent, "explore") && strcmp(agent, "wall") && strcmp(agent, "none")) {
        fprintf(stderr, "s2w-sim: unknown agent %s\n", agent);
        return 2;
    }
    if (s2w_world_init(&world, &config, error, sizeof error) != 0) {
        fprintf(stderr, "s2w-sim: %s\n", error);
        return 2;
    }

    /* The maze, and how far the starts really are from the station. */
    {
        std::vector<char> picture;
        std::vector<int> distance;

        s2w_world_render(&world, &picture);
        print(&picture);
        s2w_maze_distances(&world.maze, world.maze.station.x, world.maze.station.y, &distance);
        printf("seed %" PRIu64 ", %dx%d, loops %d%%: shortest path from the start%s is %d cells\n",
               config.maze.seed, config.maze.width, config.maze.height, config.maze.loop_percent,
               config.robot_count > 1 ? "s" : "",
               distance[world.maze.start[0].y * world.maze.width + world.maze.start[0].x]);
    }
    if (!strcmp(agent, "none"))
        return 0;

    /* Each robot gets its own agent state. */
    {
        S2wExplorer explorers[S2W_MAX_ROBOTS];
        S2wWallFollower followers[S2W_MAX_ROBOTS];
        S2wController controllers[S2W_MAX_ROBOTS];
        void *states[S2W_MAX_ROBOTS];
        std::vector<char> picture;

        for (int i = 0; i < config.robot_count; i++) {
            if (!strcmp(agent, "explore")) {
                /* Different patience, so two explorers never back off in step. */
                s2w_explorer_init(&explorers[i], config.cell_mm, S2W_MAZE_MAX_SIDE, 8 + 16 * i);
                controllers[i] = s2w_explorer_act;
                states[i] = &explorers[i];
            } else {
                s2w_wall_follower_init(&followers[i], config.cell_mm, true);
                controllers[i] = s2w_wall_follower_act;
                states[i] = &followers[i];
            }
        }
        s2w_run(&world, controllers, states, (uint32_t)rounds);
        for (int i = 0; i < config.robot_count; i++) {
            const S2wRobot *r = &world.robot[i];

            if (r->finished_round >= 0)
                printf("robot %d: reached the station in round %" PRId64, i, r->finished_round);
            else
                printf("robot %d: not there after %" PRIu32 " rounds", i, world.round);
            printf(" (%" PRIu32 " cells travelled, %" PRIu32 " bumps)\n", r->moves, r->bumps);
            print_energy(&r->energy, config.energy.battery);
        }
        if (config.robot_count > 1) {
            /* The first to arrive wins; several first in the same round tie. */
            int64_t first = -1;
            int winner = -1;

            for (int i = 0; i < config.robot_count; i++) {
                int64_t f = world.robot[i].finished_round;

                if (f < 0 || (first >= 0 && f > first))
                    continue;
                winner = first == f ? -1 : i;
                first = f;
            }
            if (first < 0)
                puts("nobody arrived");
            else if (winner < 0)
                puts("a tie");
            else
                printf("robot %d wins\n", winner);
        }
        s2w_world_render(&world, &picture);
        print(&picture);
    }
    return 0;
}
