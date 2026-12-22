/*
 * s2w-webots: turns a recorded match into a Webots project that shows it in 3D.
 *
 *   s2w-webots match.jsonl              write match-webots/
 *   s2w-webots match.jsonl --out DIR    write DIR/
 *   s2w-webots --follow match.jsonl     the same, for a match still being played
 *   s2w-webots match.jsonl --movie m.mp4         a world that records the match
 *   s2w-webots match.jsonl --animation m.html    ... as an HTML5 animation
 *
 * See competition/include/s2w/match/webots.h.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "s2w/match/webots.h"

/* The director this build made, if Webots was found when it was configured. */
#ifndef S2W_DEFAULT_DIRECTOR
#define S2W_DEFAULT_DIRECTOR ""
#endif

/* How long --follow waits for s2w --match to write the replay's header. */
static const int HEADER_WAIT_SECONDS = 60;

static const char usage[] =
    "usage: s2w-webots [--follow] REPLAY.jsonl [--out DIR] [--speed N] [--readings]\n"
    "                  [--movie FILE.mp4 | --animation FILE.html] [--director PROGRAM]\n"
    "  writes a Webots project to DIR, by default the replay's name with -webots in place\n"
    "  of .jsonl. Its world, DIR/worlds/match.wbt, holds the match's maze, station and\n"
    "  robots; open it with Webots R2027a or later (webots/run-webots.sh runs the one in\n"
    "  .deps). The world's supervisor, the director, plays the match: space pauses, the\n"
    "  arrow keys step a round (with shift, ten), Home and End jump, + and - change the\n"
    "  speed, R shows the sensor readings. The project gets a copy of the director this\n"
    "  build made, if Webots was found when it was configured.\n"
    "  --follow             for a match s2w --match is recording, or about to: wait for the\n"
    "                       replay's first line (if the file holds a finished match, for\n"
    "                       a new one recorded over it), then have the director follow\n"
    "                       the file, showing each round once its line is written\n"
    "  --speed N            start at N rounds a second: 2, 5, 10 (the default), 20, 50 or\n"
    "                       100\n"
    "  --readings           start with the sensor readings shown\n"
    "  --movie FILE.mp4     have the director play the match once, record it as an MP4\n"
    "                       movie and quit Webots; Webots must render, and takes about as\n"
    "                       long as the film, or far longer without a graphics card\n"
    "  --animation FILE.html  the same, as an HTML5 animation (with FILE.json and others\n"
    "                       beside it), without the labels; Webots need not render\n"
    "  --director PROGRAM   copy this director instead\n";

static int bad_usage(void) {
    fputs(usage, stderr);
    return 2;
}

/*
 * The full path of a recording, which must end in `ending` and go in a
 * folder that exists: the director runs in its own folder. Returns false
 * with a message if it cannot.
 */
static bool recording_path(const char *path, const char *ending, char *out, size_t size) {
    size_t n = strlen(path), e = strlen(ending);
    char cwd[PATH_MAX], folder[PATH_MAX], *slash;
    struct stat st;
    int len;

    if (n <= e || strcmp(path + n - e, ending) != 0) {
        fprintf(stderr, "s2w-webots: %s is not a file name ending in %s\n", path, ending);
        return false;
    }
    if (path[0] == '/')
        len = snprintf(out, size, "%s", path);
    else if (getcwd(cwd, sizeof cwd) != NULL)
        len = snprintf(out, size, "%s/%s", cwd, path);
    else
        len = -1;
    if (len < 0 || (size_t)len >= size) {
        fprintf(stderr, "s2w-webots: cannot find the full path of %s\n", path);
        return false;
    }
    snprintf(folder, sizeof folder, "%s", out);
    slash = strrchr(folder, '/');
    if (slash == folder)
        slash[1] = '\0';
    else
        *slash = '\0';
    if (stat(folder, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "s2w-webots: there is no folder %s for %s\n", folder, path);
        return false;
    }
    return true;
}

/* Whether `speed` is one of the director's. */
static bool known_speed(int speed) {
    for (int k = 0; k < S2W_WEBOTS_SPEEDS; k++)
        if (s2w_webots_speeds[k] == speed)
            return true;
    return false;
}

/*
 * If the replay holds a finished match, waits up to HEADER_WAIT_SECONDS for
 * s2w --match to start recording a new one over it: following, the world must
 * be made from the match being played, not the one before. False if none
 * comes.
 */
static bool wait_for_new_match(const char *replay) {
    struct timespec pause = {0, 100000000};
    struct stat first, now;
    static S2wWebotsReplay old; /* large */
    char error[1024];

    if (stat(replay, &first) != 0 || s2w_webots_load(replay, &old, error, sizeof error) != 0 ||
        !old.ended)
        return true;
    printf("s2w-webots: %s holds a finished match; waiting for s2w --match to record a new one "
           "over it\n", replay);
    fflush(stdout);
    for (int tenths = 0; tenths < HEADER_WAIT_SECONDS * 10; tenths++) {
        nanosleep(&pause, NULL);
        if (stat(replay, &now) != 0 || now.st_ino != first.st_ino || now.st_size < first.st_size)
            return true;
    }
    return false;
}

