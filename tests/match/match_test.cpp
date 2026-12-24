/*
 * Match tests (Milestones 3 and 4): the robot link protocol, the settings
 * file, and real ESP32-C3 firmware (firmware/examples, firmware/tests)
 * driving robots in the world through the emulator: alone and in pairs, with
 * energy, run at once or in turn. The firmware tests skip if QEMU or the
 * firmware is not built.
 *
 * `match_tests NAME` runs one test; with no argument each runs in its own
 * child process.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include "s2w/emu/flash_image.h"
#include "s2w/match/config.h"
#include "s2w/match/match.h"
#include "s2w/sim/agents.h"
#include "test.h"
#include "scratch.h"

/* bwrap's path, or NULL where the sandbox cannot work (set once in main). */
static const char *sandbox;

/* ---- the link protocol, no emulator ------------------------------------ */

static void read_text(S2wLinkReader *r, const char *text, S2wRequests *q) {
    s2w_link_read(r, text, strlen(text), q);
}

TEST(link_reads_each_request) {
    S2wLinkReader r;
    S2wRequests q;

    s2w_link_reader_init(&r);
    s2w_requests_clear(&q);
    read_text(&r, "HELLO 1\nSENSE\nABILITY 3 9\nMOVE 2 41\n", &q);
    CHECK(q.hello);
    CHECK_EQ(q.hello_version, 1);
    CHECK(q.sense);
    CHECK(q.ability);
    CHECK_EQ(q.ability_value, 3);
    CHECK_EQ(q.ability_seq, 9);
    CHECK(q.move);
    CHECK_EQ(q.move_value, 2);
    CHECK_EQ(q.move_seq, 41);
    CHECK_EQ(q.lines, 4);
    CHECK_EQ(q.bad_lines, 0);
}

/* A line counts in the round its newline arrives; CRLF is fine. */
TEST(link_joins_lines_split_across_rounds) {
    S2wLinkReader r;
    S2wRequests q;

    s2w_link_reader_init(&r);
    s2w_requests_clear(&q);
    read_text(&r, "MOVE 0 ", &q);
    CHECK(!q.move);
    CHECK_EQ(q.lines, 0);

    s2w_requests_clear(&q);
    read_text(&r, "7\r\nSEN", &q);
    CHECK(q.move);
    CHECK_EQ(q.move_seq, 7);
    CHECK(!q.sense);

    s2w_requests_clear(&q);
    read_text(&r, "SE\n", &q);
    CHECK(q.sense);
    CHECK(!q.move);
}

TEST(link_counts_bad_and_overlong_lines) {
    static const char *const bad[] = {
        "move 0 1",           /* lower case */
        "MOVE 0",             /* missing seq */
        "MOVE 0 1 2",         /* extra field */
        "MOVE  0 1",          /* two spaces */
        "MOVE -1 1",          /* not a number */
        "MOVE 0 65536",       /* seq out of range */
        "MOVE 99999999999 1", /* more than 32 bits */
        "SENSE 1",
        "SENSEX",
        "HELLO",
        "",
        "READY reason=1 boots=1",
    };
    S2wLinkReader r;
    S2wRequests q;
    char too_long[S2W_LINK_LINE_MAX + 7];

    s2w_link_reader_init(&r);
    s2w_requests_clear(&q);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        read_text(&r, bad[i], &q);
        read_text(&r, "\n", &q);
    }
    CHECK_EQ(q.bad_lines, sizeof bad / sizeof bad[0]);
    CHECK(!q.move && !q.sense && !q.hello && !q.ability);

    /* An overlong line is dropped whole: its tail is not read as a line of its own. */
    memset(too_long, 'x', S2W_LINK_LINE_MAX);
    memcpy(too_long + S2W_LINK_LINE_MAX, "SENSE\n", 7);
    s2w_requests_clear(&q);
    read_text(&r, too_long, &q);
    CHECK_EQ(q.lines, 1);
    CHECK_EQ(q.bad_lines, 1);
    CHECK(!q.sense);
    read_text(&r, "SENSE\n", &q);
    CHECK(q.sense); /* the reader recovered at the newline */
}

TEST(link_last_move_counts_and_hello_cancels_earlier_requests) {
    S2wLinkReader r;
    S2wRequests q;

    s2w_link_reader_init(&r);
    s2w_requests_clear(&q);
    read_text(&r, "MOVE 2 1\nMOVE 3 2\n", &q);
    CHECK_EQ(q.move_value, 3);
    CHECK_EQ(q.move_seq, 2);
    CHECK_EQ(q.moves, 2);

    /* Requests before a HELLO came from before a reboot. */
    s2w_requests_clear(&q);
    read_text(&r, "SENSE\nMOVE 0 5\nABILITY 1 1\nHELLO 1\nSENSE\n", &q);
    CHECK(q.hello);
    CHECK(q.sense);
    CHECK(!q.move);
    CHECK(!q.ability);
}

TEST(link_formats_info_and_status_lines) {
    static const char info_line[] = "I 3 200 15 9 4 2 2000 100000 100000000 1 50000 40000 10000\n";
    S2wLinkInfo info;
    S2wLinkStatus st;
    char line[160];

    memset(&info, 0, sizeof info);
    info.cell_mm = 200;
    info.width = 15;
    info.height = 9;
    info.move_rounds = 4;
    info.turn_rounds = 2;
    info.range_mm = 2000;
    info.ticks_per_round = 100000;
    info.energy.battery = 100000000;
    info.energy.per_instruction = 1;
    info.energy.per_move = 50000;
    info.energy.per_turn = 40000;
    info.energy.per_reading = 10000;
    CHECK_EQ(s2w_link_format_info(&info, line, sizeof line), strlen(info_line));
    CHECK_MSG(strcmp(line, info_line) == 0, "%s", line);

    memset(&st, 0, sizeof st);
    st.round = 12;
    st.motion = S2W_TURNING;
    st.battery = 99012345;
    st.instructions = 11004;
    st.move_seq = 65535;
    st.move_result = S2W_RESULT_BUMPED;
    st.ability_seq = 3;
    st.ability_result = S2W_RESULT_UNAVAILABLE;
    s2w_link_format_status(&st, line, sizeof line);
    CHECK_MSG(strcmp(line, "R 12 2 0 99012345 11004 65535 3 3 7\n") == 0, "%s", line);

    st.battery = -1; /* no battery */
    s2w_link_format_status(&st, line, sizeof line);
    CHECK_MSG(strcmp(line, "R 12 2 0 -1 11004 65535 3 3 7\n") == 0, "%s", line);
    st.battery = 99012345;

    st.at_station = true;
    st.has_sensors = true;
    st.sensors.front_mm = 100;
    st.sensors.right_mm = S2W_NO_READING;
    st.sensors.back_mm = 0;
    st.sensors.left_mm = 1999;
    st.sensors.radar_mm = 2828;
    s2w_link_format_status(&st, line, sizeof line);
    CHECK_MSG(strcmp(line, "R 12 2 1 99012345 11004 65535 3 3 7 100 -1 0 1999 2828\n") == 0,
              "%s", line);

    /* Too small a buffer gives 0, never a cut line. */
    CHECK_EQ(s2w_link_format_status(&st, line, 40), 0);
    CHECK_EQ(s2w_link_format_info(&info, line, 10), 0);
}

TEST(link_formats_ability_and_hack_lines) {
    S2wWorldConfig wc;
    S2wHackReport h;
    char line[160];

    s2w_world_config_init(&wc);
    s2w_link_format_ability(S2W_SPEAKER, &wc.ability[S2W_SPEAKER], line, sizeof line);
    CHECK_MSG(strcmp(line, "A 1 1 500000 10000 80 20 1000 0 0\n") == 0, "%s", line);
    s2w_link_format_ability(S2W_HAMMER, &wc.ability[S2W_HAMMER], line, sizeof line);
    CHECK_MSG(strcmp(line, "A 3 1 200000 5000 40 60 0 200 0\n") == 0, "%s", line);
    wc.ability[S2W_JAMMER].enabled = false;
    s2w_link_format_ability(S2W_JAMMER, &wc.ability[S2W_JAMMER], line, sizeof line);
    CHECK_MSG(strcmp(line, "A 2 0 1000000 10000 100 30 0 400 0\n") == 0, "%s", line);

    /* The longest possible A line fits the SDK's 160-byte line. */
    wc.ability[S2W_HAMMER].energy = INT32_MAX;
    wc.ability[S2W_HAMMER].compute = INT32_MAX;
    wc.ability[S2W_HAMMER].cooldown = 1000000;
    wc.ability[S2W_HAMMER].rounds = 1000000;
    wc.ability[S2W_HAMMER].range_mm = INT32_MAX;
    wc.ability[S2W_HAMMER].percent = 100000;
    wc.ability[S2W_HAMMER].self_percent = 100000;
    CHECK(s2w_link_format_ability(S2W_HAMMER, &wc.ability[S2W_HAMMER], line, sizeof line) < 100);

    memset(&h, 0, sizeof h);
    h.round = 7;
    h.found = true;
    h.ahead = -3;
    h.right = 12;
    h.heading = 3;
    s2w_link_format_hack(&h, line, sizeof line);
    CHECK_MSG(strcmp(line, "H 1 -3 12 3\n") == 0, "%s", line);
    h.found = false;
    h.ahead = h.right = h.heading = 0;
    s2w_link_format_hack(&h, line, sizeof line);
    CHECK_MSG(strcmp(line, "H 0 0 0 0\n") == 0, "%s", line);
    CHECK_EQ(s2w_link_format_hack(&h, line, 5), 0);
}

/* ---- the settings file, no emulator ------------------------------------ */

/* The settings written as TOML, for comparing two configs. */
static std::vector<char> settings_text(const S2wMatchConfig *c) {
    std::vector<char> text;

    s2w_match_config_format(c, &text);
    text.push_back('\0');
    return text;
}

