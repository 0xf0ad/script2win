/*
 * Webots worlds from replays (competition/include/s2w/match/webots.h). None
 * of these tests needs Webots: they check what s2w-webots reads and writes.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <vector>

#include "s2w/match/replay.h"
#include "s2w/match/webots.h"
#include "s2w/sim/agents.h"
#include "s2w/sim/maze.h"
#include "test.h"
#include "scratch.h"

static const double QUARTER_TURN = 1.57079632679489661923;

static void append(std::vector<char> *out, const char *text) {
    out->insert(out->end(), text, text + strlen(text));
}

static bool contains(const std::vector<char> *text, const char *needle) {
    size_t n = strlen(needle);

    for (size_t i = 0; i + n <= text->size(); i++)
        if (memcmp(text->data() + i, needle, n) == 0)
            return true;
    return false;
}

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");

    CHECK_MSG(f != NULL, "cannot write %s", path);
    CHECK(fputs(text, f) >= 0);
    CHECK(fclose(f) == 0);
}

/* The bits a replay records for cell (x, y): a wall toward d sets bit d. */
static int wall_bits(const S2wMaze *maze, int x, int y) {
    int bits = 0;

    for (int d = 0; d < 4; d++)
        if (!s2w_maze_is_open(maze, x, y, d))
            bits |= 1 << d;
    return bits;
}

/*
 * A replay header for `maze`, written the way s2w_replay_header() writes
 * the maze, with `count` robots named "r0", "r1", ... on the given starts.
 */
static void header_for(const S2wMaze *maze, int cell_mm, const S2wPose *starts, int count,
                       std::vector<char> *out) {
    char buf[128];

    out->clear();
    append(out, "{\"format\":\"s2w-replay\",\"version\":2,\"settings\":\"seed = 7\\n\","
                "\"console_max\":2048,\"robots\":[");
    for (int i = 0; i < count; i++) {
        snprintf(buf, sizeof buf, "%s{\"name\":\"r%d\",\"firmware\":\"r%d.elf\",\"sha256\":\"0\"}",
                 i > 0 ? "," : "", i, i);
        append(out, buf);
    }
    snprintf(buf, sizeof buf, "],\"seed\":7,\"maze\":{\"width\":%d,\"height\":%d,\"cell_mm\":%d,"
             "\"station\":[%d,%d],\"walls\":\"", maze->width, maze->height, cell_mm,
             maze->station.x, maze->station.y);
    append(out, buf);
    for (int y = 0; y < maze->height; y++)
        for (int x = 0; x < maze->width; x++)
            out->push_back("0123456789abcdef"[wall_bits(maze, x, y)]);
    append(out, "\"},\"starts\":[");
    for (int i = 0; i < count; i++) {
        snprintf(buf, sizeof buf, "%s[%d,%d,%d]", i > 0 ? "," : "", starts[i].x, starts[i].y,
                 starts[i].dir);
        append(out, buf);
    }
    append(out, "],\"rules\":{\"max_rounds\":2000,\"battery\":1000},\"columns\":[\"ran\",\"x\","
                "\"y\",\"dir\",\"motion\",\"rounds_left\",\"to_x\",\"to_y\",\"to_dir\","
                "\"finished\",\"battery\"]}\n");
}

static void read_ok(const std::vector<char> *header, S2wWebotsScene *scene) {
    char error[512];

    CHECK_MSG(s2w_webots_read_header(header->data(), header->size(), scene, error,
                                     sizeof error) == 0, "%s", error);
}

/* Whether the grid line a run lies on has a wall at cell side k along it. */
static bool line_has_wall(const std::vector<uint8_t> *walls, int width, int height, bool along_x,
                          int line, int k) {
    if (k < 0 || k >= (along_x ? width : height))
        return false;
    if (along_x)
        return line < height ? (*walls)[(size_t)line * width + k] & (1 << S2W_NORTH)
                             : (*walls)[(size_t)(line - 1) * width + k] & (1 << S2W_SOUTH);
    return line < width ? (*walls)[(size_t)k * width + line] & (1 << S2W_WEST)
                        : (*walls)[(size_t)k * width + line - 1] & (1 << S2W_EAST);
}

TEST(merged_walls_cover_exactly_the_maze_walls) {
    static const int shapes[][3] = {{3, 3, 0},   {5, 4, 10},  {15, 15, 10}, {31, 9, 50},
                                    {255, 3, 0}, {3, 255, 30}, {40, 40, 100}};
    char error[512];

    for (size_t k = 0; k < sizeof shapes / sizeof shapes[0]; k++)
        for (uint64_t seed = 1; seed <= 4; seed++) {
            S2wMazeConfig config = {shapes[k][0], shapes[k][1], seed, shapes[k][2], 60, 2};
            std::vector<S2wWebotsWall> runs;
            std::vector<uint8_t> back;
            std::vector<char> header;
            S2wWebotsScene scene;
            S2wMaze maze;
            size_t sides = 0, covered = 0;

            CHECK_MSG(s2w_maze_generate(&maze, &config, error, sizeof error) == 0, "%s", error);
            header_for(&maze, 200, maze.start, 2, &header);
            read_ok(&header, &scene);
            for (int y = 0; y < maze.height; y++)
                for (int x = 0; x < maze.width; x++)
                    CHECK_EQ(scene.walls[(size_t)y * maze.width + x], wall_bits(&maze, x, y));

            s2w_webots_wall_runs(&scene, &runs);
            s2w_webots_expand_runs(scene.width, scene.height, &runs, &back);
            CHECK_MSG(back == scene.walls, "%dx%d seed %d: the runs are not the maze's walls",
                      scene.width, scene.height, (int)seed);

            /* No run overlaps another, and none could be longer. */
            for (int line = 0; line <= scene.height; line++)
                for (int x = 0; x < scene.width; x++)
                    sides += line_has_wall(&scene.walls, scene.width, scene.height, true, line, x);
            for (int line = 0; line <= scene.width; line++)
                for (int y = 0; y < scene.height; y++)
                    sides += line_has_wall(&scene.walls, scene.width, scene.height, false, line, y);
            for (size_t i = 0; i < runs.size(); i++) {
                const S2wWebotsWall *r = &runs[i];
                int line = r->along_x ? r->y : r->x, first = r->along_x ? r->x : r->y;

                CHECK(r->cells >= 1);
                covered += r->cells;
                CHECK(!line_has_wall(&scene.walls, scene.width, scene.height, r->along_x, line,
                                     first - 1));
                CHECK(!line_has_wall(&scene.walls, scene.width, scene.height, r->along_x, line,
                                     first + r->cells));
            }
            CHECK_EQ(covered, sides);
            CHECK(runs.size() < sides);
        }
}

/* The number after `key` in the node defined as `def`, the k-th if it has several. */
static double number_in(const std::vector<char> *world, const char *def, const char *key, int k) {
    std::vector<char> text(*world);
    const char *node, *at;
    char *end;
    double value = 0;

    text.push_back('\0');
    node = strstr(text.data(), def);
    CHECK_MSG(node != NULL, "no %s", def);
    at = strstr(node, key);
    CHECK_MSG(at != NULL && (strchr(node, '}') == NULL || at < strchr(node, '}')),
              "%s has no %s", def, key);
    at += strlen(key);
    for (int i = 0; i <= k; i++) {
        value = strtod(at, &end);
        CHECK_MSG(end != at, "%s's %s has no number %d", def, key, k);
        at = end;
    }
    return value;
}

