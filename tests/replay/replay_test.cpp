/*
 * Replays, tournaments and the viewer page (docs/competition.md, docs/internals.md).
 *
 * The first tests need nothing but the libraries: the JSON writer and reader,
 * SHA-256, who wins a match, the schedule, results lines, standings and the
 * pages. The last ones record real matches in the emulator and play them
 * again; they are skipped without QEMU or the example firmware.
 */
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include "s2w/match/ability_stats.h"
#include "s2w/match/config.h"
#include "s2w/match/json.h"
#include "s2w/match/match.h"
#include "s2w/match/replay.h"
#include "s2w/match/sha256.h"
#include "s2w/match/tournament.h"
#include "s2w/match/viewer.h"
#include "test.h"
#include "scratch.h"

/* bwrap's path, or NULL where the sandbox cannot work (set once in main). */
static const char *sandbox;

static void write_text(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");

    CHECK_MSG(f != NULL, "cannot write %s", path);
    CHECK(fwrite(data, 1, len, f) == len);
    CHECK(fclose(f) == 0);
}

static bool contains(const std::vector<char> *text, const char *needle) {
    size_t n = strlen(needle);

    for (size_t i = 0; i + n <= text->size(); i++)
        if (memcmp(text->data() + i, needle, n) == 0)
            return true;
    return false;
}

static size_t count_of(const std::vector<char> *text, const char *needle) {
    size_t n = strlen(needle), count = 0;

    for (size_t i = 0; i + n <= text->size(); i++)
        if (memcmp(text->data() + i, needle, n) == 0)
            count++;
    return count;
}

/* ---- JSON --------------------------------------------------------------- */

TEST(json_strings_hold_any_bytes_and_never_a_tag) {
    char bytes[256 + 5];
    std::vector<char> out;
    std::vector<char> back;

    for (int i = 0; i < 256; i++)
        bytes[i] = (char)i;
    memcpy(bytes + 256, "</sc>", 5);
    s2w_json_string(&out, bytes, sizeof bytes);
    for (size_t i = 0; i < out.size(); i++) {
        unsigned char c = (unsigned char)out[i];

        CHECK_MSG(c >= 0x20 && c < 0x7f && c != '<' && c != '>' && c != '&',
                  "byte 0x%02x written as is at %zu", c, i);
    }
    CHECK(s2w_json_get_text(s2w_json_span(out.data(), out.size()), &back));
    CHECK_EQ(back.size(), sizeof bytes + 1);
    CHECK(memcmp(back.data(), bytes, sizeof bytes) == 0);
    CHECK_EQ(back.back(), 0);
}

TEST(json_numbers_and_digests_read_back) {
    static const int64_t ints[] = {0, -1, 1, INT64_MAX, INT64_MIN, 1234567890123LL};
    std::vector<char> out;
    int64_t v;
    uint64_t h;

    for (size_t i = 0; i < sizeof ints / sizeof ints[0]; i++) {
        out.clear();
        s2w_json_int(&out, ints[i]);
        CHECK(s2w_json_get_int(s2w_json_span(out.data(), out.size()), &v));
        CHECK_EQ(v, ints[i]);
    }
    out.clear();
    s2w_json_hex64(&out, UINT64_MAX - 5);
    CHECK_EQ(out.size(), 18u);
    CHECK(s2w_json_get_hex64(s2w_json_span(out.data(), out.size()), &h));
    CHECK_EQ(h, UINT64_MAX - 5);
    /* Out of range, a fraction, or not a number at all. */
    CHECK(!s2w_json_get_int(s2w_json_span("9223372036854775808", 19), &v));
    CHECK(!s2w_json_get_int(s2w_json_span("1.5", 3), &v));
    CHECK(!s2w_json_get_int(s2w_json_span("\"1\"", 3), &v));
    CHECK(!s2w_json_get_hex64(s2w_json_span("\"00ff\"", 6), &h));
}

TEST(json_reader_finds_members_and_refuses_bad_text) {
    static const char doc[] = " {\"a\" : [1, {\"b\":\"x\\\"y\"}, [ ]], \"ab\":true , \"c\":null} ";
    S2wJsonSpan o = s2w_json_span(doc, strlen(doc));
    S2wJsonSpan a = s2w_json_member(o, "a");
    char text[16];
    bool b = false;
    int64_t v;
    std::vector<char> deep;

    CHECK(s2w_json_get_int(s2w_json_element(a, 0), &v) && v == 1);
    CHECK(s2w_json_get_string(s2w_json_member(s2w_json_element(a, 1), "b"), text, sizeof text));
    CHECK(strcmp(text, "x\"y") == 0);
    CHECK(s2w_json_element(a, 2).len == 3);
    CHECK(s2w_json_element(a, 3).text == NULL);
    CHECK(s2w_json_get_bool(s2w_json_member(o, "ab"), &b) && b);
    CHECK(s2w_json_member(o, "c").len == 4);
    CHECK(s2w_json_member(o, "d").text == NULL);
    CHECK(s2w_json_member(a, "a").text == NULL);       /* not an object */
    CHECK(s2w_json_element(o, 0).text == NULL);        /* not an array */
    /* Broken documents give nothing rather than a guess. */
    CHECK(s2w_json_member(s2w_json_span("{\"a\":1,", 7), "b").text == NULL);
    CHECK(s2w_json_member(s2w_json_span("{\"a\" 1}", 7), "a").text == NULL);
    CHECK(!s2w_json_get_string(s2w_json_span("\"a\\q\"", 5), text, sizeof text));
    CHECK(!s2w_json_get_string(s2w_json_span("\"abcdefghijklmnopq\"", 19), text, sizeof text));
    /* Nesting is limited, so a hostile file cannot exhaust the stack. */
    deep.assign(200, '[');
    deep.push_back('1');
    deep.insert(deep.end(), 200, ']');
    CHECK(s2w_json_element(s2w_json_span(deep.data(), deep.size()), 0).text == NULL);
}

/* ---- SHA-256 ------------------------------------------------------------ */

static void sha_of(const char *data, size_t len, size_t chunk, char hex[65]) {
    S2wSha256 s;

    s2w_sha256_init(&s);
    for (size_t at = 0; at < len; at += chunk)
        s2w_sha256_update(&s, data + at, len - at < chunk ? len - at : chunk);
    s2w_sha256_hex(&s, hex);
}