static bool same_settings(const S2wMatchConfig *a, const S2wMatchConfig *b) {
    return strcmp(settings_text(a).data(), settings_text(b).data()) == 0;
}

static int parse_text(S2wMatchConfig *c, const char *text, char *error, size_t size) {
    return s2w_match_config_parse(c, text, strlen(text), "test.toml", error, size);
}

/* configs/default.toml sets every key, each to its built-in default. */
TEST(default_settings_file_matches_the_built_in_defaults) {
    static const char path[] = S2W_SOURCE_DIR "/configs/default.toml";
    S2wMatchConfig defaults;
    S2wMatchConfig loaded;
    std::vector<char> written;
    std::vector<char> file(1, '\n');
    char error[512];
    char buffer[4096];
    FILE *f;
    size_t n;

    s2w_match_config_init(&defaults);
    s2w_match_config_init(&loaded);
    CHECK_MSG(s2w_match_config_load(&loaded, path, error, sizeof error) == 0, "%s", error);
    CHECK(same_settings(&defaults, &loaded));

    f = fopen(path, "r");
    CHECK(f != NULL);
    while ((n = fread(buffer, 1, sizeof buffer, f)) > 0)
        file.insert(file.end(), buffer, buffer + n);
    fclose(f);
    file.push_back('\0');
    written = settings_text(&defaults);
    for (const char *line = written.data(); *line != '\0'; line = strchr(line, '\n') + 1) {
        char key[80];

        if (sscanf(line, "%79[a-z_] = ", key) == 1 && strstr(line, " = ") != NULL) {
            char wanted[96];

            snprintf(wanted, sizeof wanted, "\n%s = ", key);
            CHECK_MSG(strstr(file.data(), wanted) != NULL, "configs/default.toml lacks %s", key);
        }
    }
}

TEST(settings_file_overrides_only_what_it_sets) {
    static const char text[] =
        "# a comment\n"
        "\n"
        "[energy]\n"
        "initial_battery = 5_000  # a comment after a value\n"
        "  [maze]  \n"
        "width = 9\r\n"
        "height=+11\n"
        "[simulation]\n"
        "seed = 18446744073709551615\n"
        "[jammer]\n"
        "enabled = false\n"
        "[hammer]\n"
        "victim_slowdown_percent = 300\n"
        "[hacker]\n"
        "enabled = true # already on\n";
    S2wMatchConfig c;
    S2wMatchConfig expected;
    S2wMatchConfig again;
    std::vector<char> written;
    char error[512];

    s2w_match_config_init(&c);
    CHECK_MSG(parse_text(&c, text, error, sizeof error) == 0, "%s", error);
    s2w_match_config_init(&expected);
    expected.world.energy.battery = 5000;
    expected.world.maze.width = 9;
    expected.world.maze.height = 11;
    expected.seed = UINT64_MAX;
    expected.world.ability[S2W_JAMMER].enabled = false;
    expected.world.ability[S2W_HAMMER].percent = 300;
    CHECK(same_settings(&c, &expected));

    /* What the writer writes loads back to the same settings. */
    written = settings_text(&c);
    s2w_match_config_init(&again);
    CHECK_MSG(parse_text(&again, written.data(), error, sizeof error) == 0, "%s", error);
    CHECK(same_settings(&c, &again));
}

TEST(settings_file_errors_name_the_line) {
    static const struct {
        const char *text;
        const char *expected;
    } cases[] = {
        {"[simulation]\nseed = 1\nseed = 2\n", "test.toml:3: seed is set twice"},
        {"[maze]\n[simulation]\n[maze]\n", "test.toml:3: table [maze] appears twice"},
        {"[nothing]\n", "test.toml:1: unknown table [nothing]"},
        {"[maze]\n\ncolour = 3\n", "test.toml:3: unknown key colour in [maze]"},
        {"seed = 1\n", "outside any table"},
        {"[energy]\nmotor_energy_per_move = 0.5\n", "whole numbers only"},
        {"[energy]\nmotor_energy_per_move = 5e4\n", "whole numbers only"},
        {"[energy]\ninitial_battery = -1\n", "must not be negative"},
        {"[energy]\ninitial_battery = 2147483648\n", "between 0 and 2147483647"},
        {"[maze]\nwidth = 256\n", "width must be between 3 and 255"},
        {"[maze]\nwidth = \"9\"\n", "not a string"},
        {"[maze]\nwidth = true\n", "a whole number is expected"},
        {"[maze]\nwidth = 0x10\n", "in decimal"},
        {"[maze]\nwidth = 010\n", "in decimal"},
        {"[maze]\nwidth = 1__0\n", "underscore"},
        {"[maze]\nwidth = 10_\n", "underscore"},
        {"[maze]\nwidth = 10 11\n", "nothing but a comment"},
        {"[maze]\nwidth\n", "= is expected"},
        {"[maze\n", "] is expected"},
        {"[[maze]]\n", "arrays of tables"},
        {"[simulation]\nround_duration_ms = 50\n", "round_duration_ms cannot be set"},
        {"[simulation]\nseed = 18446744073709551616\n", "too large"},
        {"[speaker]\nenabled = 1\n", "true or false is expected"},
        {"[speaker]\nenabled = truely\n", "true or false is expected"},
        {"[hammer]\ncooldown_rounds = 0\n", "between 1 and 1000000"},
        {"[jammer]\nenergy_per_use = 5\n", "unknown key energy_per_use in [jammer]"},
        {"[hacker]\nrange_mm = 5\n", "unknown key range_mm in [hacker]"},
    };
    S2wMatchConfig c;
    S2wMatchConfig defaults;
    char error[512];

    s2w_match_config_init(&defaults);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        s2w_match_config_init(&c);
        error[0] = '\0';
        CHECK_MSG(parse_text(&c, cases[i].text, error, sizeof error) != 0, "accepted: %s",
                  cases[i].text);
        CHECK_MSG(strstr(error, cases[i].expected) != NULL, "%s: got \"%s\"", cases[i].text,
                  error);
    }

    /* A file with an error changes nothing, not even the keys before the error. */
    s2w_match_config_init(&c);
    CHECK(parse_text(&c, "[maze]\nwidth = 9\nheight = 1000\n", error, sizeof error) != 0);
    CHECK(same_settings(&c, &defaults));
    CHECK(s2w_match_config_load(&c, "/nonexistent/s2w.toml", error, sizeof error) != 0);
    CHECK(strstr(error, "/nonexistent/s2w.toml") != NULL);
}

/* ---- firmware in the emulator ------------------------------------------ */

typedef enum {
    PROBE,
    WALL_FOLLOWER,
    EXPLORER,
    SABOTEUR,
    SDK_CHECK,
    ABILITY_CHECK,
    HOG,
    FIRMWARE_COUNT
} FirmwareId;

static const char *const firmware_elf[FIRMWARE_COUNT] = {
    S2W_SOURCE_DIR "/firmware/examples/m1_probe/build/m1_probe.elf",
    S2W_SOURCE_DIR "/firmware/examples/wall_follower/build/wall_follower.elf",
    S2W_SOURCE_DIR "/firmware/examples/explorer/build/explorer.elf",
    S2W_SOURCE_DIR "/firmware/examples/saboteur/build/saboteur.elf",
    S2W_SOURCE_DIR "/firmware/tests/sdk_check/build/sdk_check.elf",
    S2W_SOURCE_DIR "/firmware/tests/ability_check/build/ability_check.elf",
    S2W_SOURCE_DIR "/firmware/tests/hog/build/hog.elf",
};

/* Flash images built in main(), shared by the forked tests; "" if not available. */
static char firmware_flash[FIRMWARE_COUNT][PATH_MAX];
static char firmware_missing[FIRMWARE_COUNT][PATH_MAX + 64];

static void build_images(void) {
    for (int i = 0; i < FIRMWARE_COUNT; i++) {
        S2wImageInputs in;
        char name[32];
        char error[8192];

        if (access(S2W_DEFAULT_QEMU, X_OK) != 0) {
            snprintf(firmware_missing[i], sizeof firmware_missing[i],
                     "no QEMU at %s; run emulator/qemu/build.sh", S2W_DEFAULT_QEMU);
            continue;
        }
        if (access(firmware_elf[i], R_OK) != 0) {
            snprintf(firmware_missing[i], sizeof firmware_missing[i],
                     "%s is not built; run scripts/build-firmware.sh", firmware_elf[i]);
            continue;
        }
        snprintf(name, sizeof name, "firmware-%d.bin", i);
        scratch_path(firmware_flash[i], sizeof firmware_flash[i], name);
        in.app_elf = firmware_elf[i];
        in.bootloader = S2W_DEFAULT_BOOTLOADER;
        in.partition_table = S2W_DEFAULT_PARTITION_TABLE;
        in.python = S2W_DEFAULT_ESPTOOL_PYTHON;
        if (s2w_build_flash_image(&in, firmware_flash[i], error, sizeof error) != 0) {
            snprintf(firmware_missing[i], sizeof firmware_missing[i], "no flash image for %s",
                     firmware_elf[i]);
            printf("note: %s: %s\n", firmware_elf[i], error);
            firmware_flash[i][0] = '\0';
        }
    }
}

/* The flash image of `id`; skips the test if it cannot be had. */
static const char *flash_of(FirmwareId id) {
    if (firmware_flash[id][0] == '\0')
        SKIP("%s", firmware_missing[id]);
    return firmware_flash[id];
}

/* One robot running `id` in a size x size maze. */
static S2wMatchConfig match_config(FirmwareId id, uint64_t seed, int size, int loops) {
    S2wMatchConfig c;

    s2w_match_config_init(&c);
    c.seed = seed;
    c.world.maze.width = size;
    c.world.maze.height = size;
    c.world.maze.loop_percent = loops;
    c.flash[0] = flash_of(id);
    c.robot_count = 1;
    c.max_rounds = 4000;
    c.emu.qemu = S2W_DEFAULT_QEMU;
    c.emu.rom_dir = S2W_DEFAULT_ROM_DIR;
    c.emu.bwrap = sandbox;
    return c;
}

