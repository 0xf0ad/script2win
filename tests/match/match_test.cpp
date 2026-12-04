/*
 * Milestone 3 tests: the robot link protocol, and real ESP32-C3 firmware
 * (firmware/examples, firmware/tests) driving robots in the world through
 * the emulator. The firmware tests skip if QEMU or the firmware is not built.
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
    S2wLinkInfo info = {200, 15, 9, 4, 2, 2000, 100000};
    S2wLinkStatus st;
    char line[128];

    CHECK_EQ(s2w_link_format_info(&info, line, sizeof line), strlen("I 1 200 15 9 4 2 2000 100000\n"));
    CHECK(strcmp(line, "I 1 200 15 9 4 2 2000 100000\n") == 0);

    memset(&st, 0, sizeof st);
    st.round = 12;
    st.motion = S2W_TURNING;
    st.move_seq = 65535;
    st.move_result = S2W_RESULT_BUMPED;
    st.ability_seq = 3;
    st.ability_result = S2W_LINK_UNAVAILABLE;
    s2w_link_format_status(&st, line, sizeof line);
    CHECK_MSG(strcmp(line, "R 12 2 0 65535 3 3 7\n") == 0, "%s", line);

    st.at_station = true;
    st.has_sensors = true;
    st.sensors.front_mm = 100;
    st.sensors.right_mm = S2W_NO_READING;
    st.sensors.back_mm = 0;
    st.sensors.left_mm = 1999;
    st.sensors.radar_mm = 2828;
    s2w_link_format_status(&st, line, sizeof line);
    CHECK_MSG(strcmp(line, "R 12 2 1 65535 3 3 7 100 -1 0 1999 2828\n") == 0, "%s", line);

    /* Too small a buffer gives 0, never a cut line. */
    CHECK_EQ(s2w_link_format_status(&st, line, 20), 0);
    CHECK_EQ(s2w_link_format_info(&info, line, 10), 0);
}

/* ---- firmware in the emulator ------------------------------------------ */

typedef enum { PROBE, WALL_FOLLOWER, EXPLORER, SDK_CHECK, FIRMWARE_COUNT } FirmwareId;

static const char *const firmware_elf[FIRMWARE_COUNT] = {
    S2W_SOURCE_DIR "/firmware/examples/m1_probe/build/m1_probe.elf",
    S2W_SOURCE_DIR "/firmware/examples/wall_follower/build/wall_follower.elf",
    S2W_SOURCE_DIR "/firmware/examples/explorer/build/explorer.elf",
    S2W_SOURCE_DIR "/firmware/tests/sdk_check/build/sdk_check.elf",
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
    c.world.maze.width = size;
    c.world.maze.height = size;
    c.world.maze.seed = seed;
    c.world.maze.loop_percent = loops;
    c.flash[0] = flash_of(id);
    c.robot_count = 1;
    c.max_rounds = 4000;
    c.emu.qemu = S2W_DEFAULT_QEMU;
    c.emu.rom_dir = S2W_DEFAULT_ROM_DIR;
    c.emu.bwrap = sandbox;
    c.emu.seed = seed;
    return c;
}

static S2wMatch *open_match(const S2wMatchConfig *c) {
    char error[2048];
    S2wMatch *m = s2w_match_open(c, error, sizeof error);

    CHECK_MSG(m != NULL, "%s", error);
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
    s2w_match_close(m);
}

/* The native agent of the same name in the same world, recording its path. */
static void play_native(const S2wMatchConfig *c, bool explorer, Path *path, S2wRobot *end) {
    S2wWorldConfig wc = c->world;
    S2wWorld w;
    S2wExplorer ex;
    S2wWallFollower wf;
    char error[256];

    wc.robot_count = 1;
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
    S2wPose start;
    S2wRobot end;
    S2wMatchRobotStats stats;
    uint32_t boot_hello_round;
} SdkRun;

/* Keeps the CHECK lines of one round's console output. */
static void collect(SdkRun *run, uint32_t round, const S2wRound *report, std::vector<char> *partial) {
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
            run->lines.push_back(line);
        }
        partial->clear();
    }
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
    play(m, &log, true);
    collect(run, 0, log.robot[0].report, &partial);
    while (!s2w_match_over(m)) {
        play(m, &log, false);
        collect(run, log.round, log.robot[0].report, &partial);
        run->has_sent[log.round] = log.robot[0].sent_sensors;
        run->sent[log.round] = log.robot[0].sensors;
    }
    run->end = s2w_match_world(m)->robot[0];
    s2w_match_robot_stats(m, 0, &run->stats);
    s2w_match_close(m);
}