TEST(sha256_matches_the_standard_vectors) {
    static const char *const two_blocks = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    std::vector<char> million(1000000, 'a');
    char hex[65];
    char path[PATH_MAX];
    char error[256];

    sha_of("", 0, 1, hex);
    CHECK(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    sha_of("abc", 3, 1, hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    for (size_t chunk = 1; chunk <= 64; chunk += 7) {
        sha_of(two_blocks, strlen(two_blocks), chunk, hex);
        CHECK(strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") ==
              0);
    }
    sha_of(million.data(), million.size(), 4093, hex);
    CHECK(strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
    scratch_path(path, sizeof path, "abc.txt");
    write_text(path, "abc", 3);
    CHECK(s2w_sha256_file(path, hex, error, sizeof error) == 0);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    scratch_path(path, sizeof path, "missing");
    CHECK(s2w_sha256_file(path, hex, error, sizeof error) != 0);
}

/* ---- who wins ----------------------------------------------------------- */

/* A 9 x 9 world with `robots` robots, and the path length from every cell. */
static void robot_world(S2wWorld *w, int robots, std::vector<int> *distance) {
    S2wWorldConfig c;
    char error[256];

    s2w_world_config_init(&c);
    c.maze.width = 9;
    c.maze.height = 9;
    c.maze.seed = 7;
    c.robot_count = robots;
    CHECK_MSG(s2w_world_init(w, &c, error, sizeof error) == 0, "%s", error);
    s2w_maze_distances(&w->maze, w->maze.station.x, w->maze.station.y, distance);
}

/* Puts robot i, not arrived, in a cell `cells` from the station. */
static void put(S2wWorld *w, const std::vector<int> *distance, int i, int cells) {
    for (int k = 0; k < w->maze.width * w->maze.height; k++)
        if ((*distance)[(size_t)k] == cells) {
            w->robot[i].pose.x = k % w->maze.width;
            w->robot[i].pose.y = k / w->maze.width;
            w->robot[i].finished_round = -1;
            return;
        }
    FAIL("no cell %d from the station", cells);
}

TEST(the_first_to_arrive_wins_and_nobody_arriving_is_a_draw) {
    S2wWorld w;
    std::vector<int> distance;
    S2wOutcome o;

    robot_world(&w, 2, &distance);
    /* One arrives: it wins, whatever the other's position. */
    w.robot[0].finished_round = -1;
    w.robot[1].finished_round = 40;
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, 1);
    CHECK_EQ(o.reason, S2W_OUTCOME_ARRIVED_FIRST);
    CHECK_EQ(o.path_left[1], 0);
    /* Both arrive: the earlier one wins; the same round is a draw. */
    w.robot[0].finished_round = 39;
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, 0);
    CHECK_EQ(o.reason, S2W_OUTCOME_ARRIVED_FIRST);
    w.robot[0].finished_round = 40;
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, -1);
    CHECK_EQ(o.reason, S2W_OUTCOME_SAME_ROUND);
    /* Nobody arrives: a draw, however much nearer one is; the paths left are kept. */
    put(&w, &distance, 0, 5);
    put(&w, &distance, 1, 3);
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, -1);
    CHECK_EQ(o.reason, S2W_OUTCOME_NOBODY_ARRIVED);
    CHECK_EQ(o.path_left[0], 5);
    CHECK_EQ(o.path_left[1], 3);
    CHECK(strcmp(s2w_outcome_reason_name(o.reason), "nobody arrived") == 0);
    put(&w, &distance, 1, 5);
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, -1);
    CHECK_EQ(o.reason, S2W_OUTCOME_NOBODY_ARRIVED);
}

TEST(among_more_robots_the_first_alone_wins_and_nobody_arriving_is_a_draw) {
    S2wWorld w;
    std::vector<int> distance;
    S2wOutcome o;

    robot_world(&w, 4, &distance);
    put(&w, &distance, 0, 6);
    /* Robots 2 and 3 arrive first, together: a draw, though robot 1 arrives later. */
    w.robot[1].finished_round = 50;
    w.robot[2].finished_round = 40;
    w.robot[3].finished_round = 40;
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, -1);
    CHECK_EQ(o.reason, S2W_OUTCOME_SAME_ROUND);
    w.robot[2].finished_round = 39;
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, 2);
    CHECK_EQ(o.reason, S2W_OUTCOME_ARRIVED_FIRST);
    CHECK_EQ(o.path_left[0], 6);
    /* Nobody arrives: a draw, though robot 2 is nearest, alone. */
    put(&w, &distance, 1, 4);
    put(&w, &distance, 2, 3);
    put(&w, &distance, 3, 5);
    s2w_match_outcome(&w, &o);
    CHECK_EQ(o.winner, -1);
    CHECK_EQ(o.reason, S2W_OUTCOME_NOBODY_ARRIVED);
    CHECK(o.path_left[0] == 6 && o.path_left[1] == 4 && o.path_left[2] == 3 &&
          o.path_left[3] == 5);
}

/* ---- tournaments -------------------------------------------------------- */

TEST(the_schedule_pairs_everyone_on_every_seed_in_both_slots) {
    static const uint64_t drawn[3] = {4000000000u, 7, 10};
    std::vector<uint64_t> seeds(drawn, drawn + 3);
    std::vector<S2wFixture> s;
    int seen[4][4][3];

    memset(seen, 0, sizeof seen);
    s2w_tournament_schedule(4, &seeds, &s);
    CHECK_EQ(s.size(), 4u * 3u * 3u);
    for (size_t k = 0; k < s.size(); k++) {
        const S2wFixture *f = &s[k];

        CHECK_EQ(f->number, k + 1);
        CHECK(f->robot[0] != f->robot[1]);
        /* Seed by seed: every match on one seed comes before the next seed's. */
        CHECK_EQ(f->seed, drawn[k / 12]);
        seen[f->robot[0]][f->robot[1]][k / 12]++;
    }
    for (int a = 0; a < 4; a++)
        for (int b = 0; b < 4; b++)
            for (int z = 0; z < 3; z++)
                CHECK_EQ(seen[a][b][z], a == b ? 0 : 1);
    /* Each pair's two matches are next to each other. */
    CHECK(s[0].robot[0] == s[1].robot[1] && s[0].robot[1] == s[1].robot[0]);
}

static S2wMatchResult result(int number, const char *a, const char *b, int winner,
                             int64_t fa, int64_t fb, int64_t ea, int64_t eb) {
    S2wMatchResult r;

    memset(&r, 0, sizeof r);
    r.number = number;
    r.seed = 1;
    snprintf(r.robot[0], sizeof r.robot[0], "%s", a);
    snprintf(r.robot[1], sizeof r.robot[1], "%s", b);
    r.rounds = 100;
    r.winner = winner;
    r.reason = fa < 0 && fb < 0 ? S2W_OUTCOME_NOBODY_ARRIVED
               : winner >= 0      ? S2W_OUTCOME_ARRIVED_FIRST
                                  : S2W_OUTCOME_SAME_ROUND;
    r.finished[0] = fa;
    r.finished[1] = fb;
    r.path_left[0] = fa >= 0 ? 0 : 4;
    r.path_left[1] = fb >= 0 ? 0 : INT_MAX;
    r.energy_used[0] = ea;
    r.energy_used[1] = eb;
    r.world_digest = 0x0123456789abcdefULL;
    snprintf(r.replay, sizeof r.replay, "matches/%04d-%s-%s-s1.jsonl", number, a, b);
    return r;
}

TEST(results_lines_read_back_and_bad_ones_are_refused) {
    S2wMatchResult r = result(12, "alpha", "beta.2", -1, -1, -1, 5000000000LL, 7);
    S2wMatchResult back;
    std::vector<char> line;
    std::vector<char> bad;

    s2w_result_line(&r, &line);
    CHECK_EQ(line.back(), '\n');
    CHECK(s2w_result_parse(line.data(), line.size(), &back));
    CHECK_EQ(back.number, 12);
    CHECK_EQ(back.seed, 1);
    CHECK(strcmp(back.robot[0], "alpha") == 0 && strcmp(back.robot[1], "beta.2") == 0);
    CHECK_EQ(back.rounds, 100);
    CHECK_EQ(back.winner, -1);
    CHECK_EQ(back.reason, S2W_OUTCOME_NOBODY_ARRIVED);
    CHECK_EQ(back.finished[0], -1);
    CHECK_EQ(back.path_left[0], 4);
    CHECK_EQ(back.path_left[1], INT_MAX);
    CHECK_EQ(back.energy_used[0], 5000000000LL);
    CHECK_EQ(back.energy_used[1], 7);
    CHECK_EQ(back.world_digest, 0x0123456789abcdefULL);
    CHECK(strcmp(back.replay, r.replay) == 0);
    /* Cut short, a reason it does not know (the old rule's included), a name it would not
       accept. */
    CHECK(!s2w_result_parse(line.data(), line.size() / 2, &back));
    bad = line;
    memcpy(strstr(bad.data(), "nobody arrived"), "nobody arrives", 14);
    CHECK(!s2w_result_parse(bad.data(), bad.size(), &back));
    {
        size_t at = (size_t)(strstr(line.data(), "nobody arrived") - line.data());
        const char *old = "equally near";

        bad = line;
        bad.erase(bad.begin() + (long)at, bad.begin() + (long)at + 14);
        bad.insert(bad.begin() + (long)at, old, old + strlen(old));
        CHECK(!s2w_result_parse(bad.data(), bad.size(), &back));
    }
    bad = line;
    memcpy(strstr(bad.data(), "beta.2"), "beta/2", 6);
    CHECK(!s2w_result_parse(bad.data(), bad.size(), &back));
}

