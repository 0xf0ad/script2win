#include "s2w/match/webots.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "s2w/match/json.h"

/* webots/protos/, compiled in by competition/embed.cmake. */
extern const unsigned char s2w_webots_robot_proto[];
extern const size_t s2w_webots_robot_proto_size;
extern const unsigned char s2w_webots_station_proto[];
extern const size_t s2w_webots_station_proto_size;

static_assert(S2W_MAX_ROBOTS == 8, "one colour per slot");

/* The viewer's robot colours in its light look (viewer/viewer.html), and the text on each. */
static const uint32_t colours[8] = {0x00809c, 0xe07800, 0x8247b4, 0x4ab24d,
                                    0xb52f4e, 0x7e8bff, 0x567506, 0xd76ac0};
static const uint32_t marks[8] = {0x000000, 0x000000, 0xffffff, 0x000000,
                                  0xffffff, 0x000000, 0xffffff, 0x000000};

/* A heading's rotation about Z, in radians: (1 - d) quarter turns. */
static const char *const headings[4] = {"1.570796327", "0", "-1.570796327", "3.141592654"};

static int fail(char *error, size_t error_size, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

static int fail(char *error, size_t error_size, const char *format, ...) {
    va_list args;

    va_start(args, format);
    vsnprintf(error, error_size, format, args);
    va_end(args);
    return -1;
}

/* ---- reading the header ------------------------------------------------- */

/* Member `key` of `object` as a whole number from lo to hi. */
static bool int_in(S2wJsonSpan object, const char *key, int64_t lo, int64_t hi, int *out) {
    int64_t value;

    if (!s2w_json_get_int(s2w_json_member(object, key), &value) || value < lo || value > hi)
        return false;
    *out = (int)value;
    return true;
}

/* An array of `count` whole numbers, each from lo[k] to hi[k]. */
static bool ints_in(S2wJsonSpan array, int count, const int *lo, const int *hi, int *out) {
    S2wJsonSpan item[4];
    int64_t value;

    if (count > 4 || s2w_json_elements(array, item, 4) != count)
        return false;
    for (int k = 0; k < count; k++) {
        if (!s2w_json_get_int(item[k], &value) || value < lo[k] || value > hi[k])
            return false;
        out[k] = (int)value;
    }
    return true;
}

static bool wall_at(const S2wWebotsScene *s, int x, int y, int dir) {
    return (s->walls[(size_t)y * s->width + x] >> dir) & 1;
}

/*
 * Checks that the walls could have come from a maze: closed all round, and
 * every inner wall seen from both of its cells.
 */
static int check_walls(const S2wWebotsScene *s, char *error, size_t error_size) {
    for (int y = 0; y < s->height; y++)
        for (int x = 0; x < s->width; x++) {
            if ((y == 0 && !wall_at(s, x, y, S2W_NORTH)) ||
                (x == s->width - 1 && !wall_at(s, x, y, S2W_EAST)) ||
                (y == s->height - 1 && !wall_at(s, x, y, S2W_SOUTH)) ||
                (x == 0 && !wall_at(s, x, y, S2W_WEST)))
                return fail(error, error_size, "cell (%d, %d) is open to the outside of the maze",
                            x, y);
            if (x > 0 && wall_at(s, x, y, S2W_WEST) != wall_at(s, x - 1, y, S2W_EAST))
                return fail(error, error_size, "cells (%d, %d) and (%d, %d) disagree about the "
                            "wall between them", x - 1, y, x, y);
            if (y > 0 && wall_at(s, x, y, S2W_NORTH) != wall_at(s, x, y - 1, S2W_SOUTH))
                return fail(error, error_size, "cells (%d, %d) and (%d, %d) disagree about the "
                            "wall between them", x, y - 1, x, y);
        }
    return 0;
}

/* The maze: its size, station and walls. */
static int read_maze(S2wJsonSpan maze, S2wWebotsScene *s, char *error, size_t error_size) {
    std::vector<char> walls;
    int lo[2] = {0, 0}, hi[2], at[2];

    if (maze.text == NULL)
        return fail(error, error_size, "the header has no maze");
    if (!int_in(maze, "width", S2W_MAZE_MIN_SIDE, S2W_MAZE_MAX_SIDE, &s->width) ||
        !int_in(maze, "height", S2W_MAZE_MIN_SIDE, S2W_MAZE_MAX_SIDE, &s->height))
        return fail(error, error_size, "the maze's width and height must be %d to %d",
                    S2W_MAZE_MIN_SIDE, S2W_MAZE_MAX_SIDE);
    if (!int_in(maze, "cell_mm", 10, 10000, &s->cell_mm))
        return fail(error, error_size, "the maze's cell_mm must be 10 to 10000");
    hi[0] = s->width - 1;
    hi[1] = s->height - 1;
    if (!ints_in(s2w_json_member(maze, "station"), 2, lo, hi, at))
        return fail(error, error_size, "the station is not a cell of the maze");
    s->station_x = at[0];
    s->station_y = at[1];
    if (!s2w_json_get_text(s2w_json_member(maze, "walls"), &walls) ||
        walls.size() != (size_t)s->width * s->height + 1)
        return fail(error, error_size, "the maze's walls need one hex digit per cell (%d)",
                    s->width * s->height);
    s->walls.resize((size_t)s->width * s->height);
    for (size_t i = 0; i < s->walls.size(); i++) {
        const char *digit = strchr("0123456789abcdef", walls[i]);

        if (walls[i] == '\0' || digit == NULL)
            return fail(error, error_size, "the maze's walls hold '%c', not a hex digit",
                        walls[i]);
        s->walls[i] = (uint8_t)(digit - "0123456789abcdef");
    }
    return check_walls(s, error, error_size);
}

/* The robots' names and where they start. */
static int read_robots(S2wJsonSpan header, S2wWebotsScene *s, char *error, size_t error_size) {
    S2wJsonSpan robot[S2W_MAX_ROBOTS], start[S2W_MAX_ROBOTS];
    long robots = s2w_json_elements(s2w_json_member(header, "robots"), robot, S2W_MAX_ROBOTS);
    long starts = s2w_json_elements(s2w_json_member(header, "starts"), start, S2W_MAX_ROBOTS);
    int lo[3] = {0, 0, S2W_NORTH}, hi[3] = {s->width - 1, s->height - 1, S2W_WEST}, at[3];

    if (robots < 1 || robots > S2W_MAX_ROBOTS)
        return fail(error, error_size, "the header must list 1 to %d robots", S2W_MAX_ROBOTS);
    if (starts != robots)
        return fail(error, error_size, "the header has %ld robots but %ld starts", robots,
                    starts);
    s->robot_count = (int)robots;
    for (int i = 0; i < s->robot_count; i++) {
        if (!s2w_json_get_string(s2w_json_member(robot[i], "name"), s->name[i],
                                 sizeof s->name[i]) ||
            !s2w_entrant_name_ok(s->name[i]))
            return fail(error, error_size, "robot %d's name is missing or not 1 to %d letters, "
                        "digits, '-', '_' or '.'", i, S2W_NAME_MAX);
        if (!ints_in(start[i], 3, lo, hi, at))
            return fail(error, error_size, "robot %d does not start on a cell of the maze, "
                        "facing 0 to 3", i);
        s->start[i].x = at[0];
        s->start[i].y = at[1];
        s->start[i].dir = at[2];
    }
    return 0;
}

int s2w_webots_read_header(const char *line, size_t len, S2wWebotsScene *s, char *error,
                           size_t error_size) {
    S2wJsonSpan header = s2w_json_span(line, len), seed;
    char format[32];
    int64_t version;

    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        len--;
    s->header_hash = 0xcbf29ce484222325u; /* FNV-1a */
    for (size_t i = 0; i < len; i++)
        s->header_hash = (s->header_hash ^ (unsigned char)line[i]) * 0x100000001b3u;
    s->walls.clear();
    s->robot_count = 0;
    s->seed[0] = '\0';
    if (!s2w_json_get_string(s2w_json_member(header, "format"), format, sizeof format) ||
        strcmp(format, "s2w-replay") != 0)
        return fail(error, error_size, "not a script2win replay");
    if (!s2w_json_get_int(s2w_json_member(header, "version"), &version))
        return fail(error, error_size, "the header has no version");
    if (version != S2W_REPLAY_VERSION)
        return fail(error, error_size, "a version %" PRId64 " replay; s2w-webots reads version "
                    "%d", version, S2W_REPLAY_VERSION);
    if (read_maze(s2w_json_member(header, "maze"), s, error, error_size) != 0 ||
        read_robots(header, s, error, error_size) != 0)
        return -1;
    seed = s2w_json_member(header, "seed");
    if (seed.text != NULL && seed.len < sizeof s->seed) {
        memcpy(s->seed, seed.text, seed.len);
        s->seed[seed.len] = '\0';
        /* Checked in the copy, which ends in a NUL: `line` need not. */
        if (strspn(s->seed, "0123456789") != seed.len)
            s->seed[0] = '\0';
    }
    return 0;
}

int s2w_webots_read_replay(const char *path, S2wWebotsScene *scene, char *error,
                           size_t error_size) {
    FILE *f = fopen(path, "rb");
    std::vector<char> line;
    char chunk[4096], why[512];
    bool failed;

    if (f == NULL)
        return fail(error, error_size, "cannot read %s: %s", path, strerror(errno));
    while (fgets(chunk, sizeof chunk, f) != NULL) {
        size_t n = strlen(chunk);

        line.insert(line.end(), chunk, chunk + n);
        if (n > 0 && chunk[n - 1] == '\n')
            break;
    }
    failed = ferror(f) != 0;
    fclose(f);
    if (failed)
        return fail(error, error_size, "cannot read %s", path);
    if (s2w_webots_read_header(line.data(), line.size(), scene, why, sizeof why) != 0)
        return fail(error, error_size, "%s: %s", path, why);
    return 0;
}

bool s2w_webots_header_written(const char *path) {
    FILE *f = fopen(path, "rb");
    bool whole = false;
    int c;

    if (f == NULL)
        return false;
    while (!whole && (c = getc(f)) != EOF)
        whole = c == '\n';
    fclose(f);
    return whole;
}

/* ---- walls -------------------------------------------------------------- */

/* Whether grid line y, which runs east-west, has a wall at column x. */
static bool wall_on_x_line(const S2wWebotsScene *s, int y, int x) {
    return y < s->height ? wall_at(s, x, y, S2W_NORTH) : wall_at(s, x, y - 1, S2W_SOUTH);
}

/* Whether grid line x, which runs north-south, has a wall at row y. */
static bool wall_on_y_line(const S2wWebotsScene *s, int x, int y) {
    return x < s->width ? wall_at(s, x, y, S2W_WEST) : wall_at(s, x - 1, y, S2W_EAST);
}

void s2w_webots_wall_runs(const S2wWebotsScene *s, std::vector<S2wWebotsWall> *runs) {
    runs->clear();
    for (int y = 0; y <= s->height; y++)
        for (int x = 0; x < s->width; x++) {
            S2wWebotsWall run = {true, x, y, 1};

            if (!wall_on_x_line(s, y, x))
                continue;
            if (x > 0 && wall_on_x_line(s, y, x - 1))
                runs->back().cells++;
            else
                runs->push_back(run);
        }
    for (int x = 0; x <= s->width; x++)
        for (int y = 0; y < s->height; y++) {
            S2wWebotsWall run = {false, x, y, 1};

            if (!wall_on_y_line(s, x, y))
                continue;
            if (y > 0 && wall_on_y_line(s, x, y - 1))
                runs->back().cells++;
            else
                runs->push_back(run);
        }
}

/* Sets bit `dir` of cell (x, y), if it is in the maze. */
static void mark(std::vector<uint8_t> *walls, int width, int height, int x, int y, int dir) {
    if (x >= 0 && x < width && y >= 0 && y < height)
        (*walls)[(size_t)y * width + x] |= (uint8_t)(1 << dir);
}

void s2w_webots_expand_runs(int width, int height, const std::vector<S2wWebotsWall> *runs,
                            std::vector<uint8_t> *walls) {
    walls->assign((size_t)width * height, 0);
    for (size_t i = 0; i < runs->size(); i++) {
        const S2wWebotsWall *r = &(*runs)[i];

        for (int k = 0; k < r->cells; k++) {
            if (r->along_x) {
                mark(walls, width, height, r->x + k, r->y, S2W_NORTH);
                mark(walls, width, height, r->x + k, r->y - 1, S2W_SOUTH);
            } else {
                mark(walls, width, height, r->x, r->y + k, S2W_WEST);
                mark(walls, width, height, r->x - 1, r->y + k, S2W_EAST);
            }
        }
    }
}

/* ---- writing the world -------------------------------------------------- */

uint32_t s2w_webots_robot_colour(int slot) {
    return colours[((slot % 8) + 8) % 8];
}

uint32_t s2w_webots_mark_colour(int slot) {
    return marks[((slot % 8) + 8) % 8];
}

static void put(std::vector<char> *out, const char *text) {
    out->insert(out->end(), text, text + strlen(text));
}

static void putf(std::vector<char> *out, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

static void putf(std::vector<char> *out, const char *format, ...) {
    char buf[512];
    va_list args;

    va_start(args, format);
    vsnprintf(buf, sizeof buf, format, args);
    va_end(args);
    put(out, buf);
}

/* A length in tenths of a millimetre, in metres: exact, without trailing zeros. */
static void put_metres(std::vector<char> *out, int64_t tenths) {
    uint64_t size = tenths < 0 ? (uint64_t)-tenths : (uint64_t)tenths;
    char buf[48];
    int n = snprintf(buf, sizeof buf, "%s%" PRIu64 ".%04" PRIu64, tenths < 0 ? "-" : "",
                     size / 10000, size % 10000);

    while (buf[n - 1] == '0')
        n--;
    if (buf[n - 1] == '.')
        n--;
    buf[n] = '\0';
    put(out, buf);
}

/* Three lengths in tenths of a millimetre, as an SFVec3f in metres. */
static void put_vec(std::vector<char> *out, int64_t x, int64_t y, int64_t z) {
    put_metres(out, x);
    put(out, " ");
    put_metres(out, y);
    put(out, " ");
    put_metres(out, z);
}

static void put_colour(std::vector<char> *out, uint32_t rgb) {
    putf(out, "%.4g %.4g %.4g", (rgb >> 16 & 0xff) / 255.0, (rgb >> 8 & 0xff) / 255.0,
         (rgb & 0xff) / 255.0);
}

/* A quoted string; control characters, which a world cannot hold, become '?'. */
static void put_string(std::vector<char> *out, const char *text) {
    out->push_back('"');
    for (const char *p = text; *p != '\0'; p++) {
        if (*p == '"' || *p == '\\')
            out->push_back('\\');
        out->push_back((unsigned char)*p < 0x20 || *p == 0x7f ? '?' : *p);
    }
    out->push_back('"');
}

/* WorldInfo, the camera, the light and the floor. */
static void put_setting(const S2wWebotsScene *s, int64_t cell, int64_t thick,
                        std::vector<char> *out) {
    double span_x = (s->width * cell + thick) / 1e4, span_y = (s->height * cell + thick) / 1e4;
    /* Far enough to fit the whole maze in a 3D view as wide as 2:1. */
    double distance = span_x * 1.35 > span_y * 2.9 ? span_x * 1.35 : span_y * 2.9;
    int64_t floor = cell / 20;
    std::vector<char> title;

    put(out, "WorldInfo {\n  info [\n    \"script2win match");
    if (s->seed[0] != '\0')
        putf(out, ", seed %s", s->seed);
    put(out, "\"\n  ]\n  title ");
    put(&title, "s2w:");
    for (int i = 0; i < s->robot_count; i++)
        putf(&title, "%s %s", i > 0 ? " v" : "", s->name[i]);
    title.push_back('\0');
    put_string(out, title.data());
    put(out, "\n  basicTimeStep 16\n  optimalThreadCount 1\n  randomSeed 0\n  lineScale ");
    put_metres(out, cell / 4);
    /* Looking north at the maze's centre from 60 degrees above the floor. */
    putf(out, "\n}\nViewpoint {\n  orientation -0.4472136 0.4472136 0.7745967 1.8234766\n"
              "  position 0 %.4f %.4f\n  near %.4f\n}\n",
         -0.5 * distance, 0.8660254 * distance, distance / 1000);
    put(out, "Background {\n  skyColor [\n    0.86 0.9 0.94\n  ]\n}\n"
             "DirectionalLight {\n  ambientIntensity 1\n  direction 0.4 0.6 -1\n"
             "  intensity 2.5\n  castShadows TRUE\n}\n"
             "DEF FLOOR Pose {\n  translation ");
    put_vec(out, 0, 0, -floor / 2);
    put(out, "\n  children [\n    Shape {\n      appearance PBRAppearance {\n"
             "        baseColor 0.8 0.84 0.88\n        roughness 1\n        metalness 0\n"
             "      }\n      geometry Box {\n        size ");
    put_vec(out, s->width * cell + thick, s->height * cell + thick, floor);
    put(out, "\n      }\n    }\n  ]\n}\n");
}

/* Every wall run as a box, inside one Group. */
static void put_walls(const S2wWebotsScene *s, int64_t cell, int64_t thick,
                      std::vector<char> *out) {
    int64_t half_w = s->width * cell / 2, half_h = s->height * cell / 2, high = cell / 4;
    std::vector<S2wWebotsWall> runs;

    s2w_webots_wall_runs(s, &runs);
    put(out, "DEF WALLS Group {\n  children [\n");
    for (size_t i = 0; i < runs.size(); i++) {
        const S2wWebotsWall *r = &runs[i];
        int64_t length = r->cells * cell;

        put(out, "    Pose { translation ");
        if (r->along_x)
            put_vec(out, r->x * cell + length / 2 - half_w, half_h - r->y * cell, high / 2);
        else
            put_vec(out, r->x * cell - half_w, half_h - r->y * cell - length / 2, high / 2);
        put(out, " children [ Shape { appearance ");
        put(out, i == 0 ? "DEF WALL_LOOK PBRAppearance { baseColor 0.3 0.36 0.42 "
                          "roughness 0.8 metalness 0 }"
                        : "USE WALL_LOOK");
        put(out, " geometry Box { size ");
        if (r->along_x)
            put_vec(out, length + thick, thick, high);
        else
            put_vec(out, thick, length + thick, high);
        put(out, " } } ] }\n");
    }
    put(out, "  ]\n}\n");
}

/* The viewer's ink colours. */
static const uint32_t INK = 0x0f1f2c;
static const uint32_t INK_2 = 0x4a5c6b;

/* Steps east and south for headings north, east, south and west, in cells. */
static const int DX[4] = {0, 1, 0, -1};
static const int DY[4] = {-1, 0, 1, 0};

/* Sizes in cells, from the viewer's: a robot's radius and its rings' gap. */
static const double ROBOT_RADIUS = 0.3;
static const double RING_GAP = 0.06;
static const double DOT_RADIUS = 0.035;
static const double END_BAR = 0.16;   /* across a ray's end */
static const double SENSOR_HEIGHT = 0.1;

/* Bars are this wide and high, discs this thick and rings this high, in cells. */
#define BAR_WIDTH 0.03
#define BAR_HEIGHT 0.02
#define DISC_HEIGHT 0.002
#define RING_HEIGHT 0.06

/*
 * Every robot's markers, hidden, in one Group: robot 0's S2W_MARKERS first,
 * in their order, then robot 1's, and so on. The director finds them there.
 */
static void put_markers(const S2wWebotsScene *s, std::vector<char> *out) {
    double cell = s->cell_mm / 1000.0;

    put(out, "DEF MARKERS Group {\n  children [\n");
    for (int i = 0; i < s->robot_count; i++)
        for (int m = 0; m < S2W_MARKERS; m++) {
            S2wWebotsMarkerShape shape = s2w_webots_marker_shape(m);

            putf(out, "    Pose { translation 0 0 %.6g children [ Shape { castShadows FALSE "
                      "isPickable FALSE appearance DEF LOOK%d_%d PBRAppearance { baseColor ",
                 s2w_webots_marker_height(m) * cell, i, m);
            put_colour(out, s2w_webots_marker_colour(i, m));
            put(out, " emissiveColor ");
            put_colour(out, s2w_webots_marker_colour(i, m));
            put(out, " emissiveIntensity 0.5 roughness 1 metalness 0 transparency 1 } geometry ");
            if (shape == S2W_MARKER_DISC)
                putf(out, "Cylinder { height %.6g radius %.6g bottom FALSE side FALSE "
                          "subdivision 48 }",
                     DISC_HEIGHT * cell, (m == S2W_MARKER_SPEAKER ? 0.5 : DOT_RADIUS) * cell);
            else if (shape == S2W_MARKER_BAR)
                putf(out, "Box { size %.6g %.6g %.6g }", 0.5 * cell, BAR_WIDTH * cell,
                     BAR_HEIGHT * cell);
            else
                putf(out, "DEF BAND%d_%d Cylinder { height %.6g radius %.6g top FALSE "
                          "bottom FALSE subdivision 64 } } Transform { scale 1 1 -1 children [ "
                          "Shape { castShadows FALSE isPickable FALSE appearance USE LOOK%d_%d "
                          "geometry USE BAND%d_%d } ]",
                     i, m, RING_HEIGHT * cell, (ROBOT_RADIUS + RING_GAP) * cell, i, m, i, m);
            put(out, " } ] }\n");
        }
    put(out, "  ]\n}\n");
}

const int s2w_webots_speeds[S2W_WEBOTS_SPEEDS] = {2, 5, 10, 20, 50, 100};

/* One of the director's controller arguments, and the line's indent for the next. */
static void put_arg(std::vector<char> *out, const char *text) {
    put_string(out, text);
    put(out, "\n    ");
}

void s2w_webots_world(const S2wWebotsScene *s, const char *replay, const S2wWebotsPlay *play,
                      std::vector<char> *out) {
    int64_t cell = (int64_t)s->cell_mm * 10, thick = (int64_t)s->cell_mm * 6 / 10;
    int64_t half_w = s->width * cell / 2, half_h = s->height * cell / 2;

    out->clear();
    put(out, "#VRML_SIM R2027a utf8\n"
             "# Made by s2w-webots from a script2win replay: run it again rather than edit this.\n"
             "# A stage only: the director, a supervisor, moves the robots as the replay says.\n"
             "\n"
             "EXTERNPROTO \"../protos/S2wRobot.proto\"\n"
             "EXTERNPROTO \"../protos/S2wStation.proto\"\n"
             "\n");
    put_setting(s, cell, thick, out);
    put_walls(s, cell, thick, out);
    put(out, "DEF STATION S2wStation {\n  translation ");
    put_vec(out, s->station_x * cell + cell / 2 - half_w, half_h - s->station_y * cell - cell / 2,
            0);
    put(out, "\n  cellSize ");
    put_metres(out, cell);
    put(out, "\n}\n");
    for (int i = 0; i < s->robot_count; i++) {
        char name[S2W_NAME_MAX + 32];

        putf(out, "DEF ROBOT%d S2wRobot {\n  translation ", i);
        put_vec(out, s->start[i].x * cell + cell / 2 - half_w,
                half_h - s->start[i].y * cell - cell / 2, 0);
        putf(out, "\n  rotation 0 0 1 %s\n  name ", headings[s->start[i].dir & 3]);
        snprintf(name, sizeof name, "robot %d: %s", i, s->name[i]);
        put_string(out, name);
        putf(out, "\n  slot %d\n  color ", i);
        put_colour(out, s2w_webots_robot_colour(i));
        put(out, "\n  markColor ");
        put_colour(out, s2w_webots_mark_colour(i));
        put(out, "\n  cellSize ");
        put_metres(out, cell);
        put(out, "\n}\n");
    }
    put_markers(s, out);
    put(out, "DEF DIRECTOR Robot {\n  name \"director\"\n  controller \"s2w_director\"\n"
             "  controllerArgs [\n    ");
    if (play != NULL && play->follow)
        put_arg(out, "--follow");
    if (play != NULL && play->speed > 0) {
        char speed[16];

        snprintf(speed, sizeof speed, "%d", play->speed);
        put_arg(out, "--speed");
        put_arg(out, speed);
    }
    if (play != NULL && play->readings)
        put_arg(out, "--readings");
    if (play != NULL && play->movie != NULL) {
        put_arg(out, "--movie");
        put_arg(out, play->movie);
    }
    if (play != NULL && play->animation != NULL) {
        put_arg(out, "--animation");
        put_arg(out, play->animation);
    }
    putf(out, "\"--header\"\n    \"%016" PRIx64 "\"\n    ", s->header_hash);
    put_string(out, replay);
    put(out, "\n  ]\n  supervisor TRUE\n}\n");
}

/* ---- the project folder ------------------------------------------------- */

void s2w_webots_default_dir(const char *replay, char *out, size_t size) {
    size_t n = strlen(replay);

    if (n > 6 && strcmp(replay + n - 6, ".jsonl") == 0 && replay[n - 7] != '/')
        n -= 6;
    snprintf(out, size, "%.*s-webots", (int)n, replay);
}

/* Makes folder `path`, or accepts it if it is one already. */
static int make_dir(const char *path, char *error, size_t error_size) {
    struct stat st;
    int why;

    if (mkdir(path, 0777) == 0)
        return 0;
    why = errno;
    if (why == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        return 0;
    return fail(error, error_size, "cannot make the folder %s: %s", path,
                why == EEXIST ? "a file is in the way" : strerror(why));
}

/*
 * Writes a new file, and with `runnable` lets everyone run it. What was there
 * is removed, not opened: it could be a link to another file. Returns 0, or -1
 * with `error` set.
 */
static int write_file(const char *path, const void *data, size_t len, bool runnable, char *error,
                      size_t error_size) {
    FILE *f;
    bool ok;

    unlink(path);
    f = fopen(path, "wbx");
    if (f == NULL)
        return fail(error, error_size, "cannot write %s: %s", path, strerror(errno));
    ok = fwrite(data, 1, len, f) == len;
    /* Through the open file: `path` could name another file by now. */
    if (runnable && fchmod(fileno(f), 0755) != 0) {
        fail(error, error_size, "cannot make %s runnable: %s", path, strerror(errno));
        fclose(f);
        return -1;
    }
    ok = fclose(f) == 0 && ok;
    if (!ok)
        return fail(error, error_size, "cannot write %s", path);
    return 0;
}

/* `dir`/`name` into `out`; false if it does not fit. */
static bool join(char *out, size_t size, const char *dir, const char *name) {
    int n = snprintf(out, size, "%s/%s", dir, name);

    return n >= 0 && (size_t)n < size;
}

/* Copies the director into the project, where Webots looks for its controller. */
static int copy_director(const char *dir, const char *director, char *error, size_t error_size) {
    char controllers[PATH_MAX], folder[PATH_MAX], path[PATH_MAX];
    std::vector<char> program;

    if (!join(controllers, sizeof controllers, dir, "controllers") ||
        !join(folder, sizeof folder, controllers, "s2w_director") ||
        !join(path, sizeof path, folder, "s2w_director"))
        return fail(error, error_size, "the folder's path is too long");
    if (s2w_read_file(director, &program, error, error_size) != 0 ||
        make_dir(controllers, error, error_size) != 0 || make_dir(folder, error, error_size) != 0 ||
        write_file(path, program.data(), program.size(), true, error, error_size) != 0)
        return -1;
    return 0;
}

/* Whether `text` (NULL: none) holds a control character, which a world cannot hold. */
static bool has_control(const char *text) {
    for (const char *p = text; p != NULL && *p != '\0'; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7f)
            return true;
    return false;
}

int s2w_webots_write_project(const char *dir, const S2wWebotsScene *scene, const char *replay,
                             const S2wWebotsPlay *play, const char *director, char *error,
                             size_t error_size) {
    char worlds[PATH_MAX], protos[PATH_MAX], world_path[PATH_MAX], robot_path[PATH_MAX];
    char station_path[PATH_MAX];
    std::vector<char> world;

    if (has_control(replay))
        return fail(error, error_size, "the replay's path holds a control character");
    if (play != NULL && (has_control(play->movie) || has_control(play->animation)))
        return fail(error, error_size, "the recording's path holds a control character");
    if (!join(worlds, sizeof worlds, dir, "worlds") ||
        !join(protos, sizeof protos, dir, "protos") ||
        !join(world_path, sizeof world_path, worlds, "match.wbt") ||
        !join(robot_path, sizeof robot_path, protos, "S2wRobot.proto") ||
        !join(station_path, sizeof station_path, protos, "S2wStation.proto"))
        return fail(error, error_size, "the folder's path is too long");
    if (make_dir(dir, error, error_size) != 0 || make_dir(worlds, error, error_size) != 0 ||
        make_dir(protos, error, error_size) != 0)
        return -1;
    s2w_webots_world(scene, replay, play, &world);
    if (write_file(world_path, world.data(), world.size(), false, error, error_size) != 0 ||
        write_file(robot_path, s2w_webots_robot_proto, s2w_webots_robot_proto_size, false, error,
                   error_size) != 0 ||
        write_file(station_path, s2w_webots_station_proto, s2w_webots_station_proto_size, false,
                   error, error_size) != 0)
        return -1;
    if (director != NULL && copy_director(dir, director, error, error_size) != 0)
        return -1;
    return 0;
}

/* ---- playing a replay --------------------------------------------------- */

/*
 * The columns the director reads, in S2wWebotsRow's order. It cannot play a
 * replay without the first REQUIRED; the others, for the markers, read as 0
 * if a replay lacks them.
 */
static const char *const wanted[] = {
    "x",           "y",               "dir",          "motion",     "rounds_left",
    "to_x",        "to_y",            "to_dir",       "battery",    "finished",
    "ability",     "ability_result",  "jam_from",     "jam_until",  "disrupted_until",
    "slowed_until", "hack_round",     "hack_found",   "hack_ahead", "hack_right",
    "seen",        "front",           "right",        "back",       "left",
    "radar",
};
#define WANTED (sizeof wanted / sizeof wanted[0])
#define REQUIRED 10
static_assert(WANTED == S2W_WEBOTS_COLUMNS, "a place in S2wWebotsReplay.column per column read");
#define CELLS_MAX 64 /* the most columns read from a row */

static const double QUARTER_TURN = 1.57079632679489661923;
static const double PI = 3.14159265358979323846;

/* Where each wanted column is in a row, or -1; -1 with `error` set if a required one is missing. */
static int find_columns(S2wJsonSpan header, int at[WANTED], char *error, size_t error_size) {
    S2wJsonSpan cell[CELLS_MAX];
    long n = s2w_json_elements(s2w_json_member(header, "columns"), cell, CELLS_MAX);
    char name[32];

    for (size_t k = 0; k < WANTED; k++) {
        at[k] = -1;
        for (long c = 0; c < n && c < CELLS_MAX && at[k] < 0; c++)
            if (s2w_json_get_string(cell[c], name, sizeof name) && strcmp(name, wanted[k]) == 0)
                at[k] = (int)c;
        if (at[k] < 0 && k < REQUIRED)
            return fail(error, error_size, "the replay has no \"%s\" column", wanted[k]);
    }
    return 0;
}

/* A replay's number as an int, held to an int's range. */
static int narrow(int64_t v) {
    return v < INT_MIN ? INT_MIN : v > INT_MAX ? INT_MAX : (int)v;
}

/* One robot's row of a round line; false if it is not a whole, sensible one. */
static bool read_row(S2wJsonSpan cells, const int at[WANTED], const S2wWebotsScene *s,
                     S2wWebotsRow *row) {
    S2wJsonSpan cell[CELLS_MAX];
    long n = s2w_json_elements(cells, cell, CELLS_MAX);
    int64_t v[WANTED];

    for (size_t k = 0; k < WANTED; k++) {
        v[k] = 0;
        if (at[k] >= 0 && (at[k] >= n || !s2w_json_get_int(cell[at[k]], &v[k])))
            return false;
    }
    if (v[0] < 0 || v[0] >= s->width || v[1] < 0 || v[1] >= s->height || v[2] < 0 || v[2] > 3 ||
        v[3] < S2W_IDLE || v[3] > S2W_TURNING || v[4] < 0 || v[4] > INT32_MAX || v[5] < 0 ||
        v[5] >= s->width || v[6] < 0 || v[6] >= s->height || v[7] < 0 || v[7] > 3)
        return false;
    row->x = (int)v[0];
    row->y = (int)v[1];
    row->dir = (int)v[2];
    row->motion = (int)v[3];
    row->rounds_left = (int)v[4];
    row->to_x = (int)v[5];
    row->to_y = (int)v[6];
    row->to_dir = (int)v[7];
    row->battery = v[8];
    row->finished = v[9];
    row->ability = narrow(v[10]);
    row->ability_result = narrow(v[11]);
    row->jam_from = narrow(v[12]);
    row->jam_until = narrow(v[13]);
    row->disrupted_until = narrow(v[14]);
    row->slowed_until = narrow(v[15]);
    row->hack_round = narrow(v[16]);
    row->hack_found = narrow(v[17]);
    row->hack_ahead = narrow(v[18]);
    row->hack_right = narrow(v[19]);
    row->seen = narrow(v[20]);
    for (int k = 0; k < 4; k++)
        row->reading[k] = narrow(v[21 + k]);
    row->radar = narrow(v[25]);
    return true;
}

/*
 * Reads one line after the header: a round line, which adds its rows, or the
 * end line. False at the first line that is neither, or out of order.
 */
static bool read_line(S2wJsonSpan line, S2wWebotsReplay *r) {
    S2wJsonSpan robot[S2W_MAX_ROBOTS];
    int64_t round, winner, left;
    bool end;
    int n = r->scene.robot_count;

    if (s2w_json_get_bool(s2w_json_member(line, "end"), &end) && end) {
        if (!s2w_json_get_int(s2w_json_member(line, "winner"), &winner) || winner < -1 ||
            winner >= n)
            return false;
        r->ended = true;
        r->winner = (int)winner;
        if (!s2w_json_get_string(s2w_json_member(line, "reason"), r->reason, sizeof r->reason))
            r->reason[0] = '\0';
        if (s2w_json_elements(s2w_json_member(line, "path_left"), robot, S2W_MAX_ROBOTS) == n)
            for (int i = 0; i < n; i++)
                if (s2w_json_get_int(robot[i], &left) && left >= 0 && left <= INT32_MAX)
                    r->path_left[i] = (int)left;
        return false;
    }
    if (!s2w_json_get_int(s2w_json_member(line, "round"), &round) || round != r->rounds ||
        s2w_json_elements(s2w_json_member(line, "robots"), robot, S2W_MAX_ROBOTS) != n)
        return false;
    r->rows.resize((size_t)(r->rounds + 1) * n);
    for (int i = 0; i < n; i++)
        if (!read_row(robot[i], r->column, &r->scene, &r->rows[(size_t)r->rounds * n + i])) {
            r->rows.resize((size_t)r->rounds * n);
            return false;
        }
    r->rounds++;
    return true;
}

/* The viewer's positions(): where each robot is drawn at the end of each round. */
static void make_track(S2wWebotsReplay *r) {
    int n = r->scene.robot_count;

    r->track.assign((size_t)r->rounds * n * 3, 0.0);
    for (int i = 0; i < n; i++) {
        const S2wWebotsRow *prev = NULL;
        int length = 1;

        for (int k = 0; k < r->rounds; k++) {
            const S2wWebotsRow *row = &r->rows[(size_t)k * n + i];
            double x = row->x, y = row->y, angle = row->dir, f = 0;
            double *out = &r->track[((size_t)k * n + i) * 3];

            if (row->motion != S2W_IDLE) {
                if (prev == NULL || prev->motion != row->motion || prev->to_x != row->to_x ||
                    prev->to_y != row->to_y || prev->to_dir != row->to_dir ||
                    row->rounds_left > prev->rounds_left)
                    length = row->rounds_left + 1;
                f = (double)(length - row->rounds_left) / length;
                f = f < 0 ? 0 : f > 1 ? 1 : f;
            }
            if (row->motion == S2W_MOVING) {
                x += (row->to_x - x) * f;
                y += (row->to_y - y) * f;
            } else if (row->motion == S2W_TURNING) {
                angle = row->dir + ((row->to_dir - row->dir + 4) % 4 == 3 ? -f : f);
            }
            out[0] = x;
            out[1] = y;
            out[2] = angle;
            prev = row;
        }
    }
}

int s2w_webots_begin(const char *line, size_t len, S2wWebotsReplay *r, char *error,
                     size_t error_size) {
    S2wJsonSpan header = s2w_json_span(line, len), ability[S2W_ABILITY_COUNT];
    int64_t value;
    char name[16];
    long count;

    r->rounds = 0;
    r->rows.clear();
    r->track.clear();
    r->ended = false;
    r->winner = -1;
    r->reason[0] = '\0';
    r->closed = false;
    for (int i = 0; i < S2W_MAX_ROBOTS; i++)
        r->path_left[i] = -1;
    if (s2w_webots_read_header(line, len, &r->scene, error, error_size) != 0 ||
        find_columns(header, r->column, error, error_size) != 0)
        return -1;
    if (!s2w_json_get_int(s2w_json_member(s2w_json_member(header, "rules"), "battery"),
                          &r->full_battery) || r->full_battery < 0)
        r->full_battery = 0;
    r->distance_range_mm = 0;
    if (s2w_json_get_int(s2w_json_member(s2w_json_member(header, "rules"), "distance_range_mm"),
                         &value) && value > 0 && value <= INT32_MAX)
        r->distance_range_mm = (int)value;
    r->speaker_range_mm = 0;
    count = s2w_json_elements(s2w_json_member(header, "abilities"), ability, S2W_ABILITY_COUNT);
    for (long k = 0; k < count && k < S2W_ABILITY_COUNT; k++)
        if (s2w_json_get_string(s2w_json_member(ability[k], "name"), name, sizeof name) &&
            strcmp(name, "speaker") == 0 &&
            s2w_json_get_int(s2w_json_member(ability[k], "range_mm"), &value) && value > 0 &&
            value <= INT32_MAX)
            r->speaker_range_mm = (int)value;
    return 0;
}

size_t s2w_webots_add(S2wWebotsReplay *r, const char *text, size_t len, bool finished) {
    const char *end = text + len, *line = text, *next;
    int rounds = r->rounds;

    while (!r->closed && line < end) {
        next = (const char *)memchr(line, '\n', (size_t)(end - line));
        if (next == NULL && !finished)
            break;
        next = next == NULL ? end : next;
        if (!read_line(s2w_json_span(line, (size_t)(next - line)), r))
            r->closed = true;
        line = next < end ? next + 1 : end;
    }
    if (r->rounds != rounds)
        make_track(r);
    return (size_t)(line - text);
}

int s2w_webots_parse(const char *text, size_t len, S2wWebotsReplay *r, char *error,
                     size_t error_size) {
    const char *next = (const char *)memchr(text, '\n', len);
    size_t header = next == NULL ? len : (size_t)(next - text);

    if (s2w_webots_begin(text, header, r, error, error_size) != 0)
        return -1;
    if (next != NULL)
        s2w_webots_add(r, next + 1, len - header - 1, true);
    if (r->rounds == 0)
        return fail(error, error_size, "the replay has no rounds");
    return 0;
}

int s2w_webots_load(const char *path, S2wWebotsReplay *replay, char *error, size_t error_size) {
    std::vector<char> text;
    char why[512];

    if (s2w_read_file(path, &text, error, error_size) != 0)
        return -1;
    if (s2w_webots_parse(text.data(), text.size(), replay, why, sizeof why) != 0)
        return fail(error, error_size, "%s: %s", path, why);
    return 0;
}

/* ---- following a replay as it is written ------------------------------- */

int s2w_webots_tail_open(const char *path, S2wWebotsTail *tail, char *error, size_t error_size) {
    tail->fd = open(path, O_RDONLY | O_CLOEXEC);
    tail->offset = 0;
    tail->pending.clear();
    tail->begun = false;
    if (tail->fd < 0)
        return fail(error, error_size, "cannot read %s: %s", path, strerror(errno));
    return 0;
}

int s2w_webots_tail(S2wWebotsTail *tail, S2wWebotsReplay *replay, char *error,
                    size_t error_size) {
    int rounds = replay->rounds;
    bool begun = tail->begun, closed = replay->closed;
    char chunk[65536];
    struct stat st;
    ssize_t n;
    size_t used;

    if (tail->fd < 0)
        return fail(error, error_size, "the replay is not open");
    if (fstat(tail->fd, &st) != 0)
        return fail(error, error_size, "cannot read the replay: %s", strerror(errno));
    if ((int64_t)st.st_size < tail->offset)
        return fail(error, error_size, "the replay got shorter: a new match was recorded over it");
    if (begun && closed)
        return 0;
    for (;;) {
        n = read(tail->fd, chunk, sizeof chunk);
        if (n > 0) {
            tail->pending.insert(tail->pending.end(), chunk, chunk + n);
            tail->offset += n;
        } else if (n == 0 || errno != EINTR) {
            break;
        }
    }
    if (n < 0)
        return fail(error, error_size, "cannot read the replay: %s", strerror(errno));
    if (!tail->begun) {
        const char *data = tail->pending.data(), *end = NULL;

        if (!tail->pending.empty())
            end = (const char *)memchr(data, '\n', tail->pending.size());
        if (end == NULL)
            return 0;
        if (s2w_webots_begin(data, (size_t)(end - data), replay, error, error_size) != 0)
            return -1;
        tail->begun = true;
        tail->pending.erase(tail->pending.begin(), tail->pending.begin() + (end - data) + 1);
    }
    used = s2w_webots_add(replay, tail->pending.data(), tail->pending.size(), false);
    tail->pending.erase(tail->pending.begin(), tail->pending.begin() + (ptrdiff_t)used);
    return !begun || replay->rounds != rounds || replay->closed != closed ? 1 : 0;
}

void s2w_webots_tail_close(S2wWebotsTail *tail) {
    if (tail->fd >= 0)
        close(tail->fd);
    tail->fd = -1;
}

const S2wWebotsRow *s2w_webots_row(const S2wWebotsReplay *r, int round, int robot) {
    return &r->rows[(size_t)round * r->scene.robot_count + robot];
}

void s2w_webots_pose_at(const S2wWebotsReplay *r, int robot, double t, double pose[3]) {
    int last = r->rounds - 1, n = r->scene.robot_count, r0, r1;
    const double *p0, *p1;
    double f, d;

    t = t < 0 ? 0 : t > last ? last : t;
    r0 = (int)floor(t);
    r1 = r0 < last ? r0 + 1 : last;
    f = t - r0;
    p0 = &r->track[((size_t)r0 * n + robot) * 3];
    p1 = &r->track[((size_t)r1 * n + robot) * 3];
    d = fmod(fmod(p1[2] - p0[2] + 2, 4) + 4, 4) - 2;
    pose[0] = p0[0] + (p1[0] - p0[0]) * f;
    pose[1] = p0[1] + (p1[1] - p0[1]) * f;
    pose[2] = p0[2] + d * f;
}

void s2w_webots_world_pose(const S2wWebotsScene *s, const double cells[3], double world[3]) {
    double cell = s->cell_mm / 1000.0;

    world[0] = (cells[0] + 0.5 - s->width / 2.0) * cell;
    world[1] = (s->height / 2.0 - cells[1] - 0.5) * cell;
    world[2] = (1.0 - cells[2]) * QUARTER_TURN;
}

void s2w_webots_poses_at(const S2wWebotsReplay *r, double t, double poses[S2W_MAX_ROBOTS][3]) {
    int n = r->scene.robot_count, docked[S2W_MAX_ROBOTS], count = 0;
    double sx = r->scene.station_x, sy = r->scene.station_y;

    for (int i = 0; i < n; i++) {
        s2w_webots_pose_at(r, i, t, poses[i]);
        if (fabs(poses[i][0] - sx) < 0.3 && fabs(poses[i][1] - sy) < 0.3)
            docked[count++] = i;
    }
    if (count < 2)
        return;
    /* As the viewer: round the middle from the west, a little apart if only two. */
    for (int k = 0; k < count; k++) {
        double a = PI + 2 * PI * k / count, spread = count == 2 ? 0.18 : 0.3;

        poses[docked[k]][0] = sx + cos(a) * spread;
        poses[docked[k]][1] = sy + sin(a) * spread;
    }
}

/* ---- markers -------------------------------------------------------------- */

S2wWebotsMarkerShape s2w_webots_marker_shape(int m) {
    if (m == S2W_MARKER_SPEAKER || (m >= S2W_MARKER_SCRAMBLED && m < S2W_MARKER_SLOWED))
        return S2W_MARKER_DISC;
    if (m == S2W_MARKER_SPEAKER_RIM || (m >= S2W_MARKER_JAM && m < S2W_MARKER_SCRAMBLED) ||
        m == S2W_MARKER_SLOWED || m == S2W_MARKER_RADAR)
        return S2W_MARKER_RING;
    return S2W_MARKER_BAR;
}

double s2w_webots_marker_height(int m) {
    if (m >= S2W_MARKER_RAY && m < S2W_MARKER_RADAR)
        return SENSOR_HEIGHT;
    if (m == S2W_MARKER_SPEAKER)
        return 0.01;
    if (s2w_webots_marker_shape(m) == S2W_MARKER_RING)
        return RING_HEIGHT / 2 + 0.002;
    return 0.03;
}

uint32_t s2w_webots_marker_colour(int robot, int m) {
    if (m >= S2W_MARKER_SCRAMBLED && m < S2W_MARKER_SLOWED)
        return INK_2;
    if (m >= S2W_MARKER_RAY && m < S2W_MARKER_RADAR)
        return INK_2;
    if (m >= S2W_MARKER_SLOWED && m < S2W_MARKER_HACK_LINE)
        return INK;
    return s2w_webots_robot_colour(robot);
}

/* The viewer's scatter(): a small deterministic spread, different each round. */
static double scatter(double seed, double k) {
    double v = sin(seed * 12.9898 + k * 78.233) * 43758.5453;

    return v - floor(v);
}

/* Shows a marker at (x, y), `size` cells across its radius or length. */
static void show(S2wWebotsMarker *m, double x, double y, double size, double opacity) {
    m->shown = true;
    m->x = x;
    m->y = y;
    m->angle = 0;
    m->size = size;
    m->opacity = opacity;
}

/* A bar from (x0, y0) to (x1, y1), in cells. */
static void show_bar(S2wWebotsMarker *m, double x0, double y0, double x1, double y1,
                     double opacity) {
    double dx = x1 - x0, dy = y1 - y0;

    show(m, (x0 + x1) / 2, (y0 + y1) / 2, sqrt(dx * dx + dy * dy), opacity);
    /* Heading a points along (sin a, -cos a), a in quarter turns. */
    m->angle = atan2(dx, -dy) / QUARTER_TURN;
}

/* The heading a robot ends round k with, to the nearest quarter turn. */
static int heading(const S2wWebotsReplay *r, int k, int i) {
    return (int)lround(r->track[((size_t)k * r->scene.robot_count + i) * 3 + 2]) & 3;
}

/* What robot i did in round k, drawn at `at`, `phase` of the way through the round. */
static void effects(const S2wWebotsReplay *r, int k, int i, const double at[3], double phase,
                    double pulse, S2wWebotsMarker *m) {
    const S2wWebotsRow *v = s2w_webots_row(r, k, i);
    double x = at[0], y = at[1];

    /* Continuing effects. */
    if (v->jam_from > 0 && v->jam_from <= k && k <= v->jam_until)
        for (int j = 0; j < 3; j++) {
            double f = (j + pulse) / 3;

            show(&m[S2W_MARKER_JAM + j], x, y, ROBOT_RADIUS + RING_GAP + f * 1.1, 1 - 0.85 * f);
        }
    if (v->disrupted_until >= k && v->disrupted_until > 0)
        for (int j = 0; j < S2W_MARKER_SLOWED - S2W_MARKER_SCRAMBLED; j++) {
            double a = scatter(k + i * 7, j) * 2 * PI;
            double d = ROBOT_RADIUS + 0.04 + 0.25 * scatter(k, j + 50);

            show(&m[S2W_MARKER_SCRAMBLED + j], x + cos(a) * d, y + sin(a) * d, DOT_RADIUS, 1);
        }
    if (v->slowed_until >= k && v->slowed_until > 0)
        show(&m[S2W_MARKER_SLOWED], x, y, ROBOT_RADIUS + RING_GAP, 1);

    /* What it used this round. */
    if (v->ability == S2W_SPEAKER &&
        (v->ability_result == S2W_RESULT_OK || v->ability_result == S2W_RESULT_MISSED)) {
        double reach = (double)r->speaker_range_mm / r->scene.cell_mm;
        double early = phase * 1.6 < 1 ? phase * 1.6 : 1;
        double grow = 1 - (1 - early) * (1 - early);

        show(&m[S2W_MARKER_SPEAKER], x, y, reach * grow, 0.14);
        show(&m[S2W_MARKER_SPEAKER_RIM], x, y, reach * grow, phase < 0.6 ? 1 : 0.5);
    }
    if (v->ability == S2W_HAMMER && v->ability_result == S2W_RESULT_OK) {
        int d = heading(r, k, i);
        double hx = x + DX[d] * 0.55, hy = y + DY[d] * 0.55, len = 0.2 + 0.15 * phase;

        for (int j = 0; j < 8; j++) {
            double ex = cos(j * PI / 4), ey = sin(j * PI / 4);

            show_bar(&m[S2W_MARKER_HAMMER + j], hx + ex * 0.1, hy + ey * 0.1, hx + ex * len,
                     hy + ey * len, 1);
        }
    }
    if (v->ability == S2W_HACKER && v->ability_result == S2W_RESULT_OK && v->hack_round == k &&
        v->hack_found) {
        int hd = heading(r, k, i), rd = (hd + 1) & 3;
        double tx = v->x + DX[hd] * v->hack_ahead + DX[rd] * v->hack_right;
        double ty = v->y + DY[hd] * v->hack_ahead + DY[rd] * v->hack_right, half = 0.36;

        show_bar(&m[S2W_MARKER_HACK_LINE], x, y, tx, ty, phase < 0.6 ? 1 : 0.5);
        show_bar(&m[S2W_MARKER_HACK_BOX + 0], tx - half, ty - half, tx + half, ty - half, 1);
        show_bar(&m[S2W_MARKER_HACK_BOX + 1], tx + half, ty - half, tx + half, ty + half, 1);
        show_bar(&m[S2W_MARKER_HACK_BOX + 2], tx + half, ty + half, tx - half, ty + half, 1);
        show_bar(&m[S2W_MARKER_HACK_BOX + 3], tx - half, ty + half, tx - half, ty - half, 1);
    }
}

/* What robot i's sensors read in round k: four rays and the radar's ring. */
static void readings(const S2wWebotsReplay *r, int k, int i, const double at[3],
                     S2wWebotsMarker *m) {
    const S2wWebotsRow *v = s2w_webots_row(r, k, i);
    int facing = heading(r, k > 0 ? k - 1 : 0, i);
    double x = at[0], y = at[1], cell = r->scene.cell_mm;

    if (!v->seen)
        return;
    for (int j = 0; j < 4; j++) {
        int dist = v->reading[j], d = (facing + j) & 3;
        double len = (dist < 0 ? r->distance_range_mm : dist) / cell;
        double ex = x + DX[d] * len, ey = y + DY[d] * len;

        /* Faint where nothing was in range, with a bar across the end where something was. */
        show_bar(&m[S2W_MARKER_RAY + j], x, y, ex, ey, dist < 0 ? 0.35 : 1);
        if (dist >= 0)
            show_bar(&m[S2W_MARKER_RAY_END + j], ex - DY[d] * END_BAR / 2, ey + DX[d] * END_BAR / 2,
                     ex + DY[d] * END_BAR / 2, ey - DX[d] * END_BAR / 2, 1);
    }
    if (v->radar > 0)
        show(&m[S2W_MARKER_RADAR], x, y, v->radar / cell, 1);
}

void s2w_webots_markers(const S2wWebotsReplay *r, double t, double pulse, bool shown_readings,
                        S2wWebotsMarker markers[S2W_MAX_ROBOTS][S2W_MARKERS]) {
    double at[S2W_MAX_ROBOTS][3], phase;
    int last = r->rounds - 1, k = (int)ceil(t - 1e-9);

    k = k < 0 ? 0 : k > last ? last : k;
    phase = t - (k - 1);
    if (k == 0 || phase > 1)
        phase = 1;
    s2w_webots_poses_at(r, t, at);
    for (int i = 0; i < S2W_MAX_ROBOTS; i++)
        for (int m = 0; m < S2W_MARKERS; m++) {
            markers[i][m].shown = false;
            markers[i][m].x = markers[i][m].y = markers[i][m].angle = 0;
            markers[i][m].size = markers[i][m].opacity = 0;
        }
    if (k == 0)
        return;
    for (int i = 0; i < r->scene.robot_count; i++) {
        if (shown_readings)
            readings(r, k, i, at[i], markers[i]);
        effects(r, k, i, at[i], phase, pulse, markers[i]);
    }
}