/* Two robots: `first` in slot 0, `second` in slot 1. */
static S2wMatchConfig match_config2(FirmwareId first, FirmwareId second, uint64_t seed, int size,
                                    int loops) {
    S2wMatchConfig c = match_config(first, seed, size, loops);

    c.flash[1] = flash_of(second);
    c.robot_count = 2;
    return c;
}

/* Matches still open, so that a failed CHECK still stops their QEMUs at exit. */
static std::vector<S2wMatch *> live_matches;

static void close_match(S2wMatch *m) {
    for (size_t i = 0; i < live_matches.size(); i++)
        if (live_matches[i] == m) {
            live_matches.erase(live_matches.begin() + (long)i);
            break;
        }
    s2w_match_close(m);
}

static void close_live_matches(void) {
    while (!live_matches.empty())
        close_match(live_matches.back());
}

static S2wMatch *open_match(const S2wMatchConfig *c) {
    static bool registered;
    char error[2048];
    S2wMatch *m;

    if (!registered) {
        atexit(close_live_matches);
        registered = true;
    }
    m = s2w_match_open(c, error, sizeof error);
    CHECK_MSG(m != NULL, "%s", error);
    live_matches.push_back(m);
    return m;
}

/* Plays one round (or boots) and fails the test if the emulator failed. */
static void play(S2wMatch *m, S2wMatchRound *log, bool boot) {
    int rc = boot ? s2w_match_boot(m, log) : s2w_match_round(m, log);

    CHECK_MSG(rc == S2W_MATCH_OK, "round %" PRIu32 ": %s", log->round, s2w_match_error(m));
}

/* The cells a robot passed through, in order (a new entry for each move). */
typedef std::vector<S2wPose> Path;

static void note_cell(Path *path, const S2wRobot *r) {
    if (path->empty() || path->back().x != r->pose.x || path->back().y != r->pose.y)
        path->push_back(r->pose);
}

/* Firmware: plays the whole match, recording robot 0's path. */
static void play_firmware(const S2wMatchConfig *c, Path *path, S2wRobot *end) {
    static S2wMatchRound log;
    S2wMatch *m = open_match(c);

    play(m, &log, true);
    CHECK_MSG(log.robot[0].requests.hello, "no HELLO during the boot phase");
    note_cell(path, &s2w_match_world(m)->robot[0]);
    while (!s2w_match_over(m)) {
        play(m, &log, false);
        note_cell(path, &s2w_match_world(m)->robot[0]);
    }
    *end = s2w_match_world(m)->robot[0];
    close_match(m);
}

/* The native agent of the same name in the same world, recording its path. */
static void play_native(const S2wMatchConfig *c, bool explorer, Path *path, S2wRobot *end) {
    S2wWorldConfig wc = c->world;
    S2wWorld w;
    S2wExplorer ex;
    S2wWallFollower wf;
    char error[256];

    wc.robot_count = 1;
    wc.maze.seed = c->seed;
    CHECK_MSG(s2w_world_init(&w, &wc, error, sizeof error) == 0, "%s", error);
    s2w_explorer_init(&ex, wc.cell_mm, S2W_MAZE_MAX_SIDE, 8);
    s2w_wall_follower_init(&wf, wc.cell_mm, true);
    note_cell(path, &w.robot[0]);
    while (!s2w_world_all_finished(&w) && w.round < c->max_rounds) {
        S2wObservation o;
        S2wAction a;

        s2w_world_observe(&w, 0, &o);
        a = explorer ? s2w_explorer_act(&ex, &o) : s2w_wall_follower_act(&wf, &o);
        s2w_world_step(&w, &a, NULL);
        note_cell(path, &w.robot[0]);
    }
    *end = w.robot[0];
}

/*
 * The firmware is a C port of the native agent, so it must take the same
 * path. It sees everything one round late: it first asks for readings in
 * round 1 and gets them in round 2, while the native agent reads in round 1.
 * Noise matches too, since both read once per round from the same stream.
 */
static void check_same_as_native(FirmwareId id, uint64_t seed, int size, int loops) {
    S2wMatchConfig c = match_config(id, seed, size, loops);
    Path native;
    Path firmware;
    S2wRobot n;
    S2wRobot f;

    play_native(&c, id == EXPLORER, &native, &n);
    play_firmware(&c, &firmware, &f);
    CHECK_MSG(n.finished_round > 0, "seed %" PRIu64 ": the native agent did not arrive", seed);
    CHECK_MSG(f.finished_round == n.finished_round + 1,
              "seed %" PRIu64 ": firmware arrived in round %" PRId64 ", native in %" PRId64, seed,
              f.finished_round, n.finished_round);
    CHECK_EQ(f.moves, n.moves);
    CHECK_EQ(f.bumps, n.bumps);
    CHECK_EQ(firmware.size(), native.size());
    for (size_t i = 0; i < native.size(); i++)
        CHECK_MSG(firmware[i].x == native[i].x && firmware[i].y == native[i].y,
                  "seed %" PRIu64 ": step %zu differs", seed, i);
}

TEST(explorer_firmware_reaches_the_station_like_the_native_explorer) {
    for (uint64_t seed = 1; seed <= 4; seed++)
        check_same_as_native(EXPLORER, seed, 9, 10);
    check_same_as_native(EXPLORER, 5, 15, 30); /* default size, more loops */
}

TEST(wall_follower_firmware_reaches_the_station_like_the_native_one) {
    check_same_as_native(WALL_FOLLOWER, 1, 9, 0);
    check_same_as_native(WALL_FOLLOWER, 2, 12, 0);
}

/* ---- the SDK test firmware --------------------------------------------- */

/* A CHECK line the sdk_check firmware printed, and the round it appeared in. */
typedef struct {
    uint32_t round;
    char text[120];
} CheckLine;

typedef struct {
    std::vector<CheckLine> lines;
    std::vector<S2wSensors> sent;      /* readings sent, by round */
    std::vector<bool> has_sent;
    std::vector<int64_t> sent_battery; /* the R line's battery and instructions, by round */
    std::vector<uint64_t> sent_instructions;
    std::vector<uint64_t> executed;    /* instructions the firmware executed, by round */
    std::vector<bool> ran;             /* whether it ran: a hack can take a whole round */
    S2wPose start;
    S2wRobot end;
    S2wMatchRobotStats stats;
    uint32_t boot_hello_round;
} SdkRun;

/* Keeps the CHECK lines of one round's console output. */
static void collect(std::vector<CheckLine> *lines, uint32_t round, const S2wRound *report,
                    std::vector<char> *partial) {
    for (uint32_t i = 0; i < report->console_len; i++) {
        char c = report->console[i];

        if (c == '\r')
            continue; /* the ESP-IDF console ends lines with CRLF */
        if (c != '\n') {
            partial->push_back(c);
            continue;
        }
        partial->push_back('\0');
        if (strncmp(partial->data(), "CHECK ", 6) == 0) {
            CheckLine line;

            line.round = round;
            snprintf(line.text, sizeof line.text, "%s", partial->data() + 6);
            lines->push_back(line);
        }
        partial->clear();
    }
}

/* The battery and instruction count on the R line a robot was sent. */
static void read_status_line(const S2wRobotRound *r, int64_t *battery, uint64_t *instructions) {
    const char *line = r->input;

    if (strncmp(line, "R ", 2) != 0) {
        line = strstr(r->input, "\nR ");
        CHECK_MSG(line != NULL, "no R line in: %s", r->input);
        line++;
    }
    CHECK_MSG(sscanf(line, "R %*u %*d %*d %" SCNd64 " %" SCNu64, battery, instructions) == 2,
              "%s", line);
}

static void run_sdk_check(SdkRun *run, uint32_t rounds) {
    static S2wMatchRound log;
    S2wMatchConfig c = match_config(SDK_CHECK, 5, 15, 10);
    std::vector<char> partial;
    S2wMatch *m;

    c.max_rounds = rounds;
    m = open_match(&c);
    run->start = s2w_match_world(m)->robot[0].pose;
    run->sent.resize(rounds + 1);
    run->has_sent.assign(rounds + 1, false);
    run->sent_battery.assign(rounds + 1, 0);
    run->sent_instructions.assign(rounds + 1, 0);
    run->executed.assign(rounds + 1, 0);
    run->ran.assign(rounds + 1, false);
    play(m, &log, true);
    collect(&run->lines, 0, log.robot[0].report, &partial);
    while (!s2w_match_over(m)) {
        play(m, &log, false);
        run->ran[log.round] = log.robot[0].ran;
        if (!log.robot[0].ran)
            continue;
        collect(&run->lines, log.round, log.robot[0].report, &partial);
        run->has_sent[log.round] = log.robot[0].sent_sensors;
        run->sent[log.round] = log.robot[0].sensors;
        read_status_line(&log.robot[0], &run->sent_battery[log.round],
                         &run->sent_instructions[log.round]);
        run->executed[log.round] = log.robot[0].report->instructions;
    }
    run->end = s2w_match_world(m)->robot[0];
    s2w_match_robot_stats(m, 0, &run->stats);
    close_match(m);
}

/* The n-th CHECK line starting with `word`, or NULL. */
static const CheckLine *find(const std::vector<CheckLine> *lines, const char *word, int n) {
    size_t len = strlen(word);

    for (size_t i = 0; i < lines->size(); i++)
        if (strncmp((*lines)[i].text, word, len) == 0 && (*lines)[i].text[len] == ' ' && n-- == 0)
            return &(*lines)[i];
    return NULL;
}