/* Waits up to HEADER_WAIT_SECONDS for the replay's first line; false if it never comes. */
static bool wait_for_header(const char *replay) {
    struct timespec pause = {0, 100000000};

    for (int tenths = 0; !s2w_webots_header_written(replay); tenths++) {
        if (tenths == HEADER_WAIT_SECONDS * 10)
            return false;
        if (tenths == 0) {
            printf("s2w-webots: waiting for s2w --match to start writing %s\n", replay);
            fflush(stdout);
        }
        nanosleep(&pause, NULL);
    }
    return true;
}

int main(int argc, char **argv) {
    const char *replay = NULL, *out = NULL, *director = NULL, *movie = NULL, *animation = NULL;
    char dir[PATH_MAX], absolute[PATH_MAX], film[PATH_MAX], error[1024], *end;
    S2wWebotsPlay play = {false, 0, false, NULL, NULL};
    S2wWebotsScene scene;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            fputs(usage, stdout);
            return 0;
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strcmp(argv[i], "--follow") == 0) {
            play.follow = true;
        } else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            play.speed = (int)strtol(argv[++i], &end, 10);
            if (*end != '\0' || !known_speed(play.speed)) {
                fprintf(stderr, "s2w-webots: the speed must be 2, 5, 10, 20, 50 or 100 rounds a "
                        "second\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--readings") == 0) {
            play.readings = true;
        } else if (strcmp(argv[i], "--movie") == 0 && i + 1 < argc) {
            movie = argv[++i];
        } else if (strcmp(argv[i], "--animation") == 0 && i + 1 < argc) {
            animation = argv[++i];
        } else if (strcmp(argv[i], "--director") == 0 && i + 1 < argc) {
            director = argv[++i];
        } else if (argv[i][0] != '-' && replay == NULL) {
            replay = argv[i];
        } else {
            return bad_usage();
        }
    }
    if (replay == NULL)
        return bad_usage();
    if (movie != NULL && animation != NULL) {
        fprintf(stderr, "s2w-webots: record a movie or an animation, not both at once\n");
        return 2;
    }
    if (play.follow && (movie != NULL || animation != NULL)) {
        fprintf(stderr, "s2w-webots: only a finished match can be recorded; leave out "
                "--follow\n");
        return 2;
    }
    if (movie != NULL && !recording_path(movie, ".mp4", film, sizeof film))
        return 1;
    if (animation != NULL && !recording_path(animation, ".html", film, sizeof film))
        return 1;
    if (movie != NULL)
        play.movie = film;
    if (animation != NULL)
        play.animation = film;
    if (play.follow && !wait_for_new_match(replay)) {
        fprintf(stderr, "s2w-webots: %s still holds a finished match after %d seconds; to watch "
                "it, leave out --follow\n", replay, HEADER_WAIT_SECONDS);
        return 1;
    }
    if (play.follow && !wait_for_header(replay)) {
        fprintf(stderr, "s2w-webots: %s has no whole first line after %d seconds; start "
                "s2w --match --record %s first\n", replay, HEADER_WAIT_SECONDS, replay);
        return 1;
    }
    if (s2w_webots_read_replay(replay, &scene, error, sizeof error) != 0) {
        fprintf(stderr, "s2w-webots: %s\n", error);
        return 1;
    }
    if (out == NULL) {
        s2w_webots_default_dir(replay, dir, sizeof dir);
        out = dir;
    }
    /* The director runs in its own folder, so it is given the full path. */
    if (realpath(replay, absolute) == NULL) {
        fprintf(stderr, "s2w-webots: cannot find the full path of %s\n", replay);
        return 1;
    }
    if (director == NULL && S2W_DEFAULT_DIRECTOR[0] != '\0' &&
        access(S2W_DEFAULT_DIRECTOR, X_OK) == 0)
        director = S2W_DEFAULT_DIRECTOR;
    if (s2w_webots_write_project(out, &scene, absolute, &play, director, error,
                                 sizeof error) != 0) {
        fprintf(stderr, "s2w-webots: %s\n", error);
        return 1;
    }
    printf("s2w-webots: wrote %s/worlds/match.wbt%s\n", out,
           play.follow ? ", whose director follows the replay as it is written" : "");
    if (director == NULL)
        printf("s2w-webots: no director to copy (Webots was not found when this was built); "
               "Webots will show the robots where they start\n");
    else if (play.movie != NULL || play.animation != NULL)
        printf("s2w-webots: to record %s, run the world, for example with\n"
               "  webots/run-webots.sh --batch --mode=fast --minimize%s %s/worlds/match.wbt\n"
               "the director quits Webots once it is written\n", film,
               play.animation != NULL ? " --no-rendering" : "", out);
    return 0;
}
