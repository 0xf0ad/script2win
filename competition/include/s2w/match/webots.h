/*
 * Webots worlds from replays, for s2w-webots: the maze, the station and the
 * robots where they start, built from a replay's header, in a Webots project
 * folder:
 *
 *   DIR/worlds/match.wbt        the world
 *   DIR/protos/S2wRobot.proto   a robot, from webots/protos/
 *   DIR/protos/S2wStation.proto the station
 *
 * The world is only a stage. A supervisor in it, the director (controller
 * s2w_director), is given the replay's path to move the robots as it says;
 * nothing in Webots decides anything about the match.
 *
 * Grid cell (x, y), y counted south from the north row, has its centre at
 * X = (x + 1/2 - width/2) * cell, Y = (height/2 - y - 1/2) * cell in the
 * world (X east, Y north, Z up, the maze centred on the origin). Heading d
 * (0 north to 3 west) is a rotation of (1 - d) quarter turns about Z, since a
 * Webots robot faces +X.
 */
#ifndef S2W_MATCH_WEBOTS_H
#define S2W_MATCH_WEBOTS_H

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "s2w/match/match.h"
#include "s2w/match/replay.h"

/*
 * The maze, station and robots of a replay. It holds a std::vector, so
 * create it as a normal variable and never memset() it.
 */
typedef struct S2wWebotsScene {
    int width;                  /* cells: 3 .. 255 */
    int height;
    int cell_mm;                /* 10 .. 10000 */
    int station_x;
    int station_y;
    std::vector<uint8_t> walls; /* per cell, row by row from the north-west: bit d set
                                   = a wall toward direction d, as in the replay */
    int robot_count;            /* 1 .. S2W_MAX_ROBOTS */
    char name[S2W_MAX_ROBOTS][S2W_NAME_MAX + 1];
    S2wPose start[S2W_MAX_ROBOTS];
    char seed[24];              /* as written in the header; "" if it has none */
    uint64_t header_hash;       /* FNV-1a of the header line: tells one match's replay from
                                   another's, as each header holds its seed and firmware */
} S2wWebotsScene;

/*
 * One straight wall, `cells` cell sides long. Along X (east-west): on grid
 * line y, the north side of row y (y = height: the south edge), from column
 * x east. Along Y (north-south): on grid line x, the west side of column x
 * (x = width: the east edge), from row y south.
 */
typedef struct S2wWebotsWall {
    bool along_x;
    int x;
    int y;
    int cells;
} S2wWebotsWall;

/*
 * Reads the header line of a replay. Refuses one whose maze could not have
 * come from a match: walls two neighbouring cells disagree on, an opening in
 * the outer edge, or a station or start outside the maze. Returns 0, or -1
 * with `error` set.
 */
int s2w_webots_read_header(const char *line, size_t len, S2wWebotsScene *scene, char *error,
                           size_t error_size);

/* Reads the header (the first line) of the replay at `path`. */
int s2w_webots_read_replay(const char *path, S2wWebotsScene *scene, char *error,
                           size_t error_size);

/*
 * The walls as the fewest straight runs: east-west runs line by line from
 * the north, then north-south runs line by line from the west.
 */
void s2w_webots_wall_runs(const S2wWebotsScene *scene, std::vector<S2wWebotsWall> *runs);

/* The walls `runs` cover, per cell as in S2wWebotsScene.walls. */
void s2w_webots_expand_runs(int width, int height, const std::vector<S2wWebotsWall> *runs,
                            std::vector<uint8_t> *walls);

/* A robot's colour, the viewer's (in its light look), as 0xRRGGBB. */
uint32_t s2w_webots_robot_colour(int slot);
/* The colour of the nose and number on it: black or white, whichever reads. */
uint32_t s2w_webots_mark_colour(int slot);

/* The viewer's playing speeds, in rounds a second of simulated time. */
#define S2W_WEBOTS_SPEEDS 6
extern const int s2w_webots_speeds[S2W_WEBOTS_SPEEDS];

