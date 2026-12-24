#include "s2w/match/replay.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "s2w/emu/flash_image.h"
#include "s2w/emu/stop.h"
#include "s2w/match/config.h"
#include "s2w/match/json.h"
#include "s2w/match/sha256.h"

/* What each robot's row in a round line holds, in order. */
static const char *const columns[] = {
    "ran",          "ticks",         "instructions",   "report",       "x",
    "y",            "dir",           "motion",         "rounds_left",  "to_x",
    "to_y",         "to_dir",        "finished",       "battery",      "cpu",
    "motor",        "sensors",       "abilities",      "empty_round",  "move",
    "move_result",  "ability",       "ability_result", "seen",         "front",
    "right",        "back",          "left",           "radar",        "disrupted_until",
    "slowed_until", "burdened_until", "jam_from",      "jam_until",    "hack_round",
    "hack_found",   "hack_ahead",    "hack_right",     "hack_heading", "moves",
    "turns",        "bumps",
};
#define COLUMN_COUNT (sizeof columns / sizeof columns[0])
#define REPORT_COLUMN 3

/* ---- entrants ----------------------------------------------------------- */

static bool name_char_ok(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.';
}

bool s2w_entrant_name_ok(const char *name) {
    size_t n = strlen(name);

    if (n == 0 || n > S2W_NAME_MAX)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!name_char_ok(name[i]))
            return false;
    return true;
}

int s2w_entrant_init(S2wEntrant *e, const char *name, const char *path, const char *record_as,
                     char *error, size_t error_size) {
    memset(e, 0, sizeof *e);
    if (name != NULL) {
        if (!s2w_entrant_name_ok(name)) {
            snprintf(error, error_size, "bad name \"%s\": use 1 to %d letters, digits, '-', "
                     "'_' or '.'", name, S2W_NAME_MAX);
            return -1;
        }
        snprintf(e->name, sizeof e->name, "%s", name);
    } else {
        const char *base = strrchr(path, '/');
        size_t n;

        base = base != NULL ? base + 1 : path;
        n = strlen(base);
        if (n > 4 && strcmp(base + n - 4, ".elf") == 0)
            n -= 4;
        if (n > S2W_NAME_MAX)
            n = S2W_NAME_MAX;
        for (size_t i = 0; i < n; i++)
            e->name[i] = name_char_ok(base[i]) ? base[i] : '_';
        if (n == 0)
            snprintf(e->name, sizeof e->name, "robot");
    }
    if (strlen(path) >= sizeof e->path) {
        snprintf(error, error_size, "path too long: %s", path);
        return -1;
    }
    snprintf(e->path, sizeof e->path, "%s", path);
    if (record_as != NULL) {
        snprintf(e->record_as, sizeof e->record_as, "%s", record_as);
    } else if (realpath(path, e->record_as) == NULL) {
        snprintf(error, error_size, "%s: %s", path, strerror(errno));
        return -1;
    }
    return s2w_sha256_file(path, e->sha256, error, error_size);
}

/* ---- lines -------------------------------------------------------------- */

static void ability_settings(std::vector<char> *out, int a, const S2wAbilityConfig *c) {
    out->push_back('{');
    s2w_json_key(out, "name");
    s2w_json_cstring(out, s2w_ability_name(a));
    s2w_json_raw(out, ",\"enabled\":");
    s2w_json_bool(out, c->enabled);
    s2w_json_raw(out, ",\"energy\":");
    s2w_json_int(out, c->energy);
    s2w_json_raw(out, ",\"instructions\":");
    s2w_json_int(out, c->compute);
    s2w_json_raw(out, ",\"cooldown\":");
    s2w_json_int(out, c->cooldown);
    s2w_json_raw(out, ",\"rounds\":");
    s2w_json_int(out, c->rounds);
    s2w_json_raw(out, ",\"range_mm\":");
    s2w_json_int(out, c->range_mm);
    s2w_json_raw(out, ",\"percent\":");
    s2w_json_int(out, c->percent);
    s2w_json_raw(out, ",\"self_percent\":");
    s2w_json_int(out, c->self_percent);
    out->push_back('}');
}