/* Every SEEN line must equal the readings the host sent in that round. */
static int check_seen_lines(const SdkRun *run, uint32_t from, uint32_t to) {
    int count = 0;

    for (size_t i = 0; i < run->lines.size(); i++) {
        uint32_t round;
        int32_t v[5];
        const S2wSensors *s;

        if (sscanf(run->lines[i].text, "SEEN %" SCNu32 " %" SCNd32 " %" SCNd32 " %" SCNd32
                   " %" SCNd32 " %" SCNd32, &round, &v[0], &v[1], &v[2], &v[3], &v[4]) != 6)
            continue;
        if (round < from || round > to)
            continue;
        CHECK_MSG(round == run->lines[i].round, "SEEN for round %" PRIu32 " printed in %" PRIu32,
                  round, run->lines[i].round);
        CHECK_MSG(run->has_sent[round], "no readings were sent in round %" PRIu32, round);
        s = &run->sent[round];
        CHECK_MSG(v[0] == s->front_mm && v[1] == s->right_mm && v[2] == s->back_mm &&
                      v[3] == s->left_mm && v[4] == s->radar_mm,
                  "round %" PRIu32 ": firmware saw %s", round, run->lines[i].text);
        count++;
    }
    return count;
}

/*
 * Every STATUS line must show the battery the host sent in that round, and
 * as the previous round's instructions what the firmware really executed in
 * the last round it ran in.
 */
static int check_status_lines(const SdkRun *run, uint32_t from, uint32_t to) {
    int count = 0;

    for (size_t i = 0; i < run->lines.size(); i++) {
        uint32_t round;
        int64_t battery;
        uint64_t last;

        if (sscanf(run->lines[i].text, "STATUS %" SCNu32 " %" SCNd64 " %" SCNu64, &round,
                   &battery, &last) != 3 || round < from || round > to)
            continue;
        CHECK_EQ(round, run->lines[i].round);
        CHECK_MSG(battery == run->sent_battery[round] && battery > 0,
                  "round %" PRIu32 ": firmware saw battery %" PRId64 ", host sent %" PRId64,
                  round, battery, run->sent_battery[round]);
        CHECK_EQ(last, run->sent_instructions[round]);
        uint32_t before = round - 1;

        while (before > 0 && !run->ran[before])
            before--;
        CHECK_EQ(last, before > 0 ? run->executed[before] : 0);
        count++;
    }
    return count;
}

TEST(sdk_reports_exactly_what_the_host_sent_and_decided) {
    static const int ability_results[] = {
        S2W_RESULT_MISSED,   /* HAMMER: alone in the maze */
        S2W_RESULT_NONE,     /* ABILITY_NONE */
        S2W_RESULT_COOLDOWN, /* HAMMER again */
        S2W_RESULT_INVALID,  /* no such ability */
        S2W_RESULT_OK,       /* HACKER */
    };
    S2wMatchConfig mc;
    const S2wWorldConfig *wc = &mc.world;
    SdkRun run;
    const CheckLine *l;
    char expect[120];
    /* At the defaults a hack takes a whole round: the firmware skips the next one. */
    bool hack_skips;

    run_sdk_check(&run, 16);
    s2w_match_config_init(&mc);
    hack_skips = (uint64_t)wc->ability[S2W_HACKER].compute == mc.round_ticks;

    l = find(&run.lines, "BOOT", 0);
    CHECK_MSG(l != NULL && strcmp(l->text, "BOOT 1") == 0, "no BOOT 1");
    l = find(&run.lines, "INFO", 0);
    CHECK(l != NULL);
    CHECK_MSG(strcmp(l->text, "INFO 200 15 15 4 2 2000 100000 100000000 1 50000 25000 10000") == 0,
              "%s", l->text);
    CHECK_EQ(l->round, 1); /* robot_init() returns in round 1 */

    /* Two moves in one round: the last (TURN_RIGHT) counted. Then BUSY, INVALID. */
    l = find(&run.lines, "MOVE", 0);
    snprintf(expect, sizeof expect, "MOVE %" PRIu32 " 1", l->round);
    CHECK_MSG(strcmp(l->text, expect) == 0, "%s", l->text);
    CHECK(strstr(find(&run.lines, "MOVE", 1)->text, " 2") != NULL);
    CHECK(strstr(find(&run.lines, "MOVE", 2)->text, " 5") != NULL);
    CHECK_EQ(run.end.pose.dir, s2w_dir_right(run.start.dir));
    CHECK(run.end.pose.x == run.start.x && run.end.pose.y == run.start.y);

    /* The ability settings, as the host sent them on the A lines. */
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        char line[100]; /* an A line is shorter (link_formats_ability_and_hack_lines) */

        s2w_link_format_ability(a, &wc->ability[a], line, sizeof line);
        line[strlen(line) - 1] = '\0';
        snprintf(expect, sizeof expect, "ABILITYINFO %s", line + 2);
        l = find(&run.lines, "ABILITYINFO", a - 1);
        CHECK_MSG(l != NULL && strcmp(l->text, expect) == 0, "%s", l ? l->text : expect);
    }

    /*
     * Each verdict in the first round the firmware runs after the request:
     * one round apart, but for a hack that takes a whole round.
     */
    for (int i = 0; i < 5; i++) {
        l = find(&run.lines, "ABILITY", i);
        CHECK_MSG(l != NULL, "no verdict for ability request %d", i);
        snprintf(expect, sizeof expect, "ABILITY %" PRIu32 " %d", l->round, ability_results[i]);
        CHECK_MSG(strcmp(l->text, expect) == 0, "%s", l->text);
        if (i > 0) {
            uint32_t asked = find(&run.lines, "ABILITY", i - 1)->round;
            bool skipped = i == 4 && hack_skips;

            CHECK_EQ(l->round, asked + (skipped ? 2 : 1));
            CHECK_EQ(run.ran[asked + 1], !skipped);
        }
    }
    /* The station's answer comes with the verdict: nobody else in the maze. */
    l = find(&run.lines, "HACK", 0);
    snprintf(expect, sizeof expect, "HACK %" PRIu32 " 0 0 0 0",
             find(&run.lines, "ABILITY", 4)->round);
    CHECK_MSG(l != NULL && strcmp(l->text, expect) == 0, "%s", l ? l->text : "no HACK line");
    CHECK_EQ(run.end.used[S2W_HAMMER], 1);
    CHECK_EQ(run.end.used[S2W_HACKER], 1);
    CHECK_EQ(run.end.landed[S2W_HAMMER], 0);
    CHECK_EQ(run.end.energy.abilities, wc->ability[S2W_HAMMER].energy +
                                           wc->ability[S2W_HACKER].energy +
                                           (wc->ability[S2W_HAMMER].compute +
                                            wc->ability[S2W_HACKER].compute) *
                                               wc->energy.per_instruction);
    CHECK_EQ(run.stats.abilities, 5);

    CHECK(check_seen_lines(&run, 1, 16) >= 5);
    CHECK_EQ(check_status_lines(&run, 1, 16), check_seen_lines(&run, 1, 16));
    CHECK_EQ(run.stats.hellos, 1);
    CHECK_EQ(run.stats.protocol, S2W_LINK_VERSION);
    CHECK_EQ(run.stats.bad_lines, 0);
}

TEST(robot_rejoins_the_match_after_a_reboot) {
    SdkRun run;
    const CheckLine *restart;
    const CheckLine *boot2;
    int after;

    run_sdk_check(&run, 60);
    restart = NULL;
    for (size_t i = 0; i < run.lines.size(); i++)
        if (strcmp(run.lines[i].text, "RESTARTING") == 0)
            restart = &run.lines[i];
    CHECK_MSG(restart != NULL, "the firmware never restarted");
    boot2 = find(&run.lines, "BOOT", 1);
    CHECK_MSG(boot2 != NULL && strcmp(boot2->text, "BOOT 2") == 0, "no BOOT 2");
    CHECK(boot2->round > restart->round);
    CHECK(find(&run.lines, "INFO", 1) != NULL); /* the host answered the second HELLO */

    CHECK_EQ(run.stats.guest_resets, 1);
    CHECK_EQ(run.stats.hellos, 2);
    after = check_seen_lines(&run, boot2->round, 60);
    CHECK_MSG(after >= 20, "only %d readings after the reboot", after);
}

/* ---- robustness and reproducibility ------------------------------------ */

/*
 * The M1 probe firmware does not use the SDK: it answers every R line with an
 * error message. The match goes on; the robot never moves.
 */
TEST(firmware_that_ignores_the_protocol_stays_put) {
    static S2wMatchRound log;
    S2wMatchConfig c = match_config(PROBE, 3, 9, 10);
    S2wMatchRobotStats stats;
    S2wMatch *m;
    S2wPose start;

    c.max_rounds = 30;
    m = open_match(&c);
    start = s2w_match_world(m)->robot[0].pose;
    play(m, &log, true);
    CHECK(!log.robot[0].requests.hello);
    while (!s2w_match_over(m))
        play(m, &log, false);
    s2w_match_robot_stats(m, 0, &stats);
    CHECK_EQ(s2w_match_world(m)->round, 30);
    CHECK_EQ(stats.hellos, 0);
    CHECK_EQ(stats.moves, 0);
    CHECK_MSG(stats.bad_lines >= 29, "%" PRIu32 " bad lines", stats.bad_lines);
    CHECK(s2w_match_world(m)->robot[0].pose.x == start.x &&
          s2w_match_world(m)->robot[0].pose.y == start.y);
    close_match(m);
}

/*
 * With QEMU's -no-reboot the emulator ends when its chip restarts. SDK_CHECK
 * restarts itself once, so it stands in for a firmware that breaks its
 * emulator: always in the same round.
 */
static const char *const no_reboot[] = {"-no-reboot", NULL};