/* The rounds a second the director starts at, unless told otherwise: the viewer's. */
#define S2W_WEBOTS_SPEED 10

/* How the director is to play the match: s2w-webots's options. */
typedef struct S2wWebotsPlay {
    bool follow;           /* follow the replay while s2w --match is still writing it */
    int speed;             /* rounds a second to start at, one of s2w_webots_speeds; 0: the
                              default */
    bool readings;         /* start with the sensor readings shown */
    const char *movie;     /* play the match once, record it as this MP4 file (an absolute
                              path), then quit Webots; NULL: not */
    const char *animation; /* the same, as this HTML5 animation (ending in .html) */
} S2wWebotsPlay;

/*
 * The world file. `replay` is the path the director is given, with the
 * header's hash, so that it refuses the replay of another match recorded
 * over it since, and `play` (NULL: the defaults) says how to play it.
 */
void s2w_webots_world(const S2wWebotsScene *scene, const char *replay, const S2wWebotsPlay *play,
                      std::vector<char> *out);

/* The folder s2w-webots writes to by default: "a/match.jsonl" gives "a/match-webots". */
void s2w_webots_default_dir(const char *replay, char *out, size_t size);

/*
 * Writes the project folder: `dir` (made if missing; its parent must
 * exist), dir/worlds/match.wbt and dir/protos/, and, if `director` is not
 * NULL, a copy of that program as dir/controllers/s2w_director/s2w_director.
 * Other files in it are left alone. `play` as for s2w_webots_world().
 * Returns 0, or -1 with `error` set.
 */
int s2w_webots_write_project(const char *dir, const S2wWebotsScene *scene, const char *replay,
                             const S2wWebotsPlay *play, const char *director, char *error,
                             size_t error_size);

/*
 * Whether the replay at `path` has a whole first line yet. s2w --match writes
 * the header before the match starts, so a reader following a match waits
 * for it.
 */
bool s2w_webots_header_written(const char *path);

/* ---- playing a replay, for the director ---------------------------------- */

/* A robot at the end of one round, from its row in the replay. */
typedef struct S2wWebotsRow {
    int x;            /* the cell it is in (the one it left, while moving) */
    int y;
    int dir;
    int motion;       /* 0 idle, 1 moving, 2 turning */
    int rounds_left;  /* until the motion ends */
    int to_x;         /* the pose the motion ends in */
    int to_y;
    int to_dir;
    int64_t battery;  /* energy left */
    int64_t finished; /* the round it reached the station; -1 until then */

    /* For the markers. Replays without these columns read as 0: nothing to show. */
    int ability;         /* asked for this round: 1 speaker .. 4 hacker; -1 or 0 none */
    int ability_result;  /* an S2wResult */
    int jam_from;        /* its jammer broadcasts from this round ... */
    int jam_until;       /* ... up to this one */
    int disrupted_until; /* a speaker scrambles its distance readings up to this round */
    int slowed_until;    /* hit by a hammer: slowed up to this round */
    int hack_round;      /* its latest hacker use */
    int hack_found;      /* ... found a robot, this many cells away: */
    int hack_ahead;      /* ahead (negative: behind) */
    int hack_right;      /* and to the right (negative: left) */
    int seen;            /* it read its sensors this round */
    int reading[4];      /* front, right, back, left, in mm; -1 nothing in range */
    int radar;           /* mm to the station; 0 none */
} S2wWebotsRow;

/* The columns of a row the director reads. */
#define S2W_WEBOTS_COLUMNS 26

/*
 * A replay, as the director plays it. Like the viewer, it reads round lines
 * up to the first one that is cut short or out of order, so a replay still
 * being written plays as far as it goes; one being followed grows as lines
 * are added. It holds std::vectors: create it as a normal variable and never
 * memset() it.
 */