/* The robot's centre and heading in the world, from webots.h. */
static void expect_pose(const std::vector<char> *world, const char *def, double x, double y,
                        int dir, int width, int height, double cell) {
    double angle = number_in(world, def, "rotation", 3), want = (1 - dir) * QUARTER_TURN;

    CHECK_MSG(fabs(number_in(world, def, "translation", 0) - (x + 0.5 - width / 2.0) * cell) <
                  1e-9, "%s x", def);
    CHECK_MSG(fabs(number_in(world, def, "translation", 1) - (height / 2.0 - y - 0.5) * cell) <
                  1e-9, "%s y", def);
    CHECK(number_in(world, def, "translation", 2) == 0);
    CHECK(number_in(world, def, "rotation", 2) == 1);
    CHECK_MSG(fabs(remainder(angle - want, 4 * QUARTER_TURN)) < 1e-8, "%s heading %g", def,
              angle);
}

TEST(robots_and_the_station_stand_where_the_replay_says) {
    static const S2wPose starts[4] = {{0, 0, S2W_NORTH}, {3, 2, S2W_EAST}, {1, 1, S2W_SOUTH},
                                      {2, 0, S2W_WEST}};
    std::vector<char> header, world;
    S2wWebotsScene scene;
    S2wMaze maze;
    char def[32];

    s2w_maze_init_closed(&maze, 4, 3);
    maze.station.x = 3;
    maze.station.y = 0;
    header_for(&maze, 250, starts, 4, &header);
    read_ok(&header, &scene);
    CHECK_EQ(scene.robot_count, 4);
    CHECK(strcmp(scene.name[3], "r3") == 0 && strcmp(scene.seed, "7") == 0);
    s2w_webots_world(&scene, "/replays/m.jsonl", NULL, &world);

    for (int i = 0; i < 4; i++) {
        uint32_t colour = s2w_webots_robot_colour(i), mark = s2w_webots_mark_colour(i);

        snprintf(def, sizeof def, "DEF ROBOT%d ", i);
        expect_pose(&world, def, starts[i].x, starts[i].y, starts[i].dir, 4, 3, 0.25);
        CHECK(number_in(&world, def, "slot", 0) == i);
        CHECK(number_in(&world, def, "cellSize", 0) == 0.25);
        for (int c = 0; c < 3; c++) {
            CHECK(fabs(number_in(&world, def, " color", c) -
                       (colour >> (16 - 8 * c) & 0xff) / 255.0) < 1e-3);
            CHECK(fabs(number_in(&world, def, "markColor", c) -
                       (mark >> (16 - 8 * c) & 0xff) / 255.0) < 1e-3);
        }
    }
    CHECK(fabs(number_in(&world, "DEF STATION ", "translation", 0) - 0.375) < 1e-9);
    CHECK(fabs(number_in(&world, "DEF STATION ", "translation", 1) - 0.25) < 1e-9);
    CHECK(!contains(&world, "DEF ROBOT4 "));
}

/* The hex colour after `name: #` in the viewer's first (light) look. */
static uint32_t viewer_colour(const std::vector<char> *page, const char *name) {
    std::vector<char> text(*page);
    char key[32];
    const char *at;

    text.push_back('\0');
    snprintf(key, sizeof key, "%s: #", name);
    at = strstr(text.data(), key);
    CHECK_MSG(at != NULL, "the viewer has no %s", name);
    return (uint32_t)strtoul(at + strlen(key), NULL, 16);
}

TEST(robot_colours_are_the_viewers) {
    std::vector<char> page;
    char error[512], name[32];

    CHECK_MSG(s2w_read_file(S2W_SOURCE_DIR "/viewer/viewer.html", &page, error,
                            sizeof error) == 0, "%s", error);
    for (int i = 0; i < S2W_MAX_ROBOTS; i++) {
        snprintf(name, sizeof name, "--robot%d", i);
        CHECK_EQ(s2w_webots_robot_colour(i), viewer_colour(&page, name));
        snprintf(name, sizeof name, "--on-robot%d", i);
        CHECK_EQ(s2w_webots_mark_colour(i), viewer_colour(&page, name));
    }
}

/* A valid three-robot header on a closed 3x3 maze. */
static void small_header(std::vector<char> *out) {
    static const S2wPose starts[3] = {{0, 0, S2W_EAST}, {2, 2, S2W_WEST}, {1, 2, S2W_NORTH}};
    S2wMaze maze;

    s2w_maze_init_closed(&maze, 3, 3);
    header_for(&maze, 200, starts, 3, out);
}

/* `header` with the first `from` replaced by `to`. */
static void edited(const std::vector<char> *header, const char *from, const char *to,
                   std::vector<char> *out) {
    std::vector<char> text(*header);
    const char *at;

    text.push_back('\0');
    at = strstr(text.data(), from);
    CHECK_MSG(at != NULL, "the header has no %s", from);
    out->assign((const char *)text.data(), at);
    append(out, to);
    append(out, at + strlen(from));
}

TEST(the_director_is_given_the_replay_path) {
    S2wWebotsPlay follow = {true, 0, false, NULL, NULL};
    S2wWebotsPlay film = {false, 20, true, "/films/m.mp4", NULL};
    S2wWebotsPlay animation = {false, 0, false, NULL, "/films/m\n.html"};
    std::vector<char> header, other, world;
    S2wWebotsScene scene, again;
    char error[512], dir[PATH_MAX], args[200];

    small_header(&header);
    read_ok(&header, &scene);
    s2w_webots_world(&scene, "/a \"b\"\\c.jsonl", NULL, &world);
    CHECK(contains(&world, "controller \"s2w_director\""));
    snprintf(args, sizeof args, "controllerArgs [\n    \"--header\"\n    \"%016llx\"\n    "
             "\"/a \\\"b\\\"\\\\c.jsonl\"\n  ]", (unsigned long long)scene.header_hash);
    CHECK_MSG(contains(&world, args), "the world has no %s", args);
    CHECK(contains(&world, "supervisor TRUE"));
    CHECK(!contains(&world, "--follow"));
    s2w_webots_world(&scene, "/r/m.jsonl", &follow, &world);
    snprintf(args, sizeof args, "controllerArgs [\n    \"--follow\"\n    \"--header\"\n    "
             "\"%016llx\"\n    \"/r/m.jsonl\"\n  ]", (unsigned long long)scene.header_hash);
    CHECK_MSG(contains(&world, args), "the world has no %s", args);
    s2w_webots_world(&scene, "/r/m.jsonl", &film, &world);
    snprintf(args, sizeof args, "controllerArgs [\n    \"--speed\"\n    \"20\"\n    "
             "\"--readings\"\n    \"--movie\"\n    \"/films/m.mp4\"\n    \"--header\"\n    "
             "\"%016llx\"\n    \"/r/m.jsonl\"\n  ]", (unsigned long long)scene.header_hash);
    CHECK_MSG(contains(&world, args), "the world has no %s", args);

    /* The hash is the header line's, whatever ends it: another seed, another match. */
    other = header;
    while (other.back() == '\n')
        other.pop_back();
    read_ok(&other, &again);
    CHECK(again.header_hash == scene.header_hash);
    edited(&header, "\"seed\":7", "\"seed\":8", &other);
    read_ok(&other, &again);
    CHECK(again.header_hash != scene.header_hash);
    scratch_path(dir, sizeof dir, "never");
    CHECK(s2w_webots_write_project(dir, &scene, "/a\nb.jsonl", NULL, NULL, error,
                                   sizeof error) != 0);
    CHECK_MSG(strstr(error, "control character") != NULL, "%s", error);
    CHECK(s2w_webots_write_project(dir, &scene, "/r/m.jsonl", &animation, NULL, error,
                                   sizeof error) != 0);
    CHECK_MSG(strstr(error, "recording's path holds a control character") != NULL, "%s", error);
}