TEST(standings_rank_by_points_then_each_tie_break) {
    static const char *const names[] = {"ann", "bob", "cy", "dee", "eve", "fay"};
    std::vector<S2wMatchResult> rs;
    std::vector<S2wStanding> s;
    std::vector<char> text;

    /* Points first; between cy and bob, with none, arrivals; and fay, who has
     * not played, after bob, who has neither points nor arrivals. */
    rs.push_back(result(1, "ann", "bob", 0, 50, -1, 10, 10));
    rs.push_back(result(2, "cy", "dee", 1, 90, 80, 10, 10));
    rs.push_back(result(3, "eve", "ann", -1, 70, 70, 10, 10));
    s2w_standings(names, 6, &rs, &s);
    CHECK_EQ(s.size(), 6u);
    CHECK(strcmp(s[0].name, "ann") == 0 && strcmp(s[1].name, "dee") == 0);
    CHECK(strcmp(s[2].name, "eve") == 0 && strcmp(s[3].name, "cy") == 0);
    CHECK(strcmp(s[4].name, "bob") == 0 && strcmp(s[5].name, "fay") == 0);
    CHECK_EQ(s[0].points, 4);
    CHECK_EQ(s[0].won, 1);
    CHECK_EQ(s[0].drawn, 1);
    CHECK_EQ(s[0].arrivals, 2);
    CHECK_EQ(s[0].arrival_rounds, 120);
    CHECK_EQ(s[1].points, 3);
    CHECK_EQ(s[2].points, 1);
    CHECK_EQ(s[3].lost, 1);
    CHECK_EQ(s[3].arrivals, 1);
    CHECK_EQ(s[4].arrivals, 0);

    /* Equal points and arrivals: the earlier mean arrival, then less energy,
     * then the name; a robot that has not played comes last. */
    rs.clear();
    rs.push_back(result(1, "ann", "bob", -1, 60, 60, 10, 5));
    rs.push_back(result(2, "cy", "dee", -1, 40, 40, 7, 7));
    s2w_standings(names, 6, &rs, &s);
    CHECK(strcmp(s[0].name, "cy") == 0 && strcmp(s[1].name, "dee") == 0);
    CHECK(strcmp(s[2].name, "bob") == 0 && strcmp(s[3].name, "ann") == 0);
    CHECK(strcmp(s[4].name, "eve") == 0 && strcmp(s[5].name, "fay") == 0);
    CHECK_EQ(s[4].played, 0);
    CHECK_EQ(s[2].energy_used, 5);

    s2w_standings_text(&s, &text);
    text.push_back('\0');
    CHECK(strstr(text.data(), "place") == text.data());
    CHECK(strstr(text.data(), "    1  cy ") != NULL);
    CHECK(strstr(text.data(), "40.0") != NULL && strstr(text.data(), "60.0") != NULL);
}