/* The robot is out, wherever it was; the other one plays on, and can win. */
TEST(a_robot_whose_emulator_fails_is_out_and_the_match_goes_on) {
    static S2wMatchRound log;
    S2wMatchConfig c = match_config2(SDK_CHECK, EXPLORER, 5, 9, 10);
    int64_t failed[2];

    c.emu.extra_qemu_args = no_reboot;
    for (int turn = 0; turn < 2; turn++) {
        S2wMatchRobotStats stats;
        S2wOutcome outcome;
        S2wMatch *m;
        uint32_t rounds = 0, last_run = 0;
        S2wPose last = {0, 0, 0};

        c.sequential = turn == 1; /* at once, then in turn: the same match */
        m = open_match(&c);
        play(m, &log, true);
        s2w_match_robot_stats(m, 0, &stats);
        CHECK_EQ(stats.failed_round, -1);
        while (!s2w_match_over(m)) {
            play(m, &log, false);
            s2w_match_robot_stats(m, 0, &stats);
            if (log.robot[0].ran) {
                rounds++;
                last_run = log.round;
            }
            if (stats.failed_round == log.round)
                last = s2w_match_world(m)->robot[0].pose;
        }
        CHECK(stats.failed_round > last_run); /* it never runs again */
        CHECK_EQ(stats.rounds_run, rounds);
        CHECK_MSG(strstr(s2w_match_robot_error(m, 0), "QEMU exited") != NULL, "%s",
                  s2w_match_robot_error(m, 0));
        CHECK(!s2w_world_has_power(s2w_match_world(m), 0));
        CHECK(abs(s2w_match_world(m)->robot[0].pose.x - last.x) +
                  abs(s2w_match_world(m)->robot[0].pose.y - last.y) <= 1);
        failed[turn] = stats.failed_round;

        s2w_match_robot_stats(m, 1, &stats);
        CHECK_EQ(stats.failed_round, -1);
        s2w_match_outcome(s2w_match_world(m), &outcome);
        CHECK_EQ(outcome.winner, 1);
        CHECK_EQ(outcome.reason, S2W_OUTCOME_ARRIVED_FIRST);
        close_match(m);
    }
    CHECK_EQ(failed[0], failed[1]);
}

/* When nobody is left at once, the host is more likely to blame: the match is void. */
TEST(a_match_is_void_when_every_emulator_fails_at_once) {
    static S2wMatchRound log;

    for (int count = 1; count <= 2; count++) {
        S2wMatchConfig c = match_config2(SDK_CHECK, SDK_CHECK, 5, 9, 10);
        S2wMatch *m;
        int rc = S2W_MATCH_OK;

        c.robot_count = count;
        c.emu.extra_qemu_args = no_reboot;
        m = open_match(&c);
        play(m, &log, true);
        while (rc == S2W_MATCH_OK && !s2w_match_over(m))
            rc = s2w_match_round(m, &log);
        CHECK_EQ(rc, S2W_MATCH_FAILED);
        CHECK_MSG(strstr(s2w_match_error(m), "QEMU exited") != NULL, "%s", s2w_match_error(m));
        close_match(m);
    }
}

/* Every round's emulator report and the final world are identical across runs. */
TEST(firmware_match_is_reproducible) {
    static S2wMatchRound log;
    S2wMatchConfig c = match_config(EXPLORER, 3, 9, 10);
    std::vector<uint64_t> digests[2];
    uint64_t world[2];

    for (int run = 0; run < 2; run++) {
        S2wMatch *m = open_match(&c);

        play(m, &log, true);
        digests[run].push_back(s2w_round_digest(log.robot[0].report));
        while (!s2w_match_over(m)) {
            play(m, &log, false);
            digests[run].push_back(s2w_round_digest(log.robot[0].report));
        }
        world[run] = s2w_world_digest(s2w_match_world(m));
        CHECK(s2w_match_world(m)->robot[0].finished_round > 0);
        close_match(m);
    }
    CHECK_EQ(digests[0].size(), digests[1].size());
    for (size_t i = 0; i < digests[0].size(); i++)
        CHECK_MSG(digests[0][i] == digests[1][i], "round %zu differs", i);
    CHECK_EQ(world[0], world[1]);
}

/* ---- energy, and two robots at once (Milestone 4) ---------------------- */

/* What the tests keep of a match: per robot, every round's report and battery. */
typedef struct {
    std::vector<uint64_t> rounds[S2W_MAX_ROBOTS];  /* report digests; 0 where it did not run */
    std::vector<int64_t> battery[S2W_MAX_ROBOTS];  /* at the end of each round */
    std::vector<uint64_t> ticks[S2W_MAX_ROBOTS];   /* its budget; 0 where it did not run */
    std::vector<S2wSensors> sensors[S2W_MAX_ROBOTS]; /* the readings sent; radar 0 if none */
    std::vector<uint64_t> told[S2W_MAX_ROBOTS];    /* its R line's instruction count; 0 if none */
    std::vector<CheckLine> lines[S2W_MAX_ROBOTS];  /* the CHECK lines it printed */
    char info[S2W_MAX_ROBOTS][160];                /* the first I line it was sent */
    uint64_t world;
    S2wRobot end[S2W_MAX_ROBOTS];
    S2wMatchRobotStats stats[S2W_MAX_ROBOTS];
} MatchTrace;

/*
 * Plays a whole match, checking that every run got exactly its budget: the
 * whole of it, less what an ability used in the last round takes. `starts`:
 * where to put the robots instead of the maze's starts, or NULL.
 */
static void play_match(const S2wMatchConfig *c, MatchTrace *t, const S2wPose *starts) {
    static S2wMatchRound log;
    S2wMatch *m = open_match(c);
    std::vector<char> partial[S2W_MAX_ROBOTS];
    int64_t compute_due[S2W_MAX_ROBOTS] = {0};

    for (int i = 0; i < c->robot_count; i++) {
        t->rounds[i].clear();
        t->battery[i].clear();
        t->ticks[i].clear();
        t->sensors[i].clear();
        t->told[i].clear();
        t->lines[i].clear();
        t->info[i][0] = '\0';
        if (starts != NULL)
            CHECK_MSG(s2w_match_place(m, i, starts[i]), "cannot put robot %d at %d,%d", i,
                      starts[i].x, starts[i].y);
    }
    play(m, &log, true);
    for (;;) {
        for (int i = 0; i < c->robot_count; i++) {
            const S2wRobotRound *r = &log.robot[i];
            S2wSensors none;

            memset(&none, 0, sizeof none);
            if (r->ran) {
                CHECK_EQ(r->report->ticks, r->ticks);
                CHECK_EQ(r->ticks, log.round == 0 ? c->boot_ticks
                                                  : c->round_ticks - (uint64_t)compute_due[i]);
                collect(&t->lines[i], log.round, r->report, &partial[i]);
            }
            if (r->ran && t->info[i][0] == '\0' && r->input[0] == 'I')
                snprintf(t->info[i], sizeof t->info[i], "%.*s",
                         (int)(strchr(r->input, '\n') - r->input), r->input);
            t->rounds[i].push_back(r->ran ? s2w_round_digest(r->report) : 0);
            t->battery[i].push_back(r->battery);
            t->ticks[i].push_back(r->ran ? r->ticks : 0);
            t->sensors[i].push_back(r->ran && r->sent_sensors ? r->sensors : none);
            if (r->ran && log.round > 0) {
                int64_t battery;
                uint64_t told;

                read_status_line(r, &battery, &told);
                t->told[i].push_back(told);
            } else {
                t->told[i].push_back(0);
            }
            compute_due[i] = s2w_match_world(m)->robot[i].compute_due;
        }
        if (s2w_match_over(m))
            break;
        play(m, &log, false);
    }
    t->world = s2w_world_digest(s2w_match_world(m));
    for (int i = 0; i < c->robot_count; i++) {
        t->end[i] = s2w_match_world(m)->robot[i];
        s2w_match_robot_stats(m, i, &t->stats[i]);
    }
    close_match(m);
}

/* Compares one robot's first `count` rounds (boot included); 0 compares all. */
static void check_same_rounds(const MatchTrace *a, const MatchTrace *b, int robot, size_t count) {
    if (count == 0) {
        CHECK_EQ(a->rounds[robot].size(), b->rounds[robot].size());
        count = a->rounds[robot].size();
    }
    CHECK(a->rounds[robot].size() >= count && b->rounds[robot].size() >= count);
    for (size_t k = 0; k < count; k++) {
        CHECK_MSG(a->rounds[robot][k] == b->rounds[robot][k], "robot %d, round %zu differs",
                  robot, k);
        CHECK_EQ(a->battery[robot][k], b->battery[robot][k]);
    }
}

/* What a robot is charged is exactly what it did, at the configured prices. */
TEST(firmware_energy_adds_up) {
    S2wMatchConfig c = match_config(EXPLORER, 1, 9, 10);
    const S2wEnergyConfig *price = &c.world.energy;
    static MatchTrace t;
    const S2wRobot *r = &t.end[0];
    const S2wMatchRobotStats *s = &t.stats[0];

    /* Prices that differ, so a charge booked under the wrong use shows. */
    c.world.energy.per_instruction = 2;
    c.world.energy.per_move = 30000;
    c.world.energy.per_turn = 20000;
    c.world.energy.per_reading = 7000;
    play_match(&c, &t, NULL);
    CHECK(r->finished_round > 0);
    CHECK_EQ(r->energy.cpu,
             (int64_t)(s->boot_instructions + s->instructions) * price->per_instruction);
    CHECK_EQ(r->energy.sensors, (int64_t)s->senses * price->per_reading);
    CHECK_EQ(r->energy.motor,
             (int64_t)r->moves * price->per_move + (int64_t)r->turns * price->per_turn);
    CHECK_EQ(r->energy.abilities, 0); /* the explorer uses none */
    CHECK_EQ(r->energy.battery + r->energy.cpu + r->energy.motor + r->energy.sensors +
                 r->energy.abilities,
             price->battery);
    CHECK_EQ(r->energy.empty_round, -1);
    for (size_t k = 1; k < t.battery[0].size(); k++)
        CHECK(t.battery[0][k] <= t.battery[0][k - 1]);
}

/*
 * The hog spins on three tasks: from round 2 on it executes exactly its
 * budget, and no more, every round. Its battery runs out in the round its
 * instructions add up to the full charge, and its firmware is off after that.
 */