typedef struct S2wWebotsReplay {
    S2wWebotsScene scene;
    int64_t full_battery;            /* rules.battery; 0: robots have none */
    int distance_range_mm;           /* rules.distance_range_mm: how far rays reach */
    int speaker_range_mm;            /* the speaker's reach; 0 if the header gives none */
    int rounds;                      /* round lines read: rounds 0 (the boot) to rounds - 1 */
    std::vector<S2wWebotsRow> rows;  /* rounds * robot_count, round by round */
    std::vector<double> track;       /* rounds * robot_count * 3: the viewer's positions() */
    bool ended;                      /* the end line was read */
    int winner;                      /* from the end line; -1: a draw */
    char reason[64];
    int path_left[S2W_MAX_ROBOTS];   /* from the end line: cells to the station; -1: unknown */
    bool closed;                     /* no more lines are read: the end line, or one that was
                                        neither it nor the next round line, has been */
    int column[S2W_WEBOTS_COLUMNS];  /* where each column read is in a row; -1: absent */
} S2wWebotsReplay;

/*
 * Reads a replay's text, header first. Returns 0, or -1 with `error` set if
 * the header is unusable, a column the director needs is missing, or there
 * is no round line.
 */
int s2w_webots_parse(const char *text, size_t len, S2wWebotsReplay *replay, char *error,
                     size_t error_size);

/* Reads the replay at `path`. */
int s2w_webots_load(const char *path, S2wWebotsReplay *replay, char *error, size_t error_size);

/*
 * Starts a replay from its header line alone, with no rounds yet: until it
 * has one, ask it for no row, pose or marker. Returns 0, or -1 with `error`
 * set as s2w_webots_parse() does.
 */
int s2w_webots_begin(const char *line, size_t len, S2wWebotsReplay *replay, char *error,
                     size_t error_size);

/*
 * Adds the lines at the start of `text`, the ones that follow those already
 * read: round lines in order, then the end line. It reads only whole lines,
 * ending in '\n', and, if `finished` (the text runs to the end of a file no
 * longer written to), a last line without one. It stops for good, setting
 * replay->closed, at the end line or at a line that is neither it nor the
 * next round line. Returns how many bytes of `text` it read.
 */
size_t s2w_webots_add(S2wWebotsReplay *replay, const char *text, size_t len, bool finished);

/*
 * Follows a replay while s2w --match writes it. Open it with
 * s2w_webots_tail_open(); each s2w_webots_tail() then reads what has been
 * written since, and adds its whole lines to a replay.
 */
typedef struct S2wWebotsTail {
    int fd;                    /* -1: not open */
    int64_t offset;            /* bytes read so far */
    std::vector<char> pending; /* read, but not yet a whole line */
    bool begun;                /* the header has been read */
} S2wWebotsTail;

/* Opens the replay at `path` to follow. Returns 0, or -1 with `error` set. */
int s2w_webots_tail_open(const char *path, S2wWebotsTail *tail, char *error, size_t error_size);

/*
 * Reads what has been written since the last call. It begins `replay` with
 * s2w_webots_begin() once the header line is whole, then adds whole lines as
 * s2w_webots_add() does, until the replay is closed. Returns 1 if the replay
 * was begun or grew, 0 if not, or -1 with `error` set if the file cannot be
 * read, its header is unusable, or it got shorter: a new match recorded over
 * it.
 */
int s2w_webots_tail(S2wWebotsTail *tail, S2wWebotsReplay *replay, char *error,
                    size_t error_size);

/* Closes the file. */
void s2w_webots_tail_close(S2wWebotsTail *tail);

/* Robot `robot`'s row at the end of round `round` (0 .. rounds - 1). */
const S2wWebotsRow *s2w_webots_row(const S2wWebotsReplay *replay, int round, int robot);

/*
 * Where the viewer draws robot `robot` at time t, in rounds (round r ends at
 * t = r): pose[0] and pose[1] are cell coordinates, with fractions while it
 * moves, and pose[2] its heading in quarter turns (0 north, 1 east), with
 * fractions while it turns. A motion first seen with rounds_left = k takes
 * k + 1 rounds; between round ends the pose is interpolated, the heading the
 * shorter way round.
 */