static void named_int(std::vector<char> *out, const char *key, int64_t value, bool comma) {
    if (comma)
        out->push_back(',');
    s2w_json_key(out, key);
    s2w_json_int(out, value);
}

void s2w_replay_header(const S2wMatch *m, const S2wEntrant *robots, uint32_t console_max,
                       std::vector<char> *out) {
    const S2wMatchConfig *c = s2w_match_settings(m);
    const S2wWorld *w = s2w_match_world(m);
    const S2wMaze *maze = &w->maze;
    std::vector<char> settings;

    out->clear();
    s2w_match_config_format(c, &settings);
    s2w_json_raw(out, "{\"format\":\"s2w-replay\"");
    named_int(out, "version", S2W_REPLAY_VERSION, true);
    s2w_json_raw(out, ",\"settings\":");
    s2w_json_string(out, settings.data(), settings.size());
    named_int(out, "console_max", console_max, true);
    s2w_json_raw(out, ",\"robots\":[");
    for (int i = 0; i < w->robot_count; i++) {
        if (i > 0)
            out->push_back(',');
        s2w_json_raw(out, "{\"name\":");
        s2w_json_cstring(out, robots[i].name);
        s2w_json_raw(out, ",\"firmware\":");
        s2w_json_cstring(out, robots[i].record_as);
        s2w_json_raw(out, ",\"sha256\":");
        s2w_json_cstring(out, robots[i].sha256);
        out->push_back('}');
    }
    s2w_json_raw(out, "],\"seed\":");
    s2w_json_uint(out, c->seed);

    /* The maze: one hex digit per cell, row by row; bit d set: a wall toward direction d. */
    s2w_json_raw(out, ",\"maze\":{");
    named_int(out, "width", maze->width, false);
    named_int(out, "height", maze->height, true);
    named_int(out, "cell_mm", w->config.cell_mm, true);
    s2w_json_raw(out, ",\"station\":[");
    s2w_json_int(out, maze->station.x);
    out->push_back(',');
    s2w_json_int(out, maze->station.y);
    s2w_json_raw(out, "],\"walls\":\"");
    for (int y = 0; y < maze->height; y++)
        for (int x = 0; x < maze->width; x++) {
            int bits = 0;

            for (int d = 0; d < 4; d++)
                if (!s2w_maze_is_open(maze, x, y, d))
                    bits |= 1 << d;
            out->push_back("0123456789abcdef"[bits]);
        }
    s2w_json_raw(out, "\"},\"starts\":[");
    for (int i = 0; i < w->robot_count; i++) {
        const S2wPose *p = &w->robot[i].pose;
        char buf[64];

        snprintf(buf, sizeof buf, "%s[%d,%d,%d]", i > 0 ? "," : "", p->x, p->y, p->dir);
        s2w_json_raw(out, buf);
    }
    s2w_json_raw(out, "],\"rules\":{");
    named_int(out, "round_ticks", (int64_t)c->round_ticks, false);
    named_int(out, "boot_ticks", (int64_t)c->boot_ticks, true);
    named_int(out, "max_rounds", c->max_rounds, true);
    named_int(out, "move_rounds", w->config.move_rounds, true);
    named_int(out, "turn_rounds", w->config.turn_rounds, true);
    named_int(out, "battery", w->config.energy.battery, true);
    named_int(out, "distance_range_mm", w->config.distance_range_mm, true);
    named_int(out, "radar_range_mm", w->config.radar_range_mm, true);
    s2w_json_raw(out, "},\"abilities\":[");
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        if (a > S2W_SPEAKER)
            out->push_back(',');
        ability_settings(out, a, &w->config.ability[a]);
    }
    s2w_json_raw(out, "],\"columns\":[");
    for (size_t k = 0; k < COLUMN_COUNT; k++) {
        if (k > 0)
            out->push_back(',');
        s2w_json_cstring(out, columns[k]);
    }
    s2w_json_raw(out, "]}\n");
}