TEST(headers_no_match_could_write_are_refused) {
    static const char *const cases[][3] = {
        {"\"s2w-replay\"", "\"s2w-other\"", "not a script2win replay"},
        {"\"version\":2", "\"version\":1", "version 1 replay"},
        {"\"maze\":", "\"labyrinth\":", "no maze"},
        {"\"width\":3", "\"width\":2", "width and height"},
        {"\"height\":3", "\"height\":256", "width and height"},
        {"\"cell_mm\":200", "\"cell_mm\":9", "cell_mm"},
        {"\"station\":[1,1]", "\"station\":[3,1]", "station"},
        {"\"station\":[1,1]", "\"station\":[1]", "station"},
        {"\"fffffffff\"", "\"ffffffff\"", "one hex digit per cell"},
        {"\"fffffffff\"", "\"ffffgffff\"", "'g', not a hex digit"},
        {"\"fffffffff\"", "\"effffffff\"", "(0, 0) is open to the outside"},
        {"\"fffffffff\"", "\"ffffff7ff\"", "(0, 2) is open to the outside"},
        {"\"fffffffff\"", "\"dffffffff\"", "(0, 0) and (1, 0) disagree"},
        {"\"fffffffff\"", "\"fffbfffff\"", "(0, 1) and (0, 2) disagree"},
        {",[1,2,0]]", "]", "3 robots but 2 starts"},
        {"[2,2,3]", "[3,2,3]", "robot 1 does not start"},
        {"[2,2,3]", "[2,2,4]", "robot 1 does not start"},
        {"[2,2,3]", "[2,2]", "robot 1 does not start"},
        {"\"name\":\"r2\"", "\"name\":\"r 2\"", "robot 2's name"},
        {"\"robots\":[", "\"robots\":[{},{},{},{},{},{},{}, ", "1 to 8 robots"},
    };
    std::vector<char> header, broken;
    S2wWebotsScene scene;
    char error[512];

    small_header(&header);
    read_ok(&header, &scene);
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        edited(&header, cases[k][0], cases[k][1], &broken);
        CHECK_MSG(s2w_webots_read_header(broken.data(), broken.size(), &scene, error,
                                         sizeof error) != 0, "accepted: %s", cases[k][1]);
        CHECK_MSG(strstr(error, cases[k][2]) != NULL, "%s gave: %s", cases[k][1], error);
    }
    CHECK(s2w_webots_read_header("hello", 5, &scene, error, sizeof error) != 0);
    CHECK(strstr(error, "not a script2win replay") != NULL);
}

/* Whether the file at `path` holds exactly `len` bytes of `data`. */
static bool file_holds(const char *path, const void *data, size_t len) {
    std::vector<char> text;
    char error[512];

    return s2w_read_file(path, &text, error, sizeof error) == 0 && text.size() == len &&
           memcmp(text.data(), data, len) == 0;
}

TEST(a_project_folder_holds_the_world_its_protos_and_the_director) {
    static const char *const protos[] = {"S2wRobot.proto", "S2wStation.proto"};
    static const char program[] = "#!/bin/sh\necho a stand-in director\n";
    std::vector<char> header, world, source;
    S2wWebotsScene scene;
    char dir[PATH_MAX], path[PATH_MAX * 2], director[PATH_MAX], error[512];
    struct stat st;

    small_header(&header);
    read_ok(&header, &scene);
    s2w_webots_world(&scene, "/r/m.jsonl", NULL, &world);
    scratch_path(director, sizeof director, "director");
    write_text(director, program);
    scratch_path(dir, sizeof dir, "project");
    for (int twice = 0; twice < 2; twice++) {
        CHECK_MSG(s2w_webots_write_project(dir, &scene, "/r/m.jsonl", NULL, director, error,
                                           sizeof error) == 0, "%s", error);
        snprintf(path, sizeof path, "%s/controllers/s2w_director/s2w_director", dir);
        CHECK(file_holds(path, program, strlen(program)));
        CHECK(stat(path, &st) == 0 && (st.st_mode & 0111) == 0111);
        snprintf(path, sizeof path, "%s/worlds/match.wbt", dir);
        CHECK(file_holds(path, world.data(), world.size()));
        for (int k = 0; k < 2; k++) {
            snprintf(path, sizeof path, S2W_SOURCE_DIR "/webots/protos/%s", protos[k]);
            CHECK_MSG(s2w_read_file(path, &source, error, sizeof error) == 0, "%s", error);
            snprintf(path, sizeof path, "%s/protos/%s", dir, protos[k]);
            CHECK_MSG(file_holds(path, source.data(), source.size()), "%s", path);
            snprintf(path, sizeof path, "EXTERNPROTO \"../protos/%s\"", protos[k]);
            CHECK(contains(&world, path));
        }
    }

    /* No director to copy, and a file where a folder should be. */
    snprintf(path, sizeof path, "%s/none", dir);
    CHECK(s2w_webots_write_project(dir, &scene, "/r/m.jsonl", NULL, path, error,
                                   sizeof error) != 0);
    CHECK_MSG(strstr(error, "none") != NULL, "%s", error);
    scratch_path(dir, sizeof dir, "in-the-way");
    snprintf(path, sizeof path, "%s/worlds", dir);
    CHECK(mkdir(dir, 0700) == 0);
    write_text(path, "x");
    CHECK(s2w_webots_write_project(dir, &scene, "/r/m.jsonl", NULL, NULL, error,
                                   sizeof error) != 0);
    CHECK_MSG(strstr(error, "a file is in the way") != NULL, "%s", error);
}

/* A folder from someone else may hold links: the files they lead to must stay as they were. */
TEST(links_in_a_project_folder_are_replaced_not_followed) {
    static const char *const files[] = {"worlds/match.wbt", "protos/S2wRobot.proto",
                                        "protos/S2wStation.proto",
                                        "controllers/s2w_director/s2w_director"};
    std::vector<char> header;
    S2wWebotsScene scene;
    char dir[PATH_MAX], path[PATH_MAX * 2], director[PATH_MAX], mine[PATH_MAX], error[512];
    struct stat st;

    small_header(&header);
    read_ok(&header, &scene);
    scratch_path(director, sizeof director, "linked-director");
    write_text(director, "#!/bin/sh\n");
    scratch_path(mine, sizeof mine, "mine");
    write_text(mine, "mine");
    CHECK(chmod(mine, 0600) == 0);
    scratch_path(dir, sizeof dir, "linked-project");
    for (int twice = 0; twice < 2; twice++) {
        CHECK_MSG(s2w_webots_write_project(dir, &scene, "/r/m.jsonl", NULL, director, error,
                                           sizeof error) == 0, "%s", error);
        for (int k = 0; k < 4; k++) {
            snprintf(path, sizeof path, "%s/%s", dir, files[k]);
            CHECK_MSG(lstat(path, &st) == 0 && S_ISREG(st.st_mode), "%s is not a file", path);
            if (twice == 0)
                CHECK(unlink(path) == 0 && symlink(mine, path) == 0);
        }
    }
    CHECK(file_holds(mine, "mine", 4));
    CHECK(stat(mine, &st) == 0 && (st.st_mode & 0777) == 0600);
}