TEST(the_entrants_file_names_robots_and_finds_their_firmware) {
    char dir[PATH_MAX];
    char path[PATH_MAX + 32];
    char error[4096];
    std::vector<S2wEntrant> e;
    static const char good[] = "# two robots\n\n  first   fw/a.elf  # the first\nsecond\tfw/b c.elf\n";

    scratch_path(dir, sizeof dir, "entrants");
    CHECK(mkdir(dir, 0700) == 0);
    snprintf(path, sizeof path, "%s/fw", dir);
    CHECK(mkdir(path, 0700) == 0);
    snprintf(path, sizeof path, "%s/fw/a.elf", dir);
    write_text(path, "abc", 3);
    snprintf(path, sizeof path, "%s/fw/b c.elf", dir);
    write_text(path, "", 0);
    snprintf(path, sizeof path, "%s/robots.txt", dir);
    write_text(path, good, strlen(good));
    CHECK_MSG(s2w_entrants_load(path, &e, error, sizeof error) == 0, "%s", error);
    CHECK_EQ(e.size(), 2u);
    CHECK(strcmp(e[0].name, "first") == 0 && strcmp(e[1].name, "second") == 0);
    CHECK(strstr(e[1].path, "/fw/b c.elf") != NULL);
    CHECK(strcmp(e[0].sha256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") ==
          0);

    write_text(path, "a fw/a.elf\na fw/a.elf\n", 22);
    CHECK(s2w_entrants_load(path, &e, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "robots.txt:2: a is entered twice") != NULL, "%s", error);
    write_text(path, "a/b fw/a.elf\n", 13);
    CHECK(s2w_entrants_load(path, &e, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, ":1: bad name") != NULL, "%s", error);
    write_text(path, "\nlonely\n", 8);
    CHECK(s2w_entrants_load(path, &e, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, ":2: write a name") != NULL, "%s", error);
    write_text(path, "a fw/none.elf\n", 14);
    CHECK(s2w_entrants_load(path, &e, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, ":1:") != NULL && strstr(error, "none.elf") != NULL, "%s", error);
}

/* ---- pages -------------------------------------------------------------- */

TEST(pages_hold_their_data_in_one_place) {
    std::vector<char> page;
    std::vector<char> json;
    char error[256];
    static const char data[] = "{\"format\":\"s2w-replay\"}\n{\"round\":0}\n";

    CHECK(s2w_viewer_page(S2W_VIEWER_REPLAY, data, strlen(data), &page, error, sizeof error) == 0);
    CHECK_EQ(count_of(&page, "id=\"s2w-data\""), 1u);
    CHECK(contains(&page, "data-kind=\"replay\">{\"format\":\"s2w-replay\"}\n{\"round\":0}\n"
                          "</script>"));
    CHECK(contains(&page, "<!doctype html>"));
    CHECK(contains(&page, "</html>"));
    CHECK(s2w_viewer_page(S2W_VIEWER_EMPTY, NULL, 0, &page, error, sizeof error) == 0);
    CHECK(contains(&page, "data-kind=\"none\"></script>"));
    /* Data that could end the script element is refused. */
    CHECK(s2w_viewer_page(S2W_VIEWER_REPLAY, "{\"a\":\"</script>\"}", 17, &page, error,
                          sizeof error) != 0);

    /* The tournament's data: matches played, and the ones that were not. */
    {
        S2wEntrant e[2];
        std::vector<S2wFixture> schedule;
        std::vector<S2wMatchResult> rs;
        std::vector<S2wStanding> s;
        static const char *const names[] = {"ann", "bob"};
        const char *errors[2] = {NULL, "the match is void: <QEMU> & co"};
        std::vector<uint64_t> seeds(1, 1);
        S2wTournamentPage p;

        memset(e, 0, sizeof e);
        snprintf(e[0].name, sizeof e[0].name, "ann");
        snprintf(e[1].name, sizeof e[1].name, "bob");
        s2w_tournament_schedule(2, &seeds, &schedule);
        rs.push_back(result(1, "ann", "bob", 0, 50, -1, 10, 10));
        s2w_standings(names, 2, &rs, &s);
        p.settings = "[maze]\nwidth = 9\n";
        p.entrants = e;
        p.count = 2;
        p.seeds = &seeds;
        p.schedule = &schedule;
        p.results = &rs;
        p.standings = &s;
        p.errors = errors;
        s2w_tournament_json(&p, &json);
        CHECK(memchr(json.data(), '<', json.size()) == NULL);
        CHECK(contains(&json, "\"page\":\"matches/0001-ann-bob-s1.html\""));
        CHECK(contains(&json, "\"void\":[{\"number\":2,\"seed\":1,\"robots\":[\"bob\",\"ann\"]"));
        CHECK(contains(&json, "\"mean_arrival\":50.0"));
        CHECK(contains(&json, "\"mean_arrival\":null"));
        CHECK(s2w_viewer_page(S2W_VIEWER_TOURNAMENT, json.data(), json.size(), &page, error,
                              sizeof error) == 0);
        CHECK(contains(&page, "data-kind=\"tournament\">{\"format\":\"s2w-tournament\""));
    }
}

/*
 * Every element the viewer's script looks up with $('name') is in the page,
 * outside HTML comments. A script that writes to a missing element throws,
 * and the page falls back to asking for a replay file, whatever it holds.
 */
TEST(the_viewer_looks_up_only_elements_its_page_has) {
    std::vector<char> page, markup;
    char error[256];
    size_t code = 0, i;
    int lookups = 0;

    CHECK(s2w_viewer_page(S2W_VIEWER_EMPTY, NULL, 0, &page, error, sizeof error) == 0);
    /* The main script is the last <script>; a small one in <head> comes before the markup. */
    CHECK(page.size() >= 8);
    for (i = 0; i + 8 <= page.size(); i++)
        if (memcmp(page.data() + i, "<script>", 8) == 0)
            code = i;
    CHECK(code > 0);

    /* The markup before the script, without its comments. */
    for (i = 0; i < code; i++) {
        if (i + 4 <= code && memcmp(page.data() + i, "<!--", 4) == 0) {
            while (i + 3 <= code && memcmp(page.data() + i, "-->", 3) != 0)
                i++;
            CHECK(i + 3 <= code);
            i += 2;
            continue;
        }
        markup.push_back(page[i]);
    }

    /* Each lookup in the script, on lines that are not // comments. */
    for (i = code; i < page.size();) {
        size_t end = i, k = i;

        while (end < page.size() && page[end] != '\n')
            end++;
        while (k < end && page[k] == ' ')
            k++;
        if (!(k + 2 <= end && page[k] == '/' && page[k + 1] == '/')) {
            for (; k + 3 <= end; k++) {
                char id[80];
                size_t n = 0;

                if (memcmp(page.data() + k, "$('", 3) != 0)
                    continue;
                k += 3;
                while (k < end && page[k] != '\'' && n + 1 < sizeof id)
                    id[n++] = page[k++];
                id[n] = '\0';
                if (k + 2 > end || page[k + 1] != ')')
                    continue; /* a name put together, as $('robot-' + i) */
                {
                    char attribute[96];

                    snprintf(attribute, sizeof attribute, "id=\"%s\"", id);
                    CHECK_MSG(contains(&markup, attribute),
                              "the viewer's script looks up $('%s'), which the page lacks", id);
                }
                lookups++;
            }
        }
        i = end + 1;
    }
    CHECK(lookups > 50);
}

/* ---- ability use (docs/competition.md) ---------------------------------- */

static void append(std::vector<char> *out, const char *text) {
    out->insert(out->end(), text, text + strlen(text));
}

/*
 * A two-robot replay, with only the columns the ability reader needs: robot
 * a asks for the speaker twice (once while it cools down) and for ability 7;
 * b asks for the hacker, and for the jammer, which is switched off.
 * `end` is the end line, or NULL to leave it out.
 */
static void small_replay(const char *path, const char *end, const char *after = NULL) {
    static const char hash[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    static const int cooldown[S2W_ABILITY_COUNT] = {0, 10, 20, 5, 4};
    std::vector<char> text;
    char buf[256];

    append(&text, "{\"format\":\"s2w-replay\",\"version\":2,\"settings\":\"seed = 1\\n\","
                  "\"robots\":[");
    snprintf(buf, sizeof buf, "{\"name\":\"a\",\"firmware\":\"a.elf\",\"sha256\":\"%s\"},"
             "{\"name\":\"b\",\"firmware\":\"b.elf\",\"sha256\":\"%s\"}],\"abilities\":[",
             hash, hash);
    append(&text, buf);
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        snprintf(buf, sizeof buf, "%s{\"name\":\"%s\",\"enabled\":%s,\"cooldown\":%d}",
                 a > S2W_SPEAKER ? "," : "", s2w_ability_name(a),
                 a == S2W_JAMMER ? "false" : "true", cooldown[a]);
        append(&text, buf);
    }
    append(&text, "],\"columns\":[\"ran\",\"ability\",\"ability_result\"]}\n");
    append(&text, "{\"round\":0,\"robots\":[[1,-1,0],[1,-1,0]],\"world\":\"0\"}\n");
    append(&text, "{\"round\":1,\"robots\":[[1,1,1],[1,4,1]],\"world\":\"0\"}\n");
    append(&text, "{\"round\":2,\"robots\":[[1,1,9],[1,2,7]],\"world\":\"0\"}\n");
    append(&text, "{\"round\":3,\"robots\":[[1,7,5],[0,-1,0]],\"world\":\"0\"}\n");
    if (end != NULL) {
        append(&text, end);
        append(&text, "\n");
    }
    if (after != NULL)
        append(&text, after);
    write_text(path, text.data(), text.size());
}

static const char draw_end[] =
    "{\"end\":true,\"rounds\":3,\"winner\":-1,\"reason\":\"arrived in the same round\","
    "\"finished\":[3,3],\"path_left\":[0,0],\"world\":\"0\",\"stats\":["
    "{\"used\":[1,0,0,0],\"landed\":[1,0,0,0]},{\"used\":[0,0,0,1],\"landed\":[0,0,0,1]}]}";

TEST(ability_use_is_read_from_a_replay) {
    char path[PATH_MAX];
    char error[512];
    std::vector<S2wAbilityEntry> e;
    uint64_t key, again;
    S2wJsonSpan cell[2];
    const char *list = "[1, [2, 3], \"x\"]";

    /* All the elements of an array in one pass, even beyond those kept. */
    CHECK_EQ(s2w_json_elements(s2w_json_span(list, strlen(list)), cell, 2), 3);
    CHECK(cell[1].len == 6 && memcmp(cell[1].text, "[2, 3]", 6) == 0);
    CHECK_EQ(s2w_json_elements(s2w_json_span("[]", 2), cell, 2), 0);
    CHECK(s2w_json_elements(s2w_json_span("[1,", 3), cell, 2) == -1);
    CHECK(s2w_json_elements(s2w_json_span("{}", 2), cell, 2) == -1);

    scratch_path(path, sizeof path, "abilities.jsonl");
    small_replay(path, draw_end);
    CHECK_MSG(s2w_ability_read_replay(path, &e, &key, error, sizeof error) ==
                  S2W_ABILITY_READ_OK, "%s", error);
    CHECK_EQ(e.size(), 2u);
    CHECK(strcmp(e[0].name, "a") == 0 && strcmp(e[1].name, "b") == 0);
    CHECK_EQ(e[0].robots, 2);
    CHECK_EQ(e[0].rounds, 3u);
    CHECK(e[0].score == 0.5 && e[1].score == 0.5); /* a draw, shared */
    CHECK(e[0].ability[S2W_SPEAKER].enabled && !e[0].ability[S2W_JAMMER].enabled);
    CHECK_EQ(e[0].ability[S2W_SPEAKER].cooldown, 10);
    CHECK_EQ(e[0].ability[S2W_SPEAKER].used, 1u);
    CHECK_EQ(e[0].ability[S2W_SPEAKER].landed, 1u);
    CHECK_EQ(e[0].ability[S2W_SPEAKER].asked, 2u);
    CHECK_EQ(e[0].ability[S2W_SPEAKER].cooling, 1u);
    CHECK_EQ(e[1].ability[S2W_HACKER].used, 1u);
    CHECK_EQ(e[1].ability[S2W_HACKER].asked, 1u);
    CHECK_EQ(e[1].ability[S2W_JAMMER].asked, 1u);
    CHECK_EQ(e[1].ability[S2W_JAMMER].cooling, 0u);
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) /* ability 7 is no ability */
        CHECK_EQ(e[0].ability[a].asked, a == S2W_SPEAKER ? 2u : 0u);

    /* The same match gives the same key; another ending, another key. */
    CHECK(s2w_ability_read_replay(path, &e, &again, error, sizeof error) == 0 && again == key);
    small_replay(path, "{\"end\":true,\"rounds\":3,\"winner\":1,\"finished\":[-1,2],"
                       "\"path_left\":[4,0],\"world\":\"0\",\"stats\":[{\"used\":[1,0,0,0],"
                       "\"landed\":[1,0,0,0]},{\"used\":[0,0,0,1],\"landed\":[0,0,0,1]}]}");
    e.clear();
    CHECK_MSG(s2w_ability_read_replay(path, &e, &again, error, sizeof error) == 0, "%s", error);
    CHECK(again != key);
    CHECK(e[0].score == 0 && e[1].score == 1);
    CHECK(e[0].rounds == 3 && e[1].rounds == 2); /* b's rounds end when it arrives */

    /* Nobody arrived: a draw, though b was nearer. */
    small_replay(path, "{\"end\":true,\"rounds\":3,\"winner\":-1,\"finished\":[-1,-1],"
                       "\"path_left\":[4,2],\"world\":\"0\",\"stats\":[{\"used\":[1,0,0,0],"
                       "\"landed\":[1,0,0,0]},{\"used\":[0,0,0,1],\"landed\":[0,0,0,1]}]}");
    e.clear();
    CHECK_MSG(s2w_ability_read_replay(path, &e, &key, error, sizeof error) == 0, "%s", error);
    CHECK(e[0].score == 0.5 && e[1].score == 0.5);

    /* Nothing is appended from a replay that cannot be counted. */
    e.clear();
    small_replay(path, NULL);
    CHECK(s2w_ability_read_replay(path, &e, &key, error, sizeof error) ==
          S2W_ABILITY_UNFINISHED);
    small_replay(path, draw_end, "{\"round\":4,\"robots\":[[1,-1,0],[1,-1,0]]}\n");
    CHECK(s2w_ability_read_replay(path, &e, &key, error, sizeof error) ==
          S2W_ABILITY_BAD_REPLAY);
    CHECK_MSG(strstr(error, "line 7") != NULL, "%s", error);
    /* A winner the result does not give, such as the nearer robot when nobody arrived. */
    small_replay(path, "{\"end\":true,\"rounds\":3,\"winner\":0,\"finished\":[-1,2],"
                       "\"path_left\":[4,0],\"world\":\"0\",\"stats\":[{\"used\":[1,0,0,0],"
                       "\"landed\":[1,0,0,0]},{\"used\":[0,0,0,1],\"landed\":[0,0,0,1]}]}");
    CHECK(s2w_ability_read_replay(path, &e, &key, error, sizeof error) ==
          S2W_ABILITY_BAD_REPLAY);
    small_replay(path, "{\"end\":true,\"rounds\":3,\"winner\":1,\"finished\":[-1,-1],"
                       "\"path_left\":[4,2],\"world\":\"0\",\"stats\":[{\"used\":[1,0,0,0],"
                       "\"landed\":[1,0,0,0]},{\"used\":[0,0,0,1],\"landed\":[0,0,0,1]}]}");
    CHECK(s2w_ability_read_replay(path, &e, &key, error, sizeof error) ==
          S2W_ABILITY_BAD_REPLAY);
    CHECK_MSG(strstr(error, "winner does not follow") != NULL, "%s", error);
    write_text(path, "{\"match\":1,\"seed\":4}\n", 21);
    CHECK(s2w_ability_read_replay(path, &e, &key, error, sizeof error) ==
          S2W_ABILITY_NOT_A_REPLAY);
    CHECK_EQ(e.size(), 0u);
}