TEST(a_robot_that_burns_its_budget_runs_out_on_time) {
    static S2wMatchRound log;
    S2wMatchConfig c = match_config(HOG, 2, 9, 10);
    const int64_t battery = 12000000;
    S2wMatchRobotStats stats;
    const S2wWorld *w;
    S2wMatch *m;
    uint64_t spent;
    int64_t expected = -1;

    c.world.energy.battery = battery;
    m = open_match(&c);
    play(m, &log, true);
    CHECK(log.robot[0].requests.hello);
    spent = log.robot[0].report->instructions;
    CHECK((int64_t)spent < battery);
    while (!s2w_match_over(m)) {
        play(m, &log, false);
        CHECK(log.robot[0].ran);
        if (log.round >= 2)
            CHECK_EQ(log.robot[0].report->instructions, c.round_ticks);
        spent += log.robot[0].report->instructions;
        if (expected < 0 && (int64_t)spent >= battery)
            expected = log.round;
    }
    w = s2w_match_world(m);
    CHECK_MSG(expected > 50, "ran out in round %" PRId64, expected);
    CHECK_EQ(w->robot[0].energy.empty_round, expected);
    CHECK_EQ(w->round, expected); /* over at once: without power it can never arrive */
    CHECK_EQ(w->robot[0].energy.battery, 0);
    CHECK_EQ(w->robot[0].energy.cpu, battery);
    s2w_match_robot_stats(m, 0, &stats);
    CHECK_EQ(stats.rounds_run, expected);
    CHECK(stats.busy_rounds >= stats.rounds_run - 1);
    CHECK_EQ(s2w_match_round(m, &log), S2W_MATCH_BAD_ARGUMENT);
    close_match(m);
}

/*
 * A robot's match may depend on its opponent only through the world. The
 * hog and the probe both stand still on the same cell; the hog burns its
 * whole budget until its battery runs out halfway through the race, the probe
 * hardly runs. The explorer must see and do exactly the same against either,
 * round by round, until it arrives.
 */
TEST(an_opponent_affects_a_robot_only_through_the_world) {
    S2wMatchConfig c = match_config2(EXPLORER, HOG, 4, 9, 10);
    static MatchTrace with_hog;
    static MatchTrace with_probe;
    int64_t arrived;

    c.world.energy.battery = 40000000;
    c.max_rounds = 900;
    play_match(&c, &with_hog, NULL);
    c.flash[1] = flash_of(PROBE);
    play_match(&c, &with_probe, NULL);
    arrived = with_hog.end[0].finished_round;
    CHECK_MSG(arrived > 0, "the explorer did not arrive");
    CHECK_MSG(with_hog.end[1].energy.empty_round > 0 &&
                  with_hog.end[1].energy.empty_round < arrived,
              "the hog ran out in round %" PRId64, with_hog.end[1].energy.empty_round);
    CHECK(with_hog.stats[1].busy_rounds > 100);
    CHECK_EQ(with_probe.stats[1].busy_rounds, 0);
    check_same_rounds(&with_hog, &with_probe, 0, (size_t)arrived + 1);
    CHECK_EQ(with_probe.end[0].finished_round, arrived);
    CHECK_EQ(with_hog.end[0].energy.battery, with_probe.end[0].energy.battery);
}

/*
 * The robots of a round run at once by default. Running them one after the
 * other instead, or repeating the match, must give the same match round for
 * round. Both robots get the same budget every round (play_match checks)
 * and the same battery and prices.
 */
TEST(two_robot_matches_are_the_same_run_at_once_or_in_turn) {
    S2wMatchConfig c = match_config2(EXPLORER, WALL_FOLLOWER, 2, 9, 0);
    static MatchTrace in_turn;
    static MatchTrace at_once[2];

    c.sequential = true;
    play_match(&c, &in_turn, NULL);
    c.sequential = false;
    play_match(&c, &at_once[0], NULL);
    play_match(&c, &at_once[1], NULL);
    CHECK(in_turn.end[0].finished_round > 0 && in_turn.end[1].finished_round > 0);
    CHECK(in_turn.end[0].finished_round != in_turn.end[1].finished_round);
    CHECK_MSG(strcmp(in_turn.info[0], in_turn.info[1]) == 0, "%s | %s", in_turn.info[0],
              in_turn.info[1]);
    for (int run = 0; run < 2; run++) {
        for (int i = 0; i < 2; i++)
            check_same_rounds(&in_turn, &at_once[run], i, 0);
        CHECK_EQ(in_turn.world, at_once[run].world);
    }
}

/*
 * Eight robots in one maze, three kinds of firmware: the same match whether
 * they run at once or in turn, and every robot gets going.
 */
TEST(eight_robot_matches_are_the_same_run_at_once_or_in_turn) {
    static const FirmwareId ids[S2W_MAX_ROBOTS] = {EXPLORER, SABOTEUR, WALL_FOLLOWER, EXPLORER,
                                                   SABOTEUR, WALL_FOLLOWER, EXPLORER,
                                                   WALL_FOLLOWER};
    S2wMatchConfig c = match_config(ids[0], 4, 11, 10);
    static MatchTrace in_turn;
    static MatchTrace at_once;

    for (int i = 0; i < S2W_MAX_ROBOTS; i++)
        c.flash[i] = flash_of(ids[i]);
    c.robot_count = S2W_MAX_ROBOTS;
    c.max_rounds = 400;
    c.sequential = true;
    play_match(&c, &in_turn, NULL);
    c.sequential = false;
    play_match(&c, &at_once, NULL);
    for (int i = 0; i < S2W_MAX_ROBOTS; i++) {
        CHECK_MSG(in_turn.stats[i].rounds_run > 0 && in_turn.end[i].moves > 0,
                  "robot %d: ran %" PRIu32 " rounds, moved %" PRIu32 " cells", i,
                  in_turn.stats[i].rounds_run, in_turn.end[i].moves);
        check_same_rounds(&in_turn, &at_once, i, 0);
    }
    /* The saboteurs hacked, and the station found them someone. */
    CHECK(in_turn.end[1].used[S2W_HACKER] > 0 && in_turn.end[1].landed[S2W_HACKER] > 0);
    CHECK_EQ(in_turn.world, at_once.world);
}

/* The RANDOM value each sdk_check robot printed while booting. */
static void boot_random(const S2wMatchConfig *c, uint32_t *out) {
    static S2wMatchRound log;
    S2wMatch *m = open_match(c);

    play(m, &log, true);
    for (int i = 0; i < c->robot_count; i++) {
        const char *p = strstr(log.robot[i].report->console, "CHECK RANDOM ");

        CHECK_MSG(p != NULL, "robot %d printed no RANDOM line", i);
        CHECK(sscanf(p, "CHECK RANDOM %" SCNu32, &out[i]) == 1);
    }
    close_match(m);
}

/*
 * Each robot's chip has its own hardware RNG seed, fixed by the match seed
 * and its slot, so identical firmware in both slots does not make the same
 * random choices, and a match still repeats exactly.
 */
TEST(each_robot_gets_its_own_random_numbers) {
    S2wMatchConfig pair = match_config2(SDK_CHECK, SDK_CHECK, 5, 9, 10);
    S2wMatchConfig alone = match_config(SDK_CHECK, 5, 9, 10);
    S2wMatchConfig other = match_config2(SDK_CHECK, SDK_CHECK, 6, 9, 10);
    uint32_t a[2];
    uint32_t b[2];
    uint32_t c[2];
    uint32_t d[1];

    boot_random(&pair, a);
    boot_random(&pair, b);
    boot_random(&alone, d);
    boot_random(&other, c);
    CHECK(a[0] != a[1]);
    CHECK_EQ(a[0], b[0]);
    CHECK_EQ(a[1], b[1]);
    CHECK_EQ(d[0], a[0]); /* depends on the slot, not on who else is playing */
    CHECK(c[0] != a[0] && c[1] != a[1]);
}

TEST(match_refuses_bad_settings_and_misuse) {
    static S2wMatchRound log;
    S2wMatchConfig c = match_config(EXPLORER, 1, 9, 10);
    char error[256];
    S2wMatch *m;
    S2wPose start;
    S2wPose outside;

    c.robot_count = 0;
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    c.robot_count = 2; /* robot 1 has no flash image */
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    CHECK(strstr(error, "robot 1") != NULL);
    c.robot_count = 1;
    c.round_ticks = 0;
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    c.round_ticks = (uint64_t)INT32_MAX + 1; /* more than the link can carry */
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    c.round_ticks = 100000;
    c.world.energy.per_move = -1;
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    CHECK(strstr(error, "energy") != NULL);
    c.world.energy.per_move = 50000;
    c.world.ability[S2W_HACKER].compute = 100001; /* more than a whole round */
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    CHECK_MSG(strstr(error, "hacker") != NULL, "%s", error);

    c = match_config(EXPLORER, 1, 9, 10);
    c.max_rounds = 1;
    m = open_match(&c);
    start = s2w_match_world(m)->robot[0].pose;
    outside = start;
    outside.x = -1;
    CHECK(!s2w_match_place(m, 0, outside));
    CHECK(!s2w_match_place(m, 1, start)); /* there is no robot 1 */
    CHECK(s2w_match_place(m, 0, start));
    CHECK_EQ(s2w_match_round(m, &log), S2W_MATCH_BAD_ARGUMENT); /* not booted */
    play(m, &log, true);
    CHECK(!s2w_match_place(m, 0, start));                       /* too late */
    CHECK_EQ(s2w_match_boot(m, &log), S2W_MATCH_BAD_ARGUMENT);   /* twice */
    play(m, &log, false);
    CHECK(s2w_match_over(m));
    CHECK_EQ(s2w_match_round(m, &log), S2W_MATCH_BAD_ARGUMENT); /* over */
    close_match(m);
}

/* ---- abilities (Milestone 5) ------------------------------------------- */

static bool is_cell(const S2wPose *p, int x, int y) {
    return p->x == x && p->y == y;
}

/*
 * Two cells side by side with an open passage between them, neither a start
 * nor the station: robot 0 on the west one facing east, robot 1 on the east
 * one facing west.
 */