TEST(a_replay_is_read_from_its_first_line) {
    std::vector<char> header;
    S2wWebotsScene scene;
    char path[PATH_MAX], error[512], dir[64];

    small_header(&header);
    append(&header, "{\"round\":0,\"robots\":[]}\nnot even json\n");
    header.push_back('\0');
    scratch_path(path, sizeof path, "m.jsonl");
    write_text(path, header.data());
    CHECK_MSG(s2w_webots_read_replay(path, &scene, error, sizeof error) == 0, "%s", error);
    CHECK_EQ(scene.robot_count, 3);

    write_text(path, "{\"format\":\"s2w-replay\",\"version\":2}\n");
    CHECK(s2w_webots_read_replay(path, &scene, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, path) != NULL && strstr(error, "no maze") != NULL, "%s", error);
    scratch_path(path, sizeof path, "missing.jsonl");
    CHECK(s2w_webots_read_replay(path, &scene, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "cannot read") != NULL, "%s", error);

    s2w_webots_default_dir("results/a.jsonl", dir, sizeof dir);
    CHECK(strcmp(dir, "results/a-webots") == 0);
    s2w_webots_default_dir("match", dir, sizeof dir);
    CHECK(strcmp(dir, "match-webots") == 0);
    s2w_webots_default_dir("results/.jsonl", dir, sizeof dir);
    CHECK(strcmp(dir, "results/.jsonl-webots") == 0);
}

/* ---- playing a replay ---------------------------------------------------- */

/* One round line: each robot's row, in header_for()'s columns. */
static void round_line(const S2wWorld *w, std::vector<char> *out) {
    char buf[160];

    snprintf(buf, sizeof buf, "{\"round\":%u,\"robots\":[", w->round);
    append(out, buf);
    for (int i = 0; i < w->robot_count; i++) {
        const S2wRobot *r = &w->robot[i];

        snprintf(buf, sizeof buf, "%s[1,%d,%d,%d,%d,%d,%d,%d,%d,%lld,%lld]", i > 0 ? "," : "",
                 r->pose.x, r->pose.y, r->pose.dir, (int)r->motion, r->rounds_left,
                 r->target.x, r->target.y, r->target.dir, (long long)r->finished_round,
                 (long long)r->energy.battery);
        append(out, buf);
    }
    append(out, "],\"world\":\"0\"}\n");
}

/*
 * A replay of two explorers racing in the simulator (no emulator): the
 * header, then each robot's state at the end of every round, as replays
 * record it.
 */
static void simulated_replay(uint64_t seed, S2wWorldConfig *c, std::vector<char> *text) {
    S2wExplorer agent[2];
    S2wPose starts[2];
    S2wWorld w;
    char error[512];

    s2w_world_config_init(c);
    c->robot_count = 2;
    c->maze.seed = seed;
    c->maze.width = 7;
    c->maze.height = 6;
    c->maze.loop_percent = 20;
    CHECK_MSG(s2w_world_init(&w, c, error, sizeof error) == 0, "%s", error);
    for (int i = 0; i < 2; i++) {
        s2w_explorer_init(&agent[i], c->cell_mm, S2W_MAZE_MAX_SIDE, 8 + 16 * i);
        starts[i] = w.robot[i].pose;
    }
    header_for(&w.maze, c->cell_mm, starts, 2, text);
    round_line(&w, text);
    while (!s2w_world_over(&w) && w.round < 600) {
        S2wAction actions[2];

        for (int i = 0; i < 2; i++) {
            S2wObservation o;

            actions[i] = S2W_STOP;
            if (!s2w_world_racing(&w, i) || !s2w_world_has_power(&w, i))
                continue;
            s2w_world_observe(&w, i, &o);
            actions[i] = s2w_explorer_act(&agent[i], &o);
        }
        s2w_world_step(&w, actions, NULL);
        round_line(&w, text);
    }
}

/* The shorter way from heading a to heading b, in quarter turns. */
static double turn_between(double a, double b) {
    return fmod(fmod(b - a + 2, 4) + 4, 4) - 2;
}

TEST(robots_glide_between_the_cells_the_simulator_put_them_in) {
    int moves = 0, turns = 0;

    for (uint64_t seed = 1; seed <= 6; seed++) {
        std::vector<char> text;
        S2wWebotsReplay replay;
        S2wWorldConfig c;
        char error[512];

        simulated_replay(seed, &c, &text);
        CHECK_MSG(s2w_webots_parse(text.data(), text.size(), &replay, error, sizeof error) == 0,
                  "%s", error);
        CHECK(replay.rounds > 10 && !replay.ended && replay.full_battery == 1000);
        for (int i = 0; i < 2; i++)
            for (int k = 0; k < replay.rounds; k++) {
                const S2wWebotsRow *row = s2w_webots_row(&replay, k, i);
                double here[3], before[3], half[3], step, turn;

                s2w_webots_pose_at(&replay, i, k, here);
                /* At rest, exactly on its cell and heading. */
                if (row->motion == S2W_IDLE)
                    CHECK_MSG(here[0] == row->x && here[1] == row->y && here[2] == row->dir,
                              "seed %d robot %d round %d", (int)seed, i, k);
                if (k == 0)
                    continue;
                /* A round moves it 1/move_rounds of a cell, or turns it 1/turn_rounds. */
                s2w_webots_pose_at(&replay, i, k - 1, before);
                step = fabs(here[0] - before[0]) + fabs(here[1] - before[1]);
                turn = fabs(turn_between(before[2], here[2]));
                CHECK_MSG((step < 1e-12 || fabs(step - 1.0 / c.move_rounds) < 1e-12) &&
                          (turn < 1e-12 || fabs(turn - 1.0 / c.turn_rounds) < 1e-12) &&
                          (step < 1e-12 || turn < 1e-12),
                          "seed %d robot %d round %d: step %g turn %g", (int)seed, i, k, step,
                          turn);
                moves += step > 0;
                turns += turn > 0;
                /* Half way through a round, half way between its two ends. */
                s2w_webots_pose_at(&replay, i, k - 0.5, half);
                CHECK(fabs(half[0] - (before[0] + here[0]) / 2) < 1e-12);
                CHECK(fabs(half[1] - (before[1] + here[1]) / 2) < 1e-12);
                CHECK(fabs(turn_between(before[2], half[2]) - turn_between(before[2], here[2]) / 2)
                      < 1e-12);
            }
    }
    CHECK(moves > 100 && turns > 20);
}

TEST(times_outside_the_match_show_its_first_and_last_rounds) {
    std::vector<char> text;
    S2wWebotsReplay replay;
    S2wWorldConfig c;
    double pose[3], want[3];
    char error[512];

    simulated_replay(3, &c, &text);
    CHECK_MSG(s2w_webots_parse(text.data(), text.size(), &replay, error, sizeof error) == 0,
              "%s", error);
    s2w_webots_pose_at(&replay, 1, -5, pose);
    s2w_webots_pose_at(&replay, 1, 0, want);
    CHECK(memcmp(pose, want, sizeof pose) == 0);
    s2w_webots_pose_at(&replay, 1, 1e12, pose);
    s2w_webots_pose_at(&replay, 1, replay.rounds - 1, want);
    CHECK(memcmp(pose, want, sizeof pose) == 0);
}