static void row(std::vector<char> *out, const S2wRobotRound *r, const S2wRobot *s) {
    const S2wSensors *seen = &r->sensors;
    bool sent = r->ran && r->sent_sensors;
    int64_t v[COLUMN_COUNT];
    size_t n = 0;

    v[n++] = r->ran;
    v[n++] = r->ran ? (int64_t)r->ticks : 0;
    v[n++] = r->ran ? (int64_t)r->report->instructions : 0;
    v[n++] = 0; /* the report digest, written as a string below */
    v[n++] = s->pose.x;
    v[n++] = s->pose.y;
    v[n++] = s->pose.dir;
    v[n++] = s->motion;
    v[n++] = s->rounds_left;
    v[n++] = s->target.x;
    v[n++] = s->target.y;
    v[n++] = s->target.dir;
    v[n++] = s->finished_round;
    v[n++] = s->energy.battery;
    v[n++] = s->energy.cpu;
    v[n++] = s->energy.motor;
    v[n++] = s->energy.sensors;
    v[n++] = s->energy.abilities;
    v[n++] = s->energy.empty_round;
    v[n++] = r->ran && r->requests.move ? (int64_t)r->requests.move_value : -1;
    v[n++] = r->result;
    v[n++] = r->ran && r->requests.ability ? (int64_t)r->requests.ability_value : -1;
    v[n++] = r->ability_result;
    v[n++] = sent;
    v[n++] = sent ? seen->front_mm : 0;
    v[n++] = sent ? seen->right_mm : 0;
    v[n++] = sent ? seen->back_mm : 0;
    v[n++] = sent ? seen->left_mm : 0;
    v[n++] = sent ? seen->radar_mm : 0;
    v[n++] = s->disrupted_until;
    v[n++] = s->slowed_until;
    v[n++] = s->burdened_until;
    v[n++] = s->jam_from;
    v[n++] = s->jam_until;
    v[n++] = s->hack.round;
    v[n++] = s->hack.found;
    v[n++] = s->hack.ahead;
    v[n++] = s->hack.right;
    v[n++] = s->hack.heading;
    v[n++] = s->moves;
    v[n++] = s->turns;
    v[n++] = s->bumps;

    out->push_back('[');
    for (size_t k = 0; k < n; k++) {
        if (k > 0)
            out->push_back(',');
        if (k != REPORT_COLUMN)
            s2w_json_int(out, v[k]);
        else if (r->ran)
            s2w_json_hex64(out, s2w_round_digest(r->report));
        else
            s2w_json_raw(out, "\"\"");
    }
    out->push_back(']');
}

void s2w_replay_round(const S2wMatch *m, const S2wMatchRound *log, uint32_t console_max,
                      std::vector<char> *out) {
    const S2wWorld *w = s2w_match_world(m);
    bool console = false;

    out->clear();
    s2w_json_raw(out, "{\"round\":");
    s2w_json_uint(out, log->round);
    s2w_json_raw(out, ",\"robots\":[");
    for (int i = 0; i < w->robot_count; i++) {
        if (i > 0)
            out->push_back(',');
        row(out, &log->robot[i], &w->robot[i]);
        console = console || (log->robot[i].ran && log->robot[i].report->console_len > 0);
    }
    s2w_json_raw(out, "],\"world\":");
    s2w_json_hex64(out, s2w_world_digest(w));
    if (console && console_max > 0) {
        s2w_json_raw(out, ",\"console\":[");
        for (int i = 0; i < w->robot_count; i++) {
            const S2wRobotRound *r = &log->robot[i];
            uint32_t len = r->ran ? r->report->console_len : 0;

            if (i > 0)
                out->push_back(',');
            s2w_json_string(out, r->ran ? r->report->console : "",
                            len < console_max ? len : console_max);
        }
        out->push_back(']');
    }
    s2w_json_raw(out, "}\n");
}