static void face_to_face(const S2wMatchConfig *c, S2wPose *starts) {
    S2wWorldConfig wc = c->world;
    S2wWorld w;
    char error[256];

    wc.robot_count = c->robot_count;
    wc.maze.seed = c->seed;
    CHECK_MSG(s2w_world_init(&w, &wc, error, sizeof error) == 0, "%s", error);
    for (int y = 0; y < wc.maze.height; y++)
        for (int x = 0; x + 1 < wc.maze.width; x++) {
            bool special = false;

            for (int k = 0; k < 2; k++)
                special = special || is_cell(&w.maze.start[k], x, y) ||
                          is_cell(&w.maze.start[k], x + 1, y);
            special = special || is_cell(&w.maze.station, x, y) ||
                      is_cell(&w.maze.station, x + 1, y);
            if (special || !s2w_maze_is_open(&w.maze, x, y, S2W_EAST))
                continue;
            starts[0].x = x;
            starts[0].y = y;
            starts[0].dir = S2W_EAST;
            starts[1].x = x + 1;
            starts[1].y = y;
            starts[1].dir = S2W_WEST;
            return;
        }
    CHECK_MSG(false, "no two open neighbours in this maze");
}

/*
 * The ability settings that ability_check's timeline below is written for,
 * whatever the defaults are: a hack takes half a round, the jammer broadcasts
 * for 40 rounds, the hammer slows its victim 3 times and its user 1.25 times.
 */
static void script_abilities(S2wWorldConfig *w) {
    S2wAbilityConfig *a = w->ability;

    a[S2W_SPEAKER].energy = 500000;
    a[S2W_SPEAKER].compute = 10000;
    a[S2W_SPEAKER].cooldown = 80;
    a[S2W_SPEAKER].rounds = 20;
    a[S2W_SPEAKER].range_mm = 1000;
    a[S2W_JAMMER].energy = 50000;
    a[S2W_JAMMER].compute = 10000;
    a[S2W_JAMMER].cooldown = 80;
    a[S2W_JAMMER].rounds = 40;
    a[S2W_JAMMER].percent = 400;
    a[S2W_HAMMER].energy = 200000;
    a[S2W_HAMMER].compute = 5000;
    a[S2W_HAMMER].cooldown = 40;
    a[S2W_HAMMER].rounds = 60;
    a[S2W_HAMMER].percent = 200;
    a[S2W_HAMMER].self_percent = 25;
    a[S2W_HACKER].energy = 1000000;
    a[S2W_HACKER].compute = 50000;
    a[S2W_HACKER].cooldown = 50;
}

/* The text of the n-th CHECK line starting with `word`, or "" if there is none. */
static const char *line_text(const MatchTrace *t, int robot, const char *word, int n) {
    const CheckLine *l = find(&t->lines[robot], word, n);

    return l != NULL ? l->text : "";
}

/* Every SEEN line of a trace must equal the readings sent in that round. */
static int check_seen_in_trace(const MatchTrace *t, int robot) {
    int count = 0;

    for (size_t i = 0; i < t->lines[robot].size(); i++) {
        const CheckLine *l = &t->lines[robot][i];
        uint32_t round;
        int32_t v[5];
        const S2wSensors *s;

        if (sscanf(l->text, "SEEN %" SCNu32 " %" SCNd32 " %" SCNd32 " %" SCNd32 " %" SCNd32
                   " %" SCNd32, &round, &v[0], &v[1], &v[2], &v[3], &v[4]) != 6)
            continue;
        CHECK_EQ(round, l->round);
        CHECK(round < t->sensors[robot].size());
        s = &t->sensors[robot][round];
        CHECK_MSG(v[0] == s->front_mm && v[1] == s->right_mm && v[2] == s->back_mm &&
                      v[3] == s->left_mm && v[4] == s->radar_mm,
                  "robot %d, round %" PRIu32 ": firmware saw %s", robot, round, l->text);
        count++;
    }
    return count;
}

static bool same_distances(const S2wSensors *a, const S2wSensors *b) {
    return a->front_mm == b->front_mm && a->right_mm == b->right_mm &&
           a->back_mm == b->back_mm && a->left_mm == b->left_mm;
}

/*
 * Both robots run ability_check face to face, so each uses every ability on
 * the other in the same round. Rounds 1 to 5 (verdicts a round later):
 * HACKER, HACKER again (cooldown), HAMMER with a turn (refused: swinging),
 * SPEAKER, JAMMER. Then each reads its sensors from round 7 on and turns in
 * round 36.
 *
 * A control match runs the same script with the abilities made harmless
 * (no speaker range, no jammer signal, no slowdown): it pays the same and
 * gets the same verdicts but for the speaker's, so every difference in what
 * the robots read or how long they take is the abilities' doing, and it
 * must last exactly as long as configured.
 */
TEST(two_robots_sabotage_each_other_in_the_same_rounds) {
    S2wMatchConfig c = match_config2(ABILITY_CHECK, ABILITY_CHECK, 5, 9, 10);
    const S2wAbilityConfig *ab = c.world.ability;
    S2wMatchConfig control;
    static MatchTrace a;
    static MatchTrace b;
    static MatchTrace in_turn;
    S2wPose starts[2];
    char expect[120];
    int64_t abilities;

    c.max_rounds = 60;
    script_abilities(&c.world);
    face_to_face(&c, starts);
    control = c;
    control.world.ability[S2W_SPEAKER].range_mm = 0;
    control.world.ability[S2W_JAMMER].percent = 0;
    control.world.ability[S2W_HAMMER].percent = 0;
    control.world.ability[S2W_HAMMER].self_percent = 0;
    play_match(&c, &a, starts);
    play_match(&control, &b, starts);

    for (int i = 0; i < 2; i++) {
        /* The verdicts, each in the round after the request. */
        CHECK_MSG(strcmp(line_text(&a, i, "USE", 0), "USE 2 4 1") == 0, "%s",
                  line_text(&a, i, "USE", 0));
        CHECK_MSG(strcmp(line_text(&a, i, "USE", 1), "USE 3 4 9") == 0, "%s",
                  line_text(&a, i, "USE", 1));
        CHECK_MSG(strcmp(line_text(&a, i, "USE", 2), "USE 4 3 1") == 0, "%s",
                  line_text(&a, i, "USE", 2));
        CHECK_MSG(strcmp(line_text(&a, i, "USE", 3), "USE 5 1 1") == 0, "%s",
                  line_text(&a, i, "USE", 3));
        CHECK_MSG(strcmp(line_text(&a, i, "USE", 4), "USE 6 2 1") == 0, "%s",
                  line_text(&a, i, "USE", 4));
        snprintf(expect, sizeof expect, "USE 5 1 %d", S2W_RESULT_MISSED);
        CHECK_MSG(strcmp(line_text(&b, i, "USE", 3), expect) == 0, "%s",
                  line_text(&b, i, "USE", 3));
        /* The other robot: one cell ahead, facing this one. */
        CHECK_MSG(strcmp(line_text(&a, i, "HACK", 0), "HACK 2 1 1 0 2") == 0, "%s",
                  line_text(&a, i, "HACK", 0));
        snprintf(expect, sizeof expect, "MOVE 4 %d", S2W_RESULT_BUSY);
        CHECK_MSG(strcmp(line_text(&a, i, "MOVE", 0), expect) == 0, "%s",
                  line_text(&a, i, "MOVE", 0));

        /* Each ability's instructions come out of the next round's budget. */
        CHECK_EQ(a.ticks[i][1], c.round_ticks);
        CHECK_EQ(a.ticks[i][2], c.round_ticks - (uint64_t)ab[S2W_HACKER].compute);
        CHECK_EQ(a.ticks[i][3], c.round_ticks); /* the second hack was refused */
        CHECK_EQ(a.ticks[i][4], c.round_ticks - (uint64_t)ab[S2W_HAMMER].compute);
        CHECK_EQ(a.ticks[i][5], c.round_ticks - (uint64_t)ab[S2W_SPEAKER].compute);
        CHECK_EQ(a.ticks[i][6], c.round_ticks - (uint64_t)ab[S2W_JAMMER].compute);
        CHECK_EQ(a.ticks[i][7], c.round_ticks);
        CHECK_EQ(a.ticks[i][2], 50000);

        /* The firmware saw what was sent, every round from 7 to the end. */
        CHECK_EQ(check_seen_in_trace(&a, i), 54);
        CHECK_EQ(check_seen_in_trace(&b, i), 54);

        /*
         * The speaker, used in round 4, scrambles the distances read in
         * rounds 5 to 24; from round 25 they are what they would have been.
         * They differ again while one robot turns slowly and the other has
         * already turned (37 to 42).
         */
        for (uint32_t k = 7; k <= 60; k++) {
            const S2wSensors *sa = &a.sensors[i][k];
            const S2wSensors *sb = &b.sensors[i][k];

            if (k <= 24)
                CHECK_MSG(!same_distances(sa, sb), "robot %d, round %" PRIu32, i, k);
            else if (k <= 36 || k >= 43)
                CHECK_MSG(same_distances(sa, sb), "robot %d, round %" PRIu32, i, k);
            /* The jammer, used in round 5, broadcasts in rounds 6 to 45. */
            if (k <= 45)
                CHECK_MSG(sa->radar_mm < sb->radar_mm, "robot %d, round %" PRIu32 ": %" PRId32
                          " jammed, %" PRId32 " not", i, k, sa->radar_mm, sb->radar_mm);
            else
                CHECK_EQ(sa->radar_mm, sb->radar_mm);
        }

        /* A quarter turn takes 2 rounds; hit and burdened, 2 x 3.25, rounded up. */
        CHECK_MSG(strcmp(line_text(&a, i, "TURNED", 0), "TURNED 36 43") == 0, "%s",
                  line_text(&a, i, "TURNED", 0));
        CHECK_MSG(strcmp(line_text(&b, i, "TURNED", 0), "TURNED 36 38") == 0, "%s",
                  line_text(&b, i, "TURNED", 0));

        /* Paid in full in both matches, booked under abilities. */
        abilities = ab[S2W_HACKER].energy + ab[S2W_HAMMER].energy + ab[S2W_SPEAKER].energy +
                    ab[S2W_JAMMER].energy * ab[S2W_JAMMER].rounds +
                    (ab[S2W_HACKER].compute + ab[S2W_HAMMER].compute +
                     ab[S2W_SPEAKER].compute + ab[S2W_JAMMER].compute) *
                        c.world.energy.per_instruction;
        CHECK_EQ(abilities, 3775000);
        for (int run = 0; run < 2; run++) {
            const S2wEnergy *e = run == 0 ? &a.end[i].energy : &b.end[i].energy;

            CHECK_EQ(e->abilities, abilities);
            CHECK_EQ(e->battery + e->cpu + e->motor + e->sensors + e->abilities,
                     c.world.energy.battery);
        }
        CHECK_EQ(a.stats[i].abilities, 5);
        for (int k = S2W_SPEAKER; k < S2W_ABILITY_COUNT; k++)
            CHECK_EQ(a.end[i].used[k], 1);
        CHECK_EQ(a.end[i].landed[S2W_SPEAKER], 1);
        CHECK_EQ(a.end[i].landed[S2W_JAMMER], 39); /* the other's readings, rounds 7 to 45 */
        CHECK_EQ(a.end[i].landed[S2W_HAMMER], 1);
        CHECK_EQ(a.end[i].landed[S2W_HACKER], 1);
        CHECK_EQ(b.end[i].landed[S2W_SPEAKER], 0);
    }
    CHECK(a.end[0].pose.dir == S2W_SOUTH && a.end[1].pose.dir == S2W_NORTH);

    /* The same match with the robots run one after the other. */
    c.sequential = true;
    play_match(&c, &in_turn, starts);
    for (int i = 0; i < 2; i++)
        check_same_rounds(&a, &in_turn, i, 0);
    CHECK_EQ(a.world, in_turn.world);
}