void s2w_webots_pose_at(const S2wWebotsReplay *replay, int robot, double t, double pose[3]);

/*
 * A pose in cells and quarter turns, placed in the world: world[0] and
 * world[1] are X and Y in metres, world[2] the angle about Z in radians.
 */
void s2w_webots_world_pose(const S2wWebotsScene *scene, const double cells[3], double world[3]);

/*
 * Every robot at time t, as the viewer draws them: s2w_webots_pose_at(), but
 * robots that share the station's cell are spread round its middle.
 */
void s2w_webots_poses_at(const S2wWebotsReplay *replay, double t,
                         double poses[S2W_MAX_ROBOTS][3]);

/* ---- markers: what the robots do, drawn round them ------------------------ */

/*
 * Each robot has these markers, as the viewer draws them. The world holds
 * them all from the start, hidden, and the director only changes their
 * fields: Webots animations record changes to fields, but not nodes added
 * while the world runs. A disc is a flat cylinder, a bar a box, and a ring a
 * low cylinder's side, drawn twice, once mirrored, so that its far half,
 * seen from inside, shows too; each changes size through one field.
 */
enum {
    S2W_MARKER_SPEAKER = 0,     /* disc: its speaker's reach, spreading in the round it sounds */
    S2W_MARKER_SPEAKER_RIM = 1, /* ring: the edge of that reach */
    S2W_MARKER_JAM = 2,         /* 3 rings: pulsing out while its jammer broadcasts */
    S2W_MARKER_SCRAMBLED = 5,   /* 14 dots: a speaker has scrambled its distance sensors */
    S2W_MARKER_SLOWED = 19,     /* ring: a hammer hit it, and it is slowed */
    S2W_MARKER_HAMMER = 20,     /* 8 bars: its hammer striking the cell ahead */
    S2W_MARKER_HACK_LINE = 28,  /* bar: to the robot its hacker located */
    S2W_MARKER_HACK_BOX = 29,   /* 4 bars: a square round that robot's cell */
    S2W_MARKER_RAY = 33,        /* 4 bars: its front, right, back and left readings */
    S2W_MARKER_RAY_END = 37,    /* 4 bars across the ends of the rays that hit something */
    S2W_MARKER_RADAR = 41,      /* ring: its radar reading */
    S2W_MARKERS = 42            /* per robot */
};

typedef enum { S2W_MARKER_DISC, S2W_MARKER_RING, S2W_MARKER_BAR } S2wWebotsMarkerShape;

/* One marker at one time, in the units of s2w_webots_pose_at(). */
typedef struct S2wWebotsMarker {
    bool shown;
    double x;       /* its centre, in cells */
    double y;
    double angle;   /* a bar's direction, in quarter turns (0 north, 1 east) */
    double size;    /* a disc's or ring's radius, a bar's length; in cells */
    double opacity; /* 0 to 1 */
} S2wWebotsMarker;

/* What a marker is drawn with: a disc, a ring or a bar. */
S2wWebotsMarkerShape s2w_webots_marker_shape(int marker);

/* How high a marker is drawn, in cells above the floor. */
double s2w_webots_marker_height(int marker);

/* A marker's colour, as 0xRRGGBB: the robot's own, or the viewer's ink. */
uint32_t s2w_webots_marker_colour(int robot, int marker);

/*
 * Every marker of every robot at time t. `pulse`, from 0 to 1, is how far
 * the jammer's rings have spread; the viewer uses 0.5 while paused.
 * `readings`: show the sensor rays and radar rings too.
 */
void s2w_webots_markers(const S2wWebotsReplay *replay, double t, double pulse, bool readings,
                        S2wWebotsMarker markers[S2W_MAX_ROBOTS][S2W_MARKERS]);

#endif