/* A robot's match: `used` and `off` are bit masks of abilities, by S2wAbility. */
static S2wAbilityEntry played(const char *name, unsigned used, unsigned off, double score,
                              char hash = 'a') {
    S2wAbilityEntry e;

    memset(&e, 0, sizeof e);
    snprintf(e.name, sizeof e.name, "%s", name);
    memset(e.sha256, hash, 64);
    e.robots = 2;
    e.rounds = 100;
    e.score = score;
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        e.ability[a].enabled = !(off & (1u << a));
        e.ability[a].cooldown = 10;
        e.ability[a].used = e.ability[a].enabled && (used & (1u << a)) ? 2 : 0;
        e.ability[a].asked = e.ability[a].used;
    }
    return e;
}

/* `n` matches, `won` of them won. */
static void play_many(std::vector<S2wAbilityEntry> *out, const char *name, unsigned used,
                      unsigned off, int n, int won, char hash = 'a') {
    for (int i = 0; i < n; i++)
        out->push_back(played(name, used, off, i < won ? 1.0 : 0.0, hash));
}

/* `matches` with the jammer, `won_using` of them won, and as many with it switched off. */
static S2wAbilityVerdict jammer_verdict(int won_using, int won_not, int matches,
                                        double margin = 0.10, std::vector<char> *report = NULL) {
    std::vector<S2wAbilityEntry> e;
    std::vector<S2wAbilityRobot> robots;
    S2wAbilitySummary s;

    play_many(&e, "a", 1u << S2W_JAMMER, 0, matches, won_using);
    play_many(&e, "a", 0, 1u << S2W_JAMMER, matches, won_not);
    s2w_ability_summarise(&e, margin, &s, &robots);
    if (report != NULL)
        s2w_ability_report(&s, &robots, report);
    return s.effect[S2W_JAMMER].verdict;
}