void s2w_replay_end(const S2wMatch *m, std::vector<char> *out) {
    const S2wWorld *w = s2w_match_world(m);
    S2wOutcome o;

    s2w_match_outcome(w, &o);
    out->clear();
    s2w_json_raw(out, "{\"end\":true");
    named_int(out, "rounds", w->round, true);
    named_int(out, "winner", o.winner, true);
    s2w_json_raw(out, ",\"reason\":");
    s2w_json_cstring(out, s2w_outcome_reason_name(o.reason));
    s2w_json_raw(out, ",\"finished\":[");
    for (int i = 0; i < w->robot_count; i++) {
        if (i > 0)
            out->push_back(',');
        s2w_json_int(out, w->robot[i].finished_round);
    }
    s2w_json_raw(out, "],\"path_left\":[");
    for (int i = 0; i < w->robot_count; i++) {
        if (i > 0)
            out->push_back(',');
        s2w_json_int(out, o.path_left[i]);
    }
    s2w_json_raw(out, "],\"world\":");
    s2w_json_hex64(out, s2w_world_digest(w));
    s2w_json_raw(out, ",\"stats\":[");
    for (int i = 0; i < w->robot_count; i++) {
        const S2wRobot *r = &w->robot[i];
        S2wMatchRobotStats s;

        s2w_match_robot_stats(m, i, &s);
        if (i > 0)
            out->push_back(',');
        out->push_back('{');
        named_int(out, "instructions", (int64_t)s.instructions, false);
        named_int(out, "boot_instructions", (int64_t)s.boot_instructions, true);
        named_int(out, "peak_instructions", (int64_t)s.peak_instructions, true);
        named_int(out, "rounds_run", s.rounds_run, true);
        named_int(out, "busy_rounds", s.busy_rounds, true);
        named_int(out, "readings", s.senses, true);
        named_int(out, "moves_asked", s.moves, true);
        named_int(out, "abilities_asked", s.abilities, true);
        named_int(out, "bad_lines", s.bad_lines, true);
        named_int(out, "reboots", s.guest_resets, true);
        named_int(out, "hellos", s.hellos, true);
        named_int(out, "protocol", s.protocol, true);
        if (s.failed_round >= 0) /* its emulator failed: it was out from then on */
            named_int(out, "failed_round", s.failed_round, true);
        s2w_json_raw(out, ",\"used\":[");
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
            if (a > S2W_SPEAKER)
                out->push_back(',');
            s2w_json_uint(out, r->used[a]);
        }
        s2w_json_raw(out, "],\"landed\":[");
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
            if (a > S2W_SPEAKER)
                out->push_back(',');
            s2w_json_uint(out, r->landed[a]);
        }
        s2w_json_raw(out, "]}");
    }
    s2w_json_raw(out, "]}\n");
}

/* ---- whole matches ------------------------------------------------------ */

bool s2w_replay_write_line(void *file, const char *line, size_t len) {
    return fwrite(line, 1, len, (FILE *)file) == len;
}

/* Hands a line to the sink, unless Ctrl-C came: what an emulator did then is no result. */
static bool emit(S2wLineSink sink, void *context, const std::vector<char> *line) {
    return !s2w_stop_asked() && sink(context, line->data(), line->size());
}