TEST(a_replay_plays_up_to_its_first_broken_line) {
    static const char end[] = "{\"end\":true,\"rounds\":2,\"winner\":1,\"reason\":"
                              "\"arrived first\",\"path_left\":[4,0,7]}\n";
    static const char *const rounds[] = {
        "{\"round\":0,\"robots\":[[1,0,0,1,0,0,0,0,1,-1,1000],[1,2,2,3,0,0,2,2,3,-1,1000],"
        "[1,1,2,0,0,0,1,2,0,-1,1000]]}\n",
        "{\"round\":1,\"robots\":[[1,0,0,1,1,3,1,0,1,-1,900],[1,2,2,3,2,1,2,2,2,-1,950],"
        "[1,1,2,0,0,0,1,2,0,-1,1000]]}\n",
        "{\"round\":2,\"robots\":[[1,0,0,1,1,2,1,0,1,-1,900],[1,2,2,2,0,0,2,2,2,2,950],"
        "[1,1,2,0,0,0,1,2,0,-1,1000]]}\n",
    };
    /* Lines a replay may break off at: cut short, out of order, or a robot off the maze. */
    static const char *const breaks[] = {
        "{\"round\":2,\"robots\":[[1,0,0,1,1,2,1,0",
        "{\"round\":3,\"robots\":[[1,0,0,1,0,0,0,0,1,-1,900],[1,2,2,2,0,0,2,2,2,2,950],"
        "[1,1,2,0,0,0,1,2,0,-1,1000]]}\n",
        "{\"round\":2,\"robots\":[[1,0,3,1,0,0,0,0,1,-1,900],[1,2,2,2,0,0,2,2,2,2,950],"
        "[1,1,2,0,0,0,1,2,0,-1,1000]]}\n",
        "{\"round\":2,\"robots\":[[1,0,0,1,0,0,0,0,1,-1,900],[1,2,2,2,0,0,2,2,2,2,950]]}\n",
    };
    std::vector<char> header, text;
    S2wWebotsReplay replay;
    char error[512];

    small_header(&header);

    /* Whole: three rounds and the end line. */
    text = header;
    for (int k = 0; k < 3; k++)
        append(&text, rounds[k]);
    append(&text, end);
    CHECK_MSG(s2w_webots_parse(text.data(), text.size(), &replay, error, sizeof error) == 0,
              "%s", error);
    CHECK(replay.rounds == 3 && replay.ended && replay.winner == 1);
    CHECK(strcmp(replay.reason, "arrived first") == 0);
    CHECK(replay.path_left[0] == 4 && replay.path_left[1] == 0 && replay.path_left[2] == 7);
    CHECK(s2w_webots_row(&replay, 2, 1)->finished == 2 &&
          s2w_webots_row(&replay, 1, 0)->battery == 900);
    {
        double pose[3];

        /* Robot 0 started a four-round move east; robot 1 a two-round left turn. */
        s2w_webots_pose_at(&replay, 0, 2, pose);
        CHECK(pose[0] == 0.5 && pose[1] == 0 && pose[2] == 1);
        s2w_webots_pose_at(&replay, 1, 1, pose);
        CHECK(pose[2] == 2.5);
        s2w_webots_pose_at(&replay, 1, 2, pose);
        CHECK(pose[2] == 2);
    }

    /* Cut short in the middle of a line, out of order, or with a robot off the maze. */
    for (size_t b = 0; b < sizeof breaks / sizeof breaks[0]; b++) {
        text = header;
        append(&text, rounds[0]);
        append(&text, rounds[1]);
        append(&text, breaks[b]);
        append(&text, rounds[2]);
        append(&text, end);
        CHECK_MSG(s2w_webots_parse(text.data(), text.size(), &replay, error, sizeof error) == 0,
                  "%s", error);
        CHECK_MSG(replay.rounds == 2 && !replay.ended && replay.path_left[2] == -1,
                  "break %d: %d rounds", (int)b, replay.rounds);
    }

    /* Nothing to play, or no motion columns. */
    CHECK(s2w_webots_parse(header.data(), header.size(), &replay, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "no rounds") != NULL, "%s", error);
    edited(&header, "\"rounds_left\",", "", &text);
    append(&text, rounds[0]);
    CHECK(s2w_webots_parse(text.data(), text.size(), &replay, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "\"rounds_left\" column") != NULL, "%s", error);
}

/* Whether two replays hold the same rounds, rows, track and ending. */
static bool same_replay(const S2wWebotsReplay *a, const S2wWebotsReplay *b) {
    size_t rows = (size_t)a->rounds * a->scene.robot_count;

    return a->rounds == b->rounds && a->rows.size() == rows && b->rows.size() == rows &&
           memcmp(a->rows.data(), b->rows.data(), rows * sizeof(S2wWebotsRow)) == 0 &&
           a->track == b->track && a->ended == b->ended && a->winner == b->winner &&
           strcmp(a->reason, b->reason) == 0 &&
           memcmp(a->path_left, b->path_left, sizeof a->path_left) == 0;
}

TEST(a_replay_read_as_it_is_written_is_the_one_read_whole) {
    static const size_t pieces[] = {1, 7, 50, 333, 2, 13, 90};
    std::vector<char> text, pending;
    S2wWebotsReplay whole, growing;
    S2wWorldConfig c;
    const char *header_end;
    size_t at, header;
    char error[512];
    int lines = 0, cut = 0;

    simulated_replay(4, &c, &text);
    append(&text, "{\"end\":true,\"rounds\":0,\"winner\":-1,\"reason\":\"out of rounds\","
                  "\"path_left\":[3,5]}\n");
    CHECK_MSG(s2w_webots_parse(text.data(), text.size(), &whole, error, sizeof error) == 0,
              "%s", error);
    CHECK(whole.ended && whole.closed && whole.rounds > 50);

    header_end = (const char *)memchr(text.data(), '\n', text.size());
    header = (size_t)(header_end - text.data());
    CHECK_MSG(s2w_webots_begin(text.data(), header, &growing, error, sizeof error) == 0, "%s",
              error);
    CHECK(growing.rounds == 0 && !growing.closed);

    /* Given in pieces that mostly end in the middle of a line, it holds just the whole lines. */
    at = header + 1;
    for (int k = 0; at < text.size(); k++) {
        size_t n = pieces[k % (sizeof pieces / sizeof pieces[0])], used;

        n = n < text.size() - at ? n : text.size() - at;
        pending.insert(pending.end(), text.begin() + (ptrdiff_t)at,
                       text.begin() + (ptrdiff_t)(at + n));
        for (size_t i = at; i < at + n; i++)
            lines += text[i] == '\n';
        at += n;
        cut += text[at - 1] != '\n';
        used = s2w_webots_add(&growing, pending.data(), pending.size(), false);
        pending.erase(pending.begin(), pending.begin() + (ptrdiff_t)used);
        CHECK_MSG(growing.rounds == (lines < whole.rounds ? lines : whole.rounds),
                  "%d rounds after %d whole lines", growing.rounds, lines);
        CHECK(growing.closed == (lines > whole.rounds));
        CHECK(pending.empty() == (text[at - 1] == '\n'));
    }
    CHECK(cut > 100);
    CHECK(same_replay(&growing, &whole));

    /* A last line without its '\n' is read only once the file is finished. */
    CHECK(s2w_webots_begin(text.data(), header, &growing, error, sizeof error) == 0);
    at = s2w_webots_add(&growing, header_end + 1, text.size() - header - 2, false);
    CHECK(at < text.size() - header - 2 && !growing.ended && !growing.closed);
    CHECK(s2w_webots_add(&growing, header_end + 1 + at, text.size() - header - 2 - at, true) ==
          text.size() - header - 2 - at);
    CHECK(same_replay(&growing, &whole));
}