TEST(an_ability_is_overused_when_its_users_win_more_with_it) {
    const unsigned hammer = 1u << S2W_HAMMER, jammer = 1u << S2W_JAMMER;
    const unsigned hacker = 1u << S2W_HACKER;
    std::vector<S2wAbilityEntry> e;
    std::vector<S2wAbilityRobot> robots;
    std::vector<char> report;
    S2wAbilitySummary s;
    const S2wAbilityEffect *f = &s.effect[S2W_JAMMER];

    /* 80% with the jammer, 40% with it switched off; the hammer used always, the speaker
     * never, the hacker switched off throughout. */
    play_many(&e, "a", hammer | jammer, hacker, 20, 16);
    play_many(&e, "a", hammer, hacker | jammer, 20, 8);
    s2w_ability_summarise(&e, 0.10, &s, &robots);
    CHECK_EQ(s.entries, 40u);
    CHECK_EQ(robots.size(), 1u);
    CHECK_EQ(robots[0].matches, 40u);
    CHECK_EQ(robots[0].used[S2W_JAMMER], 20u);
    CHECK_EQ(robots[0].off[S2W_JAMMER], 20u);
    CHECK_EQ(s.use[S2W_JAMMER].matches, 20u);
    CHECK_EQ(s.use[S2W_JAMMER].used_in, 20u);
    CHECK_EQ(s.use[S2W_JAMMER].uses, 40u);
    CHECK_EQ(s.use[S2W_JAMMER].most, 200u); /* 100 rounds, a cooldown of 10 */
    CHECK_EQ(s.uses, 120u);
    CHECK(f->used == 20 && f->unused == 20 && f->off == 20);
    CHECK_MSG(fabs(f->difference - 0.40) < 1e-9, "%f", f->difference);
    /* Pooled variance 8/38, weight 20 * 20 / 40. */
    CHECK_MSG(fabs(f->half_width - 1.96 * sqrt(8.0 / 38 / 10)) < 1e-9, "%f", f->half_width);
    CHECK_EQ(f->verdict, S2W_VERDICT_OVERUSED);
    CHECK_EQ(s.effect[S2W_SPEAKER].verdict, S2W_VERDICT_NEVER_USED);
    CHECK_EQ(s.effect[S2W_HAMMER].verdict, S2W_VERDICT_NO_CONTRAST);
    CHECK_EQ(s.effect[S2W_HACKER].verdict, S2W_VERDICT_SWITCHED_OFF);
    s2w_ability_report(&s, &robots, &report);
    CHECK(contains(&report, "OVERUSED: wins more when used"));
    CHECK(contains(&report, "+40.0  +11.6 to +68.4"));
    CHECK(contains(&report, "20 of 40 (20 off)"));

    CHECK_EQ(jammer_verdict(8, 16, 20), S2W_VERDICT_WINS_LESS);
    CHECK_EQ(jammer_verdict(12, 12, 20), S2W_VERDICT_NO_CLEAR_DIFFERENCE);
    /* 10 points, but the interval reaches below 0. */
    CHECK_EQ(jammer_verdict(13, 11, 20), S2W_VERDICT_NO_CLEAR_DIFFERENCE);
    /* Clear, but under the margin. */
    CHECK_EQ(jammer_verdict(550, 500, 1000), S2W_VERDICT_NO_CLEAR_DIFFERENCE);
    CHECK_EQ(jammer_verdict(550, 500, 1000, 0.04), S2W_VERDICT_OVERUSED);
    /* Few matches; the interval shown stops at +100 points. */
    report.clear();
    CHECK_EQ(jammer_verdict(5, 1, 6, 0.10, &report), S2W_VERDICT_TOO_FEW);
    CHECK(contains(&report, "to +100.0"));
}

TEST(each_robot_is_compared_with_itself) {
    const unsigned hacker = 1u << S2W_HACKER;
    std::vector<S2wAbilityEntry> e;
    std::vector<S2wAbilityRobot> robots;
    std::vector<char> report;
    S2wAbilitySummary s;

    /* The robot that uses the hacker wins every match and the one that does not loses
     * every one, but neither shows what the hacker does. */
    play_many(&e, "strong", hacker, 0, 30, 30);
    play_many(&e, "weak", 0, 0, 30, 0);
    s2w_ability_summarise(&e, 0.10, &s, &robots);
    CHECK_EQ(s.effect[S2W_HACKER].verdict, S2W_VERDICT_NO_CONTRAST);
    /* One that wins as often either way. */
    play_many(&e, "middling", hacker, 0, 10, 5);
    play_many(&e, "middling", 0, 0, 10, 5);
    s2w_ability_summarise(&e, 0.10, &s, &robots);
    CHECK_EQ(s.effect[S2W_HACKER].used, 10u);
    CHECK_EQ(s.effect[S2W_HACKER].unused, 10u);
    CHECK(s.effect[S2W_HACKER].difference == 0);
    CHECK_EQ(s.effect[S2W_HACKER].verdict, S2W_VERDICT_NO_CLEAR_DIFFERENCE);

    /* Another firmware of the same name is another robot, and so is the same one in
     * matches of more robots. */
    play_many(&e, "weak", 0, 0, 3, 1, 'b');
    e.push_back(played("weak", 0, 0, 0));
    e.back().robots = 4;
    s2w_ability_summarise(&e, 0.10, &s, &robots);
    CHECK_EQ(robots.size(), 5u);
    CHECK(strcmp(robots[0].name, "middling") == 0 && strcmp(robots[4].name, "weak") == 0);
    CHECK(robots[2].sha256[0] == 'a' && robots[2].robots == 2);
    CHECK(robots[3].sha256[0] == 'a' && robots[3].robots == 4);
    CHECK(robots[4].sha256[0] == 'b');
    CHECK(s.fewest_robots == 2 && s.most_robots == 4);
    s2w_ability_report(&s, &robots, &report);
    CHECK(contains(&report, "in matches of 2 to 4 robots"));
}

/* ---- recorded matches --------------------------------------------------- */

static const char *const explorer_elf =
    S2W_SOURCE_DIR "/firmware/examples/explorer/build/explorer.elf";
static const char *const saboteur_elf =
    S2W_SOURCE_DIR "/firmware/examples/saboteur/build/saboteur.elf";
static const char *const sdk_check_elf =
    S2W_SOURCE_DIR "/firmware/tests/sdk_check/build/sdk_check.elf";

static S2wHost host(void) {
    S2wHost h;
    static char tmp[PATH_MAX];

    if (access(S2W_DEFAULT_QEMU, X_OK) != 0)
        SKIP("no QEMU at %s; run emulator/qemu/build.sh", S2W_DEFAULT_QEMU);
    if (access(explorer_elf, R_OK) != 0 || access(saboteur_elf, R_OK) != 0)
        SKIP("the example firmware is not built; run scripts/build-firmware.sh");
    scratch_path(tmp, sizeof tmp, "");
    h.qemu = S2W_DEFAULT_QEMU;
    h.rom_dir = S2W_DEFAULT_ROM_DIR;
    h.bootloader = S2W_DEFAULT_BOOTLOADER;
    h.partition_table = S2W_DEFAULT_PARTITION_TABLE;
    h.python = S2W_DEFAULT_ESPTOOL_PYTHON;
    h.bwrap = sandbox;
    h.tmp_dir = tmp;
    return h;
}