int s2w_replay_record(const S2wMatchConfig *settings, const S2wHost *host,
                      const S2wEntrant *robots, uint32_t console_max, S2wLineSink sink,
                      void *context, S2wReplayResult *result, char *error, size_t error_size) {
    S2wMatchConfig c = *settings;
    char flash[S2W_MAX_ROBOTS][PATH_MAX];
    int count = settings->robot_count;
    int built = 0;
    std::vector<char> line;
    S2wMatchRound *log;
    S2wMatch *m;
    int rc = S2W_MATCH_OK;

    if (count < 1 || count > S2W_MAX_ROBOTS) {
        snprintf(error, error_size, "a match needs 1 to %d robots", S2W_MAX_ROBOTS);
        return S2W_MATCH_BAD_ARGUMENT;
    }
    /* One flash image per robot, under a name no other match can be using. */
    for (; built < count; built++) {
        S2wImageInputs in;
        char why[4096];
        int fd;

        snprintf(flash[built], sizeof flash[built], "%s/s2w-flash-XXXXXX", host->tmp_dir);
        fd = mkstemp(flash[built]);
        if (fd < 0) {
            snprintf(error, error_size, "cannot create a file in %s: %s", host->tmp_dir,
                     strerror(errno));
            rc = S2W_MATCH_BAD_ARGUMENT;
            break;
        }
        close(fd);
        in.app_elf = robots[built].path;
        in.bootloader = host->bootloader;
        in.partition_table = host->partition_table;
        in.python = host->python;
        if (s2w_build_flash_image(&in, flash[built], why, sizeof why) != 0) {
            snprintf(error, error_size, "%s (%s): %s", robots[built].name, robots[built].path,
                     why);
            rc = S2W_MATCH_BAD_ARGUMENT;
            built++;
            break;
        }
        c.flash[built] = flash[built];
    }
    if (rc == S2W_MATCH_OK) {
        c.emu.qemu = host->qemu;
        c.emu.rom_dir = host->rom_dir;
        c.emu.bwrap = host->bwrap;
        m = s2w_match_open(&c, error, error_size);
        if (m == NULL)
            rc = S2W_MATCH_BAD_ARGUMENT;
    }
    for (int i = 0; i < built; i++)
        unlink(flash[i]);
    if (rc != S2W_MATCH_OK)
        return rc;

    log = (S2wMatchRound *)malloc(sizeof *log);
    if (log == NULL) {
        s2w_match_close(m);
        snprintf(error, error_size, "out of memory");
        return S2W_MATCH_BAD_ARGUMENT;
    }
    s2w_replay_header(m, robots, console_max, &line);
    if (!emit(sink, context, &line))
        rc = S2W_REPLAY_STOPPED;
    if (rc == S2W_MATCH_OK)
        rc = s2w_match_boot(m, log);
    while (rc == S2W_MATCH_OK) {
        s2w_replay_round(m, log, console_max, &line);
        if (!emit(sink, context, &line))
            rc = S2W_REPLAY_STOPPED;
        else if (s2w_match_over(m))
            break;
        else
            rc = s2w_match_round(m, log);
    }
    if (rc == S2W_MATCH_OK) {
        s2w_replay_end(m, &line);
        if (!emit(sink, context, &line))
            rc = S2W_REPLAY_STOPPED;
    }
    if (rc == S2W_MATCH_FAILED)
        snprintf(error, error_size, "the match is void: %s", s2w_match_error(m));
    else if (rc == S2W_REPLAY_STOPPED)
        snprintf(error, error_size, "stopped");
    if (rc == S2W_MATCH_OK && result != NULL) {
        const S2wWorld *w = s2w_match_world(m);

        s2w_match_outcome(w, &result->outcome);
        result->rounds = w->round;
        result->world_digest = s2w_world_digest(w);
        for (int i = 0; i < count; i++) {
            result->end[i] = w->robot[i];
            s2w_match_robot_stats(m, i, &result->stats[i]);
        }
    }
    free(log);
    s2w_match_close(m);
    return rc;
}

int s2w_read_file(const char *path, std::vector<char> *out, char *error, size_t error_size) {
    FILE *f = fopen(path, "rb");
    char buf[65536];
    size_t n;
    bool failed;

    out->clear();
    if (f == NULL) {
        snprintf(error, error_size, "cannot read %s: %s", path, strerror(errno));
        return -1;
    }
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out->insert(out->end(), buf, buf + n);
    failed = ferror(f) != 0;
    fclose(f);
    if (failed) {
        snprintf(error, error_size, "error reading %s", path);
        return -1;
    }
    return 0;
}

/* ---- verifying ---------------------------------------------------------- */

/* The recorded file, cut into lines, and how far the new run has matched it. */
typedef struct {
    const std::vector<char> *text;
    std::vector<size_t> starts; /* where each line starts; one more: the end */
    size_t next;
    S2wVerifyResult *result;
} Comparison;

static S2wJsonSpan line_span(const Comparison *c, size_t i) {
    return s2w_json_span(c->text->data() + c->starts[i], c->starts[i + 1] - c->starts[i]);
}

/* Which robot, and which of its columns, differ first; or the world. */
/* "round 12", or "the end line" for a line that has no round. */
static void line_name(S2wJsonSpan round, char *out, size_t size) {
    if (round.text == NULL)
        snprintf(out, size, "the end line");
    else
        snprintf(out, size, "round %.*s", (int)round.len, round.text);
}