/*
 * A hack whose instructions take a whole round's budget: the robot does not
 * run in the next round, and its input waits. The verdict and the station's
 * answer arrive in the round after, as though the skipped round had not been.
 */
TEST(a_hack_that_takes_a_whole_round_skips_the_next_one) {
    S2wMatchConfig c = match_config2(ABILITY_CHECK, ABILITY_CHECK, 5, 9, 10);
    static MatchTrace a;
    static MatchTrace in_turn;
    S2wPose starts[2];

    c.max_rounds = 8;
    script_abilities(&c.world);
    c.world.ability[S2W_HACKER].compute = (int64_t)c.round_ticks;
    face_to_face(&c, starts);
    play_match(&c, &a, starts);

    for (int i = 0; i < 2; i++) {
        /* Round 1 hacks; round 2 is all the hack's; round 3 runs as usual. */
        CHECK_EQ(a.ticks[i][1], c.round_ticks);
        CHECK_EQ(a.ticks[i][2], 0);
        CHECK_EQ(a.rounds[i][2], 0);
        CHECK_EQ(a.ticks[i][3], c.round_ticks);
        /* Round 3's status: the firmware executed nothing in round 2. */
        CHECK_EQ(a.told[i][3], 0);
        CHECK(a.told[i][4] > 0);
        CHECK_EQ(a.stats[i].rounds_run, 7);
        CHECK_MSG(strcmp(line_text(&a, i, "USE", 0), "USE 3 4 1") == 0, "%s",
                  line_text(&a, i, "USE", 0));
        CHECK_MSG(strcmp(line_text(&a, i, "HACK", 0), "HACK 3 1 1 0 2") == 0, "%s",
                  line_text(&a, i, "HACK", 0));
        /* The second hack, asked for in round 3, is refused: the cooldown counts from 1. */
        CHECK_MSG(strcmp(line_text(&a, i, "USE", 1), "USE 4 4 9") == 0, "%s",
                  line_text(&a, i, "USE", 1));
        CHECK_EQ(a.ticks[i][4], c.round_ticks);
        /* The hack's instructions are paid for once, at the CPU's price. */
        CHECK_EQ(a.end[i].energy.battery + a.end[i].energy.cpu + a.end[i].energy.motor +
                     a.end[i].energy.sensors + a.end[i].energy.abilities,
                 c.world.energy.battery);
    }

    c.sequential = true;
    play_match(&c, &in_turn, starts);
    for (int i = 0; i < 2; i++)
        check_same_rounds(&a, &in_turn, i, 0);
    CHECK_EQ(a.world, in_turn.world);
}

/*
 * The saboteur example against the explorer, in a 15 x 15 maze: it uses its
 * abilities, they land, and they cost the explorer time. With the abilities
 * switched off the same two robots race cleanly. Either way the books
 * balance and the match repeats exactly, run at once or in turn.
 */
TEST(the_saboteur_slows_the_explorer_down) {
    S2wMatchConfig c = match_config2(SABOTEUR, EXPLORER, 1, 15, 10);
    static MatchTrace with;
    static MatchTrace without;
    static MatchTrace in_turn;
    const S2wRobot *sab = &with.end[0];
    const S2wRobot *ex = &with.end[1];

    play_match(&c, &with, NULL);
    c.sequential = true;
    play_match(&c, &in_turn, NULL);
    c.sequential = false;
    for (int k = S2W_SPEAKER; k < S2W_ABILITY_COUNT; k++)
        c.world.ability[k].enabled = false;
    play_match(&c, &without, NULL);

    for (int i = 0; i < 2; i++) {
        check_same_rounds(&with, &in_turn, i, 0);
        for (int run = 0; run < 2; run++) {
            const S2wEnergy *e = run == 0 ? &with.end[i].energy : &without.end[i].energy;

            CHECK_EQ(e->battery + e->cpu + e->motor + e->sensors + e->abilities,
                     c.world.energy.battery);
        }
        CHECK(with.end[i].finished_round > 0 && without.end[i].finished_round > 0);
    }
    CHECK_EQ(with.world, in_turn.world);

    /* It found the explorer, and its speaker and jammer reached it. */
    CHECK(sab->used[S2W_HACKER] >= 2 && sab->landed[S2W_HACKER] >= 1);
    CHECK(sab->used[S2W_SPEAKER] >= 1 && sab->landed[S2W_SPEAKER] >= 1);
    CHECK(sab->used[S2W_JAMMER] >= 1 && sab->landed[S2W_JAMMER] >= 1);
    CHECK(sab->energy.abilities > 0);
    CHECK_EQ(ex->energy.abilities, 0);
    /* Scrambled readings drive the explorer into walls, which it never hits otherwise. */
    CHECK_MSG(ex->bumps > 0 && without.end[1].bumps == 0, "%" PRIu32 " bumps, %" PRIu32
              " without abilities", ex->bumps, without.end[1].bumps);
    CHECK_MSG(ex->finished_round > without.end[1].finished_round,
              "the explorer arrived in round %" PRId64 ", %" PRId64 " without abilities",
              ex->finished_round, without.end[1].finished_round);
    /* Switched off, they cost nothing and nobody asks for them in vain. */
    CHECK_EQ(without.end[0].energy.abilities, 0);
    for (int k = S2W_SPEAKER; k < S2W_ABILITY_COUNT; k++)
        CHECK_EQ(without.end[0].used[k], 0);
    CHECK_EQ(without.stats[0].abilities, 0);
}

static const TestCase tests[] = {
    TEST_ENTRY(link_reads_each_request),
    TEST_ENTRY(link_joins_lines_split_across_rounds),
    TEST_ENTRY(link_counts_bad_and_overlong_lines),
    TEST_ENTRY(link_last_move_counts_and_hello_cancels_earlier_requests),
    TEST_ENTRY(link_formats_info_and_status_lines),
    TEST_ENTRY(link_formats_ability_and_hack_lines),
    TEST_ENTRY(default_settings_file_matches_the_built_in_defaults),
    TEST_ENTRY(settings_file_overrides_only_what_it_sets),
    TEST_ENTRY(settings_file_errors_name_the_line),
    TEST_ENTRY(explorer_firmware_reaches_the_station_like_the_native_explorer),
    TEST_ENTRY(wall_follower_firmware_reaches_the_station_like_the_native_one),
    TEST_ENTRY(sdk_reports_exactly_what_the_host_sent_and_decided),
    TEST_ENTRY(robot_rejoins_the_match_after_a_reboot),
    TEST_ENTRY(firmware_that_ignores_the_protocol_stays_put),
    TEST_ENTRY(a_robot_whose_emulator_fails_is_out_and_the_match_goes_on),
    TEST_ENTRY(a_match_is_void_when_every_emulator_fails_at_once),
    TEST_ENTRY(firmware_match_is_reproducible),
    TEST_ENTRY(firmware_energy_adds_up),
    TEST_ENTRY(a_robot_that_burns_its_budget_runs_out_on_time),
    TEST_ENTRY(an_opponent_affects_a_robot_only_through_the_world),
    TEST_ENTRY(two_robot_matches_are_the_same_run_at_once_or_in_turn),
    TEST_ENTRY(eight_robot_matches_are_the_same_run_at_once_or_in_turn),
    TEST_ENTRY(each_robot_gets_its_own_random_numbers),
    TEST_ENTRY(match_refuses_bad_settings_and_misuse),
    TEST_ENTRY(two_robots_sabotage_each_other_in_the_same_rounds),
    TEST_ENTRY(a_hack_that_takes_a_whole_round_skips_the_next_one),
    TEST_ENTRY(the_saboteur_slows_the_explorer_down),
};

int main(int argc, char **argv) {
    char error[2048];

    /* Built once here, so forked tests share them. */
    build_images();
    if (s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof error) == S2W_EMU_OK)
        sandbox = S2W_DEFAULT_BWRAP;
    else
        printf("note: running QEMU without the sandbox: %s\n", error);
    return test_main(argc, argv, tests, (int)(sizeof tests / sizeof tests[0]));
}