/* Records `count` robots (two unless set) on a small maze into `path`. */
static void record(const S2wHost *h, const char *path, const S2wEntrant *robots,
                   uint32_t console_max, S2wReplayResult *result, int count = 2,
                   const char *const *qemu_args = NULL) {
    S2wMatchConfig c;
    char error[4096];
    FILE *f = fopen(path, "wb");
    int rc;

    CHECK(f != NULL);
    s2w_match_config_init(&c);
    c.seed = 3;
    c.world.maze.width = 9;
    c.world.maze.height = 9;
    c.max_rounds = 400;
    c.robot_count = count;
    c.emu.extra_qemu_args = qemu_args;
    rc = s2w_replay_record(&c, h, robots, console_max, s2w_replay_write_line, f, result, error,
                           sizeof error);
    CHECK(fclose(f) == 0);
    CHECK_MSG(rc == S2W_MATCH_OK, "%s", error);
}

static void two_entrants(S2wEntrant robots[2]) {
    char error[1024];

    CHECK_MSG(s2w_entrant_init(&robots[0], NULL, saboteur_elf, NULL, error, sizeof error) == 0,
              "%s", error);
    CHECK_MSG(s2w_entrant_init(&robots[1], NULL, explorer_elf, NULL, error, sizeof error) == 0,
              "%s", error);
}

/* The lines of a file, without their newlines. */
static std::vector<std::vector<char> > lines_of(const char *path) {
    std::vector<std::vector<char> > lines;
    std::vector<char> text;
    char error[512];
    size_t start = 0;

    CHECK_MSG(s2w_read_file(path, &text, error, sizeof error) == 0, "%s", error);
    for (size_t i = 0; i < text.size(); i++)
        if (text[i] == '\n') {
            lines.push_back(std::vector<char>(text.begin() + (long)start, text.begin() + (long)i));
            start = i + 1;
        }
    CHECK_EQ(start, text.size());
    return lines;
}

static void write_lines(const char *path, const std::vector<std::vector<char> > *lines) {
    std::vector<char> text;

    for (size_t i = 0; i < lines->size(); i++) {
        text.insert(text.end(), (*lines)[i].begin(), (*lines)[i].end());
        text.push_back('\n');
    }
    write_text(path, text.data(), text.size());
}

TEST(a_recorded_match_plays_again_the_same) {
    S2wHost h = host();
    S2wEntrant robots[2];
    S2wReplayResult r;
    S2wVerifyResult v;
    char path[PATH_MAX];
    char error[4096];
    std::vector<std::vector<char> > lines;
    S2wJsonSpan end;
    int64_t n;

    two_entrants(robots);
    scratch_path(path, sizeof path, "match.jsonl");
    record(&h, path, robots, 64, &r);
    lines = lines_of(path);
    /* The header, the boot phase, every round and the end line. */
    CHECK_EQ(lines.size(), (size_t)r.rounds + 3);
    end = s2w_json_span(lines.back().data(), lines.back().size());
    CHECK(s2w_json_get_int(s2w_json_member(end, "winner"), &n) && n == r.outcome.winner);
    CHECK(s2w_json_get_int(s2w_json_member(end, "rounds"), &n) && n == r.rounds);
    for (size_t i = 0; i < lines.size(); i++)
        CHECK(memchr(lines[i].data(), '<', lines[i].size()) == NULL);

    CHECK_MSG(s2w_replay_verify(path, &h, &v, error, sizeof error) == 0, "%s", error);
    CHECK_MSG(v.same, "line %zu: %s", v.line, v.detail);
    CHECK_EQ(v.lines, lines.size());

    /* Without console output the file holds none, and still plays again the same. */
    scratch_path(path, sizeof path, "quiet.jsonl");
    record(&h, path, robots, 0, NULL);
    lines = lines_of(path);
    for (size_t i = 0; i < lines.size(); i++)
        CHECK(!contains(&lines[i], "\"console\""));
    CHECK_MSG(s2w_replay_verify(path, &h, &v, error, sizeof error) == 0, "%s", error);
    CHECK(v.same);
}

TEST(a_match_of_four_robots_records_and_plays_again_the_same) {
    S2wHost h = host();
    S2wEntrant robots[4];
    S2wReplayResult r;
    S2wVerifyResult v;
    char path[PATH_MAX];
    char error[4096];
    std::vector<std::vector<char> > lines;
    S2wJsonSpan header;
    S2wJsonSpan end;

    two_entrants(robots);
    two_entrants(robots + 2);
    scratch_path(path, sizeof path, "four.jsonl");
    record(&h, path, robots, 64, &r, 4);
    lines = lines_of(path);
    header = s2w_json_span(lines[0].data(), lines[0].size());
    end = s2w_json_span(lines.back().data(), lines.back().size());
    CHECK(s2w_json_element(s2w_json_member(header, "robots"), 3).text != NULL);
    CHECK(s2w_json_element(s2w_json_member(header, "robots"), 4).text == NULL);
    CHECK(s2w_json_element(s2w_json_member(header, "starts"), 3).text != NULL);
    CHECK(s2w_json_element(s2w_json_member(end, "finished"), 3).text != NULL);
    CHECK(s2w_json_element(s2w_json_member(end, "path_left"), 3).text != NULL);
    CHECK_MSG(s2w_replay_verify(path, &h, &v, error, sizeof error) == 0, "%s", error);
    CHECK_MSG(v.same, "line %zu: %s", v.line, v.detail);
    CHECK_EQ(v.lines, lines.size());
}

TEST(verify_names_the_first_difference_and_refuses_other_firmware) {
    S2wHost h = host();
    S2wEntrant robots[2];
    S2wVerifyResult v;
    char path[PATH_MAX];
    char changed[PATH_MAX];
    char error[4096];
    std::vector<std::vector<char> > lines;
    std::vector<std::vector<char> > edit;

    two_entrants(robots);
    scratch_path(path, sizeof path, "match.jsonl");
    scratch_path(changed, sizeof changed, "changed.jsonl");
    record(&h, path, robots, 64, NULL);
    lines = lines_of(path);
    CHECK(lines.size() > 30);

    /* A battery reading in round 20. */
    {
        S2wJsonSpan line, battery;
        size_t at;

        edit = lines;
        line = s2w_json_span(edit[21].data(), edit[21].size());
        battery = s2w_json_element(s2w_json_element(s2w_json_member(line, "robots"), 1), 13);
        CHECK(battery.text != NULL);
        at = (size_t)(battery.text - edit[21].data());
        edit[21].erase(edit[21].begin() + (long)at, edit[21].begin() + (long)(at + battery.len));
        edit[21].insert(edit[21].begin() + (long)at, '7');
        write_lines(changed, &edit);
        CHECK_MSG(s2w_replay_verify(changed, &h, &v, error, sizeof error) == 0, "%s", error);
        CHECK(!v.same);
        CHECK_EQ(v.line, 22u);
        CHECK_EQ(v.round, 20);
        CHECK_EQ(v.lines, 21u);
        CHECK_MSG(strstr(v.detail, "robot 1's battery: recorded 7, now ") == v.detail, "%s",
                  v.detail);
    }
    /* A round left out. */
    edit = lines;
    edit.erase(edit.begin() + 10);
    write_lines(changed, &edit);
    CHECK(s2w_replay_verify(changed, &h, &v, error, sizeof error) == 0);
    CHECK(!v.same && v.line == 11);
    CHECK_MSG(strcmp(v.detail, "recorded round 10, now round 9") == 0, "%s", v.detail);
    /* The last lines cut off; and lines added at the end. */
    edit = lines;
    edit.resize(edit.size() - 2);
    write_lines(changed, &edit);
    CHECK(s2w_replay_verify(changed, &h, &v, error, sizeof error) == 0);
    CHECK(!v.same && v.line == lines.size() - 1);
    CHECK_MSG(strstr(v.detail, "went on after the replay ends") != NULL, "%s", v.detail);
    edit = lines;
    edit.push_back(lines.back());
    write_lines(changed, &edit);
    CHECK(s2w_replay_verify(changed, &h, &v, error, sizeof error) == 0);
    CHECK(!v.same && v.line == lines.size() + 1);
    CHECK_MSG(strstr(v.detail, "ended before the replay does") != NULL, "%s", v.detail);
    /* A header that does not match its own settings. */
    edit = lines;
    {
        char *seed = strstr(edit[0].data(), "],\"seed\":3,");

        CHECK(seed != NULL);
        seed[9] = '4';
    }
    write_lines(changed, &edit);
    CHECK(s2w_replay_verify(changed, &h, &v, error, sizeof error) == 0);
    CHECK(!v.same && v.line == 1 && v.round == -1);
    /* Firmware other than the one recorded is refused before anything is played. */
    edit = lines;
    {
        char *sha = strstr(edit[0].data(), "\"sha256\":\"");

        CHECK(sha != NULL);
        sha += strlen("\"sha256\":\"");
        *sha = *sha == '0' ? '1' : '0';
    }
    write_lines(changed, &edit);
    CHECK(s2w_replay_verify(changed, &h, &v, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "is not the firmware that was recorded") != NULL, "%s", error);
    /* So is a file that is not a replay. */
    write_text(changed, "{\"format\":\"other\"}\n", 19);
    CHECK(s2w_replay_verify(changed, &h, &v, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "not a script2win replay") != NULL, "%s", error);
}