static void describe(S2wJsonSpan was, S2wJsonSpan now, char *out, size_t size) {
    S2wJsonSpan a = s2w_json_member(was, "round");
    S2wJsonSpan b = s2w_json_member(now, "round");

    if (a.len != b.len || (a.len > 0 && memcmp(a.text, b.text, a.len) != 0)) {
        char x[48];
        char y[48];

        line_name(a, x, sizeof x);
        line_name(b, y, sizeof y);
        snprintf(out, size, "recorded %s, now %s", x, y);
        return;
    }
    a = s2w_json_member(was, "robots");
    b = s2w_json_member(now, "robots");
    snprintf(out, size, "the line differs");
    if (a.text == NULL || b.text == NULL)
        return;
    for (size_t i = 0;; i++) {
        S2wJsonSpan ra = s2w_json_element(a, i);
        S2wJsonSpan rb = s2w_json_element(b, i);

        if (ra.text == NULL || rb.text == NULL) {
            if (ra.text != rb.text)
                snprintf(out, size, "the number of robots differs");
            break;
        }
        /* The report first: a different run of the firmware explains the rest. */
        for (size_t pass = 0; pass < 2; pass++)
            for (size_t k = 0; k < COLUMN_COUNT; k++) {
                S2wJsonSpan va = s2w_json_element(ra, k);
                S2wJsonSpan vb = s2w_json_element(rb, k);

                if ((pass == 0) != (k == REPORT_COLUMN))
                    continue;
                if (va.len == vb.len && (va.len == 0 || memcmp(va.text, vb.text, va.len) == 0))
                    continue;
                /* All was the same until now, so nothing else can keep a robot from running. */
                if (k == REPORT_COLUMN && (va.len == 2 || vb.len == 2)) {
                    snprintf(out, size, "robot %zu's emulator failed %s", i,
                             va.len == 2 ? "when recorded, but not now"
                                         : "now, but not when recorded");
                    return;
                }
                snprintf(out, size, "robot %zu's %s: recorded %.*s, now %.*s", i, columns[k],
                         (int)va.len, va.text != NULL ? va.text : "", (int)vb.len,
                         vb.text != NULL ? vb.text : "");
                return;
            }
    }
    a = s2w_json_member(was, "world");
    b = s2w_json_member(now, "world");
    if (a.len != b.len || (a.len > 0 && memcmp(a.text, b.text, a.len) != 0))
        snprintf(out, size, "the world digest differs");
    else
        snprintf(out, size, "the console output differs");
}

static bool compare_line(void *context, const char *line, size_t len) {
    Comparison *c = (Comparison *)context;
    S2wVerifyResult *r = c->result;
    S2wJsonSpan now = s2w_json_span(line, len);
    int64_t round = -2;
    size_t i = c->next;

    if (i + 1 < c->starts.size() && c->starts[i + 1] - c->starts[i] == len &&
        memcmp(c->text->data() + c->starts[i], line, len) == 0) {
        c->next++;
        r->lines++;
        return true;
    }
    if (s2w_json_member(now, "format").text != NULL)
        round = -1;
    else if (!s2w_json_get_int(s2w_json_member(now, "round"), &round))
        round = -2;
    r->same = false;
    r->line = i + 1;
    r->round = round;
    if (i + 1 >= c->starts.size())
        snprintf(r->detail, sizeof r->detail, "the match went on after the replay ends");
    else if (round == -1)
        snprintf(r->detail, sizeof r->detail, "the header differs: settings or robots");
    else
        describe(line_span(c, i), now, r->detail, sizeof r->detail);
    return false;
}