/* Writes `text` to the end of `f` and flushes it, as s2w --match does each line. */
static void write_now(FILE *f, const char *text) {
    CHECK(fputs(text, f) >= 0 && fflush(f) == 0);
}

TEST(a_followed_file_gives_its_lines_once_they_are_whole) {
    static const char round0[] =
        "{\"round\":0,\"robots\":[[1,0,0,1,0,0,0,0,1,-1,1000],[1,2,2,3,0,0,2,2,3,-1,1000],"
        "[1,1,2,0,0,0,1,2,0,-1,1000]]}\n";
    static const char round1[] =
        "{\"round\":1,\"robots\":[[1,0,0,1,1,3,1,0,1,-1,900],[1,2,2,3,2,1,2,2,2,-1,950],"
        "[1,1,2,0,0,0,1,2,0,-1,1000]]}\n";
    static const char end[] = "{\"end\":true,\"rounds\":2,\"winner\":1,\"reason\":\"arrived\"}\n";
    std::vector<char> header, part;
    S2wWebotsReplay replay;
    S2wWebotsTail tail;
    char path[PATH_MAX], error[512];
    size_t half;
    FILE *f;

    small_header(&header);
    header.push_back('\0');
    scratch_path(path, sizeof path, "followed.jsonl");
    CHECK(!s2w_webots_header_written(path));
    CHECK(s2w_webots_tail_open(path, &tail, error, sizeof error) != 0);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_MSG(s2w_webots_tail_open(path, &tail, error, sizeof error) == 0, "%s", error);
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == 0 && !tail.begun);

    /* The header, in two writes: begun once its line is whole. */
    half = strlen(header.data()) / 2;
    part.assign(header.begin(), header.begin() + (ptrdiff_t)half);
    part.push_back('\0');
    write_now(f, part.data());
    CHECK(!s2w_webots_header_written(path));
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == 0 && !tail.begun);
    write_now(f, header.data() + half);
    CHECK(s2w_webots_header_written(path));
    CHECK_MSG(s2w_webots_tail(&tail, &replay, error, sizeof error) == 1, "%s", error);
    CHECK(tail.begun && replay.rounds == 0 && replay.scene.robot_count == 3);

    /* A round line, cut in two, then the next and the end line together. */
    write_now(f, "{\"round\":0,\"robots\":[[1,0,0,1");
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == 0 && replay.rounds == 0);
    write_now(f, round0 + strlen("{\"round\":0,\"robots\":[[1,0,0,1"));
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == 1 && replay.rounds == 1);
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == 0);
    write_now(f, round1);
    write_now(f, end);
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == 1);
    CHECK(replay.rounds == 2 && replay.ended && replay.closed && replay.winner == 1);
    CHECK(s2w_webots_row(&replay, 1, 0)->battery == 900);

    /* Once it has ended, nothing more is read; a new match recorded over it is refused. */
    write_now(f, round1);
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == 0 && replay.rounds == 2);
    CHECK(fclose(f) == 0);
    write_text(path, "{\"format\":");
    CHECK(s2w_webots_tail(&tail, &replay, error, sizeof error) == -1);
    CHECK_MSG(strstr(error, "got shorter") != NULL, "%s", error);
    s2w_webots_tail_close(&tail);
    CHECK(tail.fd == -1);
}

TEST(the_director_places_robots_where_the_world_file_does) {
    std::vector<char> text, world;
    S2wWebotsReplay replay;
    char error[512], def[32];

    small_header(&text);
    append(&text, "{\"round\":0,\"robots\":[[1,0,0,1,0,0,0,0,1,-1,1000],"
                  "[1,2,2,3,0,0,2,2,3,-1,1000],[1,1,2,0,0,0,1,2,0,-1,1000]]}\n");
    CHECK_MSG(s2w_webots_parse(text.data(), text.size(), &replay, error, sizeof error) == 0,
              "%s", error);
    s2w_webots_world(&replay.scene, "/r/m.jsonl", NULL, &world);
    for (int i = 0; i < replay.scene.robot_count; i++) {
        double cells[3], placed[3];

        s2w_webots_pose_at(&replay, i, 0, cells);
        s2w_webots_world_pose(&replay.scene, cells, placed);
        snprintf(def, sizeof def, "DEF ROBOT%d ", i);
        CHECK(fabs(number_in(&world, def, "translation", 0) - placed[0]) < 1e-9);
        CHECK(fabs(number_in(&world, def, "translation", 1) - placed[1]) < 1e-9);
        CHECK(fabs(remainder(number_in(&world, def, "rotation", 3) - placed[2], 4 * QUARTER_TURN))
              < 1e-8);
    }
}

/* ---- markers ------------------------------------------------------------- */

/* One robot at the end of a round, for marker_line(): idle in a cell, and the rest. */
typedef struct MarkRow {
    int x, y, dir;
    int ability, result, jam_from, jam_until, disrupted_until, slowed_until;
    int hack_round, hack_found, hack_ahead, hack_right;
    int seen, front, right, back, left, radar;
} MarkRow;

/*
 * small_header() with every column the markers read, rays reaching 1,000 mm
 * and a speaker reaching 500 mm: 2.5 of its 200 mm cells.
 */
static void marker_header(std::vector<char> *out) {
    std::vector<char> small, ruled;

    small_header(&small);
    edited(&small, "\"battery\":1000},",
           "\"battery\":1000,\"distance_range_mm\":1000},\"abilities\":[{\"name\":\"speaker\","
           "\"range_mm\":500},{\"name\":\"jammer\",\"range_mm\":0}],", &ruled);
    edited(&ruled, "\"battery\"]}",
           "\"battery\",\"ability\",\"ability_result\",\"jam_from\",\"jam_until\","
           "\"disrupted_until\",\"slowed_until\",\"hack_round\",\"hack_found\",\"hack_ahead\","
           "\"hack_right\",\"seen\",\"front\",\"right\",\"back\",\"left\",\"radar\"]}", out);
}

/* Round k's line, in marker_header()'s columns. */
static void marker_line(int k, const MarkRow *rows, int count, std::vector<char> *out) {
    char buf[320];

    snprintf(buf, sizeof buf, "{\"round\":%d,\"robots\":[", k);
    append(out, buf);
    for (int i = 0; i < count; i++) {
        const MarkRow *w = &rows[i];

        snprintf(buf, sizeof buf, "%s[1,%d,%d,%d,0,0,%d,%d,%d,-1,1000,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
                 "%d,%d,%d,%d,%d,%d,%d]", i > 0 ? "," : "", w->x, w->y, w->dir, w->x, w->y,
                 w->dir, w->ability, w->result, w->jam_from, w->jam_until, w->disrupted_until,
                 w->slowed_until, w->hack_round, w->hack_found, w->hack_ahead, w->hack_right,
                 w->seen, w->front, w->right, w->back, w->left, w->radar);
        append(out, buf);
    }
    append(out, "]}\n");
}

/* A replay of the three robots of small_header(), standing still, using `used` in round 1. */
static void marker_replay(const MarkRow used[3], const MarkRow later[3], int rounds,
                          S2wWebotsReplay *replay) {
    MarkRow still[3];
    std::vector<char> text;
    char error[512];

    marker_header(&text);
    for (int i = 0; i < 3; i++) {
        memset(&still[i], 0, sizeof still[i]);
        still[i].x = used[i].x;
        still[i].y = used[i].y;
        still[i].dir = used[i].dir;
    }
    marker_line(0, still, 3, &text);
    marker_line(1, used, 3, &text);
    for (int k = 2; k < rounds; k++)
        marker_line(k, later, 3, &text);
    CHECK_MSG(s2w_webots_parse(text.data(), text.size(), replay, error, sizeof error) == 0, "%s",
              error);
    CHECK_EQ(replay->rounds, rounds);
}