/*
 * A replay says when a robot's emulator failed, and playing the match again
 * shows whether it does so each time. Here it does not: only the recording
 * runs QEMU with -no-reboot, where the emulator ends as soon as the chip
 * restarts, which sdk_check does once.
 */
TEST(an_emulator_that_fails_in_one_play_only_is_a_difference) {
    static const char *const no_reboot[] = {"-no-reboot", NULL};
    S2wHost h = host();
    S2wEntrant robots[2];
    S2wReplayResult r;
    S2wVerifyResult v;
    char path[PATH_MAX];
    char error[4096];
    std::vector<std::vector<char> > lines;
    S2wJsonSpan stats;
    int64_t n;

    if (access(sdk_check_elf, R_OK) != 0)
        SKIP("%s is not built; run scripts/build-firmware.sh", sdk_check_elf);
    two_entrants(robots);
    CHECK_MSG(s2w_entrant_init(&robots[0], NULL, sdk_check_elf, NULL, error, sizeof error) == 0,
              "%s", error);
    scratch_path(path, sizeof path, "failed.jsonl");
    record(&h, path, robots, 0, &r, 2, no_reboot);
    CHECK(r.stats[0].failed_round > 0);
    CHECK_EQ(r.stats[1].failed_round, -1);
    lines = lines_of(path);
    stats = s2w_json_member(s2w_json_span(lines.back().data(), lines.back().size()), "stats");
    CHECK(s2w_json_get_int(s2w_json_member(s2w_json_element(stats, 0), "failed_round"), &n));
    CHECK_EQ(n, r.stats[0].failed_round);
    CHECK(s2w_json_member(s2w_json_element(stats, 1), "failed_round").text == NULL);

    CHECK_MSG(s2w_replay_verify(path, &h, &v, error, sizeof error) == 0, "%s", error);
    CHECK(!v.same);
    CHECK_EQ(v.round, r.stats[0].failed_round);
    CHECK_MSG(strcmp(v.detail, "robot 0's emulator failed when recorded, but not now") == 0, "%s",
              v.detail);
}

TEST(a_replay_finds_firmware_named_relative_to_itself) {
    S2wHost h = host();
    S2wEntrant robots[2];
    S2wVerifyResult v;
    std::vector<char> elf;
    char dir[PATH_MAX];
    char path[PATH_MAX + 64];
    char error[4096];
    const char *names[2] = {saboteur_elf, explorer_elf};
    static const char *const as[2] = {"fw/one.elf", "fw/two.elf"};

    scratch_path(dir, sizeof dir, "moved");
    CHECK(mkdir(dir, 0700) == 0);
    snprintf(path, sizeof path, "%s/fw", dir);
    CHECK(mkdir(path, 0700) == 0);
    for (int i = 0; i < 2; i++) {
        CHECK(s2w_read_file(names[i], &elf, error, sizeof error) == 0);
        snprintf(path, sizeof path, "%s/%s", dir, as[i]);
        write_text(path, elf.data(), elf.size());
        CHECK_MSG(s2w_entrant_init(&robots[i], NULL, path, as[i], error, sizeof error) == 0, "%s",
                  error);
    }
    snprintf(path, sizeof path, "%s/match.jsonl", dir);
    record(&h, path, robots, 0, NULL);
    /* Played again from somewhere else, it still finds fw/ beside the replay. */
    CHECK(chdir("/") == 0);
    CHECK_MSG(s2w_replay_verify(path, &h, &v, error, sizeof error) == 0, "%s", error);
    CHECK(v.same);
    snprintf(path, sizeof path, "%s/%s", dir, as[1]);
    CHECK(unlink(path) == 0);
    snprintf(path, sizeof path, "%s/match.jsonl", dir);
    CHECK(s2w_replay_verify(path, &h, &v, error, sizeof error) != 0);
    CHECK_MSG(strstr(error, "two.elf") != NULL, "%s", error);
}

static const TestCase tests[] = {
    TEST_ENTRY(json_strings_hold_any_bytes_and_never_a_tag),
    TEST_ENTRY(json_numbers_and_digests_read_back),
    TEST_ENTRY(json_reader_finds_members_and_refuses_bad_text),
    TEST_ENTRY(sha256_matches_the_standard_vectors),
    TEST_ENTRY(the_first_to_arrive_wins_and_nobody_arriving_is_a_draw),
    TEST_ENTRY(among_more_robots_the_first_alone_wins_and_nobody_arriving_is_a_draw),
    TEST_ENTRY(the_schedule_pairs_everyone_on_every_seed_in_both_slots),
    TEST_ENTRY(results_lines_read_back_and_bad_ones_are_refused),
    TEST_ENTRY(standings_rank_by_points_then_each_tie_break),
    TEST_ENTRY(the_entrants_file_names_robots_and_finds_their_firmware),
    TEST_ENTRY(pages_hold_their_data_in_one_place),
    TEST_ENTRY(the_viewer_looks_up_only_elements_its_page_has),
    TEST_ENTRY(ability_use_is_read_from_a_replay),
    TEST_ENTRY(an_ability_is_overused_when_its_users_win_more_with_it),
    TEST_ENTRY(each_robot_is_compared_with_itself),
    TEST_ENTRY(a_recorded_match_plays_again_the_same),
    TEST_ENTRY(a_match_of_four_robots_records_and_plays_again_the_same),
    TEST_ENTRY(verify_names_the_first_difference_and_refuses_other_firmware),
    TEST_ENTRY(an_emulator_that_fails_in_one_play_only_is_a_difference),
    TEST_ENTRY(a_replay_finds_firmware_named_relative_to_itself),
};

int main(int argc, char **argv) {
    char error[2048];

    if (s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof error) == S2W_EMU_OK)
        sandbox = S2W_DEFAULT_BWRAP;
    else
        printf("note: running QEMU without the sandbox: %s\n", error);
    return test_main(argc, argv, tests, (int)(sizeof tests / sizeof tests[0]));
}