/* The n-th CHECK line starting with `word`, or NULL. */
static const CheckLine *find(const SdkRun *run, const char *word, int n) {
    size_t len = strlen(word);

    for (size_t i = 0; i < run->lines.size(); i++)
        if (strncmp(run->lines[i].text, word, len) == 0 && run->lines[i].text[len] == ' ' &&
            n-- == 0)
            return &run->lines[i];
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

TEST(sdk_reports_exactly_what_the_host_sent_and_decided) {
    SdkRun run;
    const CheckLine *l;
    char expect[120];

    run_sdk_check(&run, 12);

    l = find(&run, "BOOT", 0);
    CHECK_MSG(l != NULL && strcmp(l->text, "BOOT 1") == 0, "no BOOT 1");
    l = find(&run, "INFO", 0);
    CHECK(l != NULL);
    CHECK_MSG(strcmp(l->text, "INFO 200 15 15 4 2 2000 100000") == 0, "%s", l->text);
    CHECK_EQ(l->round, 1); /* robot_init() returns in round 1 */

    /* Two moves in one round: the last (TURN_RIGHT) counted. Then BUSY, INVALID. */
    snprintf(expect, sizeof expect, "MOVE %" PRIu32 " 1", find(&run, "MOVE", 0)->round);
    CHECK_MSG(strcmp(find(&run, "MOVE", 0)->text, expect) == 0, "%s", find(&run, "MOVE", 0)->text);
    CHECK(strstr(find(&run, "MOVE", 1)->text, " 2") != NULL);
    CHECK(strstr(find(&run, "MOVE", 2)->text, " 5") != NULL);
    CHECK_EQ(run.end.pose.dir, s2w_dir_right(run.start.dir));
    CHECK(run.end.pose.x == run.start.x && run.end.pose.y == run.start.y);

    /* Abilities are refused for now; ABILITY_NONE does nothing. */
    CHECK(find(&run, "ABILITY", 0) != NULL && strstr(find(&run, "ABILITY", 0)->text, " 7"));
    CHECK(find(&run, "ABILITY", 1) != NULL && strstr(find(&run, "ABILITY", 1)->text, " 0"));

    CHECK(check_seen_lines(&run, 1, 12) >= 5);
    CHECK_EQ(run.stats.hellos, 1);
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
    boot2 = find(&run, "BOOT", 1);
    CHECK_MSG(boot2 != NULL && strcmp(boot2->text, "BOOT 2") == 0, "no BOOT 2");
    CHECK(boot2->round > restart->round);
    CHECK(find(&run, "INFO", 1) != NULL); /* the host answered the second HELLO */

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
    s2w_match_close(m);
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
        s2w_match_close(m);
    }
    CHECK_EQ(digests[0].size(), digests[1].size());
    for (size_t i = 0; i < digests[0].size(); i++)
        CHECK_MSG(digests[0][i] == digests[1][i], "round %zu differs", i);
    CHECK_EQ(world[0], world[1]);
}

TEST(match_refuses_bad_settings_and_misuse) {
    static S2wMatchRound log;
    S2wMatchConfig c = match_config(EXPLORER, 1, 9, 10);
    char error[256];
    S2wMatch *m;

    c.robot_count = 0;
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    c.robot_count = 2; /* robot 1 has no flash image */
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);
    CHECK(strstr(error, "robot 1") != NULL);
    c.robot_count = 1;
    c.round_ticks = 0;
    CHECK(s2w_match_open(&c, error, sizeof error) == NULL);

    c = match_config(EXPLORER, 1, 9, 10);
    c.max_rounds = 1;
    m = open_match(&c);
    CHECK_EQ(s2w_match_round(m, &log), S2W_MATCH_BAD_ARGUMENT); /* not booted */
    play(m, &log, true);
    CHECK_EQ(s2w_match_boot(m, &log), S2W_MATCH_BAD_ARGUMENT);   /* twice */
    play(m, &log, false);
    CHECK(s2w_match_over(m));
    CHECK_EQ(s2w_match_round(m, &log), S2W_MATCH_BAD_ARGUMENT); /* over */
    s2w_match_close(m);
}

static const TestCase tests[] = {
    TEST_ENTRY(link_reads_each_request),
    TEST_ENTRY(link_joins_lines_split_across_rounds),
    TEST_ENTRY(link_counts_bad_and_overlong_lines),
    TEST_ENTRY(link_last_move_counts_and_hello_cancels_earlier_requests),
    TEST_ENTRY(link_formats_info_and_status_lines),
    TEST_ENTRY(explorer_firmware_reaches_the_station_like_the_native_explorer),
    TEST_ENTRY(wall_follower_firmware_reaches_the_station_like_the_native_one),
    TEST_ENTRY(sdk_reports_exactly_what_the_host_sent_and_decided),
    TEST_ENTRY(robot_rejoins_the_match_after_a_reboot),
    TEST_ENTRY(firmware_that_ignores_the_protocol_stays_put),
    TEST_ENTRY(firmware_match_is_reproducible),
    TEST_ENTRY(match_refuses_bad_settings_and_misuse),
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