static bool near(double a, double b) {
    return fabs(a - b) < 1e-9;
}

/* Which markers of robot i are shown, as a bit per marker. */
static uint64_t shown_set(const S2wWebotsMarker markers[S2W_MAX_ROBOTS][S2W_MARKERS], int i) {
    uint64_t bits = 0;

    for (int m = 0; m < S2W_MARKERS; m++)
        if (markers[i][m].shown)
            bits |= (uint64_t)1 << m;
    return bits;
}

/* Bits first .. first + count - 1. */
static uint64_t span(int first, int count) {
    return (((uint64_t)1 << count) - 1) << first;
}

TEST(abilities_show_the_markers_the_viewer_draws) {
    /* Robot 0 sounds its speaker, 1 swings its hammer west, 2 locates robot 0. */
    static const MarkRow used[3] = {
        {0, 0, S2W_EAST, S2W_SPEAKER, S2W_RESULT_OK, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {2, 2, S2W_WEST, S2W_HAMMER, S2W_RESULT_OK, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, 2, S2W_NORTH, S2W_HACKER, S2W_RESULT_OK, 0, 0, 0, 0, 1, 1, 2, -1, 0, 0, 0, 0, 0, 0},
    };
    /* Then 0 jams to round 4, 1 is slowed and 2 scrambled to round 3. */
    static const MarkRow later[3] = {
        {0, 0, S2W_EAST, -1, 0, 2, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {2, 2, S2W_WEST, -1, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, 2, S2W_NORTH, -1, 0, 0, 0, 3, 0, 1, 1, 2, -1, 0, 0, 0, 0, 0, 0},
    };
    static S2wWebotsMarker mk[S2W_MAX_ROBOTS][S2W_MARKERS];
    S2wWebotsReplay replay;
    const S2wWebotsMarker *m;
    double hx = 2 - 0.55, len = 0.2 + 0.15 * 0.5;

    marker_replay(used, later, 6, &replay);
    CHECK(replay.speaker_range_mm == 500 && replay.distance_range_mm == 1000);

    /* Round 0, the boot: nothing. */
    s2w_webots_markers(&replay, 0, 0.5, true, mk);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(shown_set(mk, i), 0);

    /* Half way through round 1. */
    s2w_webots_markers(&replay, 0.5, 0.5, false, mk);
    CHECK_EQ(shown_set(mk, 0), span(S2W_MARKER_SPEAKER, 2));
    m = &mk[0][S2W_MARKER_SPEAKER];
    /* The reach spreads quickly: 1 - (1 - 0.8)^2 of 2.5 cells. */
    CHECK(near(m->x, 0) && near(m->y, 0) && near(m->size, 2.5 * 0.96) && near(m->opacity, 0.14));
    CHECK(near(mk[0][S2W_MARKER_SPEAKER_RIM].size, 2.4) &&
          near(mk[0][S2W_MARKER_SPEAKER_RIM].opacity, 1));
    CHECK_EQ(shown_set(mk, 1), span(S2W_MARKER_HAMMER, 8));
    for (int j = 0; j < 8; j++) {
        m = &mk[1][S2W_MARKER_HAMMER + j];
        /* Spokes round the cell ahead, from 0.1 to `len` cells out. */
        CHECK(near(hypot(m->x - hx, m->y - 2), (0.1 + len) / 2) && near(m->size, len - 0.1));
        CHECK(near(fmod(m->angle + 4, 4), fmod(1 + j * 0.5, 4)));
    }
    CHECK_EQ(shown_set(mk, 2), span(S2W_MARKER_HACK_LINE, 5));
    m = &mk[2][S2W_MARKER_HACK_LINE];
    /* From robot 2 to robot 0's cell: two ahead (north), one to its left. */
    CHECK(near(m->x, 0.5) && near(m->y, 1) && near(m->size, sqrt(5.0)) && near(m->opacity, 1));
    for (int j = 0; j < 4; j++) {
        m = &mk[2][S2W_MARKER_HACK_BOX + j];
        CHECK(near(m->size, 0.72) && near(fabs(m->x) + fabs(m->y), 0.36));
    }

    /* At the end of round 1: the speaker's full reach, its rim and the hack line fading. */
    s2w_webots_markers(&replay, 1, 0.5, false, mk);
    CHECK(near(mk[0][S2W_MARKER_SPEAKER].size, 2.5) &&
          near(mk[0][S2W_MARKER_SPEAKER_RIM].opacity, 0.5));
    CHECK(near(mk[2][S2W_MARKER_HACK_LINE].opacity, 0.5));

    /* Round 2: jamming, slowed and scrambled; robot 2's old hack is not shown again. */
    s2w_webots_markers(&replay, 2, 0.25, false, mk);
    CHECK_EQ(shown_set(mk, 0), span(S2W_MARKER_JAM, 3));
    for (int j = 0; j < 3; j++) {
        double f = (j + 0.25) / 3;

        m = &mk[0][S2W_MARKER_JAM + j];
        CHECK(near(m->size, 0.36 + f * 1.1) && near(m->opacity, 1 - 0.85 * f));
    }
    CHECK_EQ(shown_set(mk, 1), span(S2W_MARKER_SLOWED, 1));
    CHECK(near(mk[1][S2W_MARKER_SLOWED].size, 0.36));
    CHECK_EQ(shown_set(mk, 2), span(S2W_MARKER_SCRAMBLED, 14));
    for (int j = 0; j < 14; j++) {
        double d;

        m = &mk[2][S2W_MARKER_SCRAMBLED + j];
        d = hypot(m->x - 1, m->y - 2);
        CHECK_MSG(d >= 0.34 - 1e-9 && d <= 0.59 + 1e-9, "dot %d is %g cells out", j, d);
    }

    /* Round 4: still jamming; round 5: over. */
    s2w_webots_markers(&replay, 4, 0.5, false, mk);
    CHECK_EQ(shown_set(mk, 0), span(S2W_MARKER_JAM, 3));
    CHECK_EQ(shown_set(mk, 1) | shown_set(mk, 2), 0);
    s2w_webots_markers(&replay, 5, 0.5, false, mk);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(shown_set(mk, i), 0);
}

TEST(readings_show_rays_and_the_radar_only_when_asked_for) {
    /* Robot 0, facing east: a wall 150 mm ahead, nothing to its right, 300 mm to the station. */
    static const MarkRow used[3] = {
        {0, 0, S2W_EAST, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 150, -1, 90, 60, 300},
        {2, 2, S2W_WEST, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, 2, S2W_NORTH, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    };
    /* In cells: the ray's direction, its length and whether it hit. */
    static const struct { int dir; double length; bool hit; } rays[4] = {
        {S2W_EAST, 0.75, true}, {S2W_SOUTH, 5, false}, {S2W_WEST, 0.45, true},
        {S2W_NORTH, 0.3, true}};
    static S2wWebotsMarker mk[S2W_MAX_ROBOTS][S2W_MARKERS];
    S2wWebotsReplay replay;

    marker_replay(used, used, 2, &replay);
    s2w_webots_markers(&replay, 1, 0.5, false, mk);
    CHECK_EQ(shown_set(mk, 0), 0);
    s2w_webots_markers(&replay, 1, 0.5, true, mk);
    CHECK_EQ(shown_set(mk, 0), span(S2W_MARKER_RAY, 5) | span(S2W_MARKER_RAY_END + 2, 3));
    CHECK_EQ(shown_set(mk, 1) | shown_set(mk, 2), 0);
    for (int j = 0; j < 4; j++) {
        const S2wWebotsMarker *ray = &mk[0][S2W_MARKER_RAY + j];
        const S2wWebotsMarker *end = &mk[0][S2W_MARKER_RAY_END + j];
        double ex = (rays[j].dir == S2W_EAST) - (rays[j].dir == S2W_WEST);
        double ey = (rays[j].dir == S2W_SOUTH) - (rays[j].dir == S2W_NORTH);

        CHECK_MSG(near(ray->size, rays[j].length) && near(ray->x, ex * rays[j].length / 2) &&
                  near(ray->y, ey * rays[j].length / 2) &&
                  near(fmod(ray->angle + 4, 4), rays[j].dir) &&
                  near(ray->opacity, rays[j].hit ? 1 : 0.35), "ray %d", j);
        if (rays[j].hit)
            /* A bar across the end, square to the ray. */
            CHECK_MSG(near(end->x, ex * rays[j].length) && near(end->y, ey * rays[j].length) &&
                      near(fmod(end->angle - ray->angle + 5, 2), 0) && near(end->size, 0.16),
                      "ray %d's end", j);
    }
    CHECK(near(mk[0][S2W_MARKER_RADAR].size, 1.5));
}

TEST(robots_sharing_the_station_are_spread_round_it) {
    std::vector<char> text;
    S2wWebotsReplay replay;
    double at[S2W_MAX_ROBOTS][3];
    char error[512];

    /* The station is in the middle cell, (1, 1). Round 1: two robots in it; round 2: three. */
    small_header(&text);
    append(&text, "{\"round\":0,\"robots\":[[1,0,0,1,0,0,0,0,1,-1,1000],"
                  "[1,1,1,3,0,0,1,1,3,-1,1000],[1,1,2,0,0,0,1,2,0,-1,1000]]}\n");
    append(&text, "{\"round\":1,\"robots\":[[1,1,1,1,0,0,1,1,1,1,1000],"
                  "[1,1,1,3,0,0,1,1,3,0,1000],[1,1,2,0,0,0,1,2,0,-1,1000]]}\n");
    append(&text, "{\"round\":2,\"robots\":[[1,1,1,1,0,0,1,1,1,1,1000],"
                  "[1,1,1,3,0,0,1,1,3,0,1000],[1,1,1,0,0,0,1,1,0,2,1000]]}\n");
    CHECK_MSG(s2w_webots_parse(text.data(), text.size(), &replay, error, sizeof error) == 0,
              "%s", error);
    s2w_webots_poses_at(&replay, 0, at);
    CHECK(at[1][0] == 1 && at[1][1] == 1 && at[1][2] == 3);
    s2w_webots_poses_at(&replay, 1, at);
    CHECK(near(at[0][0], 0.82) && near(at[0][1], 1) && near(at[1][0], 1.18) && near(at[1][1], 1));
    CHECK(at[0][2] == 1 && at[1][2] == 3 && at[2][0] == 1 && at[2][1] == 2);
    s2w_webots_poses_at(&replay, 2, at);
    for (int i = 0; i < 3; i++)
        CHECK_MSG(near(hypot(at[i][0] - 1, at[i][1] - 1), 0.3), "robot %d", i);
    CHECK(near(at[0][0], 0.7) && near(at[0][1], 1));
}

TEST(markers_are_hidden_in_the_world_until_the_director_shows_them) {
    std::vector<char> header, world;
    S2wWebotsScene scene;
    char needle[96];

    small_header(&header);
    read_ok(&header, &scene);
    s2w_webots_world(&scene, "/r/m.jsonl", NULL, &world);
    CHECK(contains(&world, "DEF MARKERS Group {"));
    for (int i = 0; i < 3; i++)
        for (int m = 0; m < S2W_MARKERS; m++) {
            int shape = s2w_webots_marker_shape(m);

            CHECK(shape == (m == S2W_MARKER_SPEAKER ||
                            (m >= S2W_MARKER_SCRAMBLED && m < S2W_MARKER_SLOWED) ? S2W_MARKER_DISC
                            : m <= S2W_MARKER_JAM + 2 || m == S2W_MARKER_SLOWED ||
                              m == S2W_MARKER_RADAR ? S2W_MARKER_RING : S2W_MARKER_BAR));
            CHECK(s2w_webots_marker_height(m) > 0 && s2w_webots_marker_height(m) < 0.25);
            snprintf(needle, sizeof needle, "DEF LOOK%d_%d PBRAppearance", i, m);
            CHECK_MSG(contains(&world, needle), "%s", needle);
            snprintf(needle, sizeof needle, "DEF BAND%d_%d Cylinder", i, m);
            CHECK(contains(&world, needle) == (shape == S2W_MARKER_RING));
            snprintf(needle, sizeof needle, "USE BAND%d_%d }", i, m);
            CHECK(contains(&world, needle) == (shape == S2W_MARKER_RING));
        }
    snprintf(needle, sizeof needle, "DEF LOOK3_0 ");
    CHECK(!contains(&world, needle));
    /* Every one starts hidden. */
    {
        size_t looks = 0, hidden = 0;
        const char *text;

        world.push_back('\0');
        for (text = world.data(); (text = strstr(text, " PBRAppearance { baseColor ")) != NULL;
             text++)
            looks++;
        for (text = world.data(); (text = strstr(text, " transparency 1 }")) != NULL; text++)
            hidden++;
        CHECK_EQ(hidden, 3 * S2W_MARKERS);
        CHECK(looks >= hidden);
    }
}

static const TestCase tests[] = {
    TEST_ENTRY(merged_walls_cover_exactly_the_maze_walls),
    TEST_ENTRY(robots_and_the_station_stand_where_the_replay_says),
    TEST_ENTRY(robot_colours_are_the_viewers),
    TEST_ENTRY(the_director_is_given_the_replay_path),
    TEST_ENTRY(headers_no_match_could_write_are_refused),
    TEST_ENTRY(a_project_folder_holds_the_world_its_protos_and_the_director),
    TEST_ENTRY(links_in_a_project_folder_are_replaced_not_followed),
    TEST_ENTRY(a_replay_is_read_from_its_first_line),
    TEST_ENTRY(robots_glide_between_the_cells_the_simulator_put_them_in),
    TEST_ENTRY(times_outside_the_match_show_its_first_and_last_rounds),
    TEST_ENTRY(a_replay_plays_up_to_its_first_broken_line),
    TEST_ENTRY(a_replay_read_as_it_is_written_is_the_one_read_whole),
    TEST_ENTRY(a_followed_file_gives_its_lines_once_they_are_whole),
    TEST_ENTRY(the_director_places_robots_where_the_world_file_does),
    TEST_ENTRY(abilities_show_the_markers_the_viewer_draws),
    TEST_ENTRY(readings_show_rays_and_the_radar_only_when_asked_for),
    TEST_ENTRY(robots_sharing_the_station_are_spread_round_it),
    TEST_ENTRY(markers_are_hidden_in_the_world_until_the_director_shows_them),
};

int main(int argc, char **argv) {
    return test_main(argc, argv, tests, (int)(sizeof tests / sizeof tests[0]));
}