int s2w_replay_verify(const char *path, const S2wHost *host, S2wVerifyResult *result,
                      char *error, size_t error_size) {
    std::vector<char> text;
    std::vector<char> settings;
    S2wEntrant robots[S2W_MAX_ROBOTS];
    S2wMatchConfig config;
    Comparison c;
    S2wJsonSpan header;
    S2wJsonSpan list;
    int64_t version = 0;
    int64_t console_max = 0;
    char format[32];
    char dir[PATH_MAX];
    int count = 0;
    int rc;

    memset(result, 0, sizeof *result);
    if (s2w_read_file(path, &text, error, error_size) != 0)
        return -1;
    c.text = &text;
    c.next = 0;
    c.result = result;
    for (size_t i = 0; i < text.size(); i++)
        if (i == 0 || text[i - 1] == '\n')
            c.starts.push_back(i);
    c.starts.push_back(text.size());
    if (c.starts.size() < 2) {
        snprintf(error, error_size, "%s is empty", path);
        return -1;
    }

    header = line_span(&c, 0);
    if (!s2w_json_get_string(s2w_json_member(header, "format"), format, sizeof format) ||
        strcmp(format, "s2w-replay") != 0 ||
        !s2w_json_get_int(s2w_json_member(header, "version"), &version)) {
        snprintf(error, error_size, "%s is not a script2win replay", path);
        return -1;
    }
    if (version != S2W_REPLAY_VERSION) {
        snprintf(error, error_size, "%s is a version %" PRId64 " replay; this tool reads "
                 "version %d", path, version, S2W_REPLAY_VERSION);
        return -1;
    }
    s2w_match_config_init(&config);
    if (!s2w_json_get_text(s2w_json_member(header, "settings"), &settings) ||
        !s2w_json_get_int(s2w_json_member(header, "console_max"), &console_max) ||
        console_max < 0 || console_max > UINT32_MAX) {
        snprintf(error, error_size, "%s: the header is incomplete", path);
        return -1;
    }
    if (s2w_match_config_parse(&config, settings.data(), settings.size() - 1, "its settings",
                               error, error_size) != 0)
        return -1;

    /* Firmware: relative to the replay's directory, unless given. */
    snprintf(dir, sizeof dir, "%s", path);
    if (strrchr(dir, '/') != NULL)
        *strrchr(dir, '/') = '\0';
    else
        snprintf(dir, sizeof dir, ".");
    list = s2w_json_member(header, "robots");
    for (count = 0; count < S2W_MAX_ROBOTS; count++) {
        S2wJsonSpan r = s2w_json_element(list, (size_t)count);
        char name[S2W_NAME_MAX + 1];
        char firmware[PATH_MAX];
        char sha[65];
        char full[2 * PATH_MAX + 2];
        const char *load = full;

        if (r.text == NULL)
            break;
        if (!s2w_json_get_string(s2w_json_member(r, "name"), name, sizeof name) ||
            !s2w_json_get_string(s2w_json_member(r, "firmware"), firmware, sizeof firmware) ||
            !s2w_json_get_string(s2w_json_member(r, "sha256"), sha, sizeof sha)) {
            snprintf(error, error_size, "%s: robot %d is not described", path, count);
            return -1;
        }
        if (firmware[0] == '/')
            load = firmware;
        else
            snprintf(full, sizeof full, "%s/%s", dir, firmware);
        if (s2w_entrant_init(&robots[count], name, load, firmware, error, error_size) != 0)
            return -1;
        if (strcmp(robots[count].sha256, sha) != 0) {
            snprintf(error, error_size, "robot %d (%s): %s is not the firmware that was "
                     "recorded (SHA-256 %.12s..., recorded %.12s...)", count, name, load,
                     robots[count].sha256, sha);
            return -1;
        }
    }
    if (count == 0 || s2w_json_element(list, (size_t)count).text != NULL) {
        snprintf(error, error_size, "%s: the replay has %s robots", path,
                 count == 0 ? "no" : "too many");
        return -1;
    }

    config.robot_count = count;
    result->same = true;
    rc = s2w_replay_record(&config, host, robots, (uint32_t)console_max, compare_line, &c,
                           NULL, error, error_size);
    if (rc == S2W_REPLAY_STOPPED)
        return result->same ? -1 : 0; /* by a signal, or at the first difference */
    if (rc != S2W_MATCH_OK)
        return -1;
    if (c.next + 1 < c.starts.size()) {
        result->same = false;
        result->line = c.next + 1;
        result->round = -2;
        snprintf(result->detail, sizeof result->detail,
                 "the match ended before the replay does");
    }
    return 0;
}
