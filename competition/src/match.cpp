/* A match: firmware in the emulator driving robots in the world simulator. */
#include "s2w/match/match.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One robot's side of the link. */
typedef struct MatchRobot {
    S2wEmu *emu;
    S2wRound *report;    /* about 20 KB, so on the heap */
    S2wLinkReader reader;
    bool send_info;      /* a HELLO arrived: the next round starts with an I line */
    bool send_sensors;   /* a SENSE arrived: the next R line carries readings */
    uint32_t move_seq;   /* the last MOVE judged, and its verdict */
    int move_result;
    uint32_t ability_seq;
    int ability_result;
    S2wMatchRobotStats stats;
} MatchRobot;

struct S2wMatch {
    S2wMatchConfig config;
    S2wWorld world;
    MatchRobot robot[S2W_MAX_ROBOTS];
    bool booted;
    char error[512];
};

static void fail(S2wMatch *m, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void fail(S2wMatch *m, const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(m->error, sizeof m->error, fmt, ap);
    va_end(ap);
}

void s2w_match_config_init(S2wMatchConfig *c) {
    memset(c, 0, sizeof *c);
    s2w_world_config_init(&c->world);
    s2w_emu_config_init(&c->emu);
    c->robot_count = 1;
    c->round_ticks = 100000;
    c->boot_ticks = 4000000;
    c->max_rounds = 2000;
}

void s2w_match_close(S2wMatch *m) {
    if (m == NULL)
        return;
    for (int i = 0; i < S2W_MAX_ROBOTS; i++) {
        s2w_emu_close(m->robot[i].emu);
        free(m->robot[i].report);
    }
    delete m;
}

S2wMatch *s2w_match_open(const S2wMatchConfig *c, char *error, size_t error_size) {
    S2wMatch *m;

    if (c->robot_count < 1 || c->robot_count > S2W_MAX_ROBOTS) {
        snprintf(error, error_size, "robot_count must be 1 to %d", S2W_MAX_ROBOTS);
        return NULL;
    }
    if (c->round_ticks == 0 || c->round_ticks > S2W_EMU_MAX_TICKS || c->boot_ticks == 0 ||
        c->boot_ticks > S2W_EMU_MAX_TICKS || c->max_rounds == 0) {
        snprintf(error, error_size, "round_ticks, boot_ticks and max_rounds must be positive "
                                    "and the ticks at most 2^32");
        return NULL;
    }
    for (int i = 0; i < c->robot_count; i++)
        if (c->flash[i] == NULL) {
            snprintf(error, error_size, "robot %d has no flash image", i);
            return NULL;
        }

    m = new S2wMatch();
    m->config = *c;
    m->config.world.robot_count = c->robot_count;
    if (s2w_world_init(&m->world, &m->config.world, error, error_size) != 0) {
        delete m;
        return NULL;
    }
    for (int i = 0; i < c->robot_count; i++) {
        MatchRobot *r = &m->robot[i];
        S2wEmuConfig e = c->emu;
        char why[1024];

        e.flash = c->flash[i];
        r->emu = s2w_emu_open(&e, why, sizeof why);
        if (r->emu == NULL) {
            snprintf(error, error_size, "robot %d: %s", i, why);
            s2w_match_close(m);
            return NULL;
        }
        r->report = (S2wRound *)malloc(sizeof *r->report);
        if (r->report == NULL)
            abort();
        s2w_link_reader_init(&r->reader);
    }
    return m;
}

/* Runs robot i's emulator and reads what its firmware asked for. */
static int run(S2wMatch *m, int i, uint64_t ticks, S2wRobotRound *log) {
    MatchRobot *r = &m->robot[i];
    S2wRequests *q = &log->requests;

    if (s2w_emu_run(r->emu, ticks, log->input, log->input_len, r->report) != S2W_EMU_OK) {
        fail(m, "robot %d: %s", i, s2w_emu_error(r->emu));
        return S2W_MATCH_FAILED;
    }
    log->ran = true;
    log->report = r->report;
    s2w_requests_clear(q);
    s2w_link_read(&r->reader, r->report->uart1, r->report->uart1_len, q);

    r->stats.guest_resets = r->report->guest_resets;
    r->stats.moves += q->moves;
    r->stats.bad_lines += q->bad_lines;
    if (q->hello) {
        /* A new session: verdicts on the old one's requests mean nothing to it. */
        r->stats.hellos++;
        r->send_info = true;
        r->move_seq = 0;
        r->move_result = S2W_RESULT_NONE;
        r->ability_seq = 0;
        r->ability_result = S2W_RESULT_NONE;
    }
    if (q->sense)
        r->send_sensors = true;
    return S2W_MATCH_OK;
}

static void reset_log(S2wRobotRound *log) {
    memset(log, 0, sizeof *log);
    log->action = S2W_STOP;
    log->result = S2W_RESULT_NONE;
}

int s2w_match_boot(S2wMatch *m, S2wMatchRound *log) {
    S2wMatchRound scratch;

    if (log == NULL)
        log = &scratch;
    if (m->booted) {
        fail(m, "the match has already booted");
        return S2W_MATCH_BAD_ARGUMENT;
    }
    log->round = 0;
    for (int i = 0; i < m->config.robot_count; i++) {
        int rc;

        reset_log(&log->robot[i]);
        rc = run(m, i, m->config.boot_ticks, &log->robot[i]);
        if (rc != S2W_MATCH_OK)
            return rc;
        /* Movements and abilities are ignored: the world has not started. */
        m->robot[i].stats.boot_instructions = m->robot[i].report->instructions;
    }
    m->booted = true;
    return S2W_MATCH_OK;
}

/* The lines robot i gets at the start of this round. */
static void format_input(S2wMatch *m, int i, S2wRobotRound *log) {
    MatchRobot *r = &m->robot[i];
    const S2wRobot *wr = &m->world.robot[i];
    const S2wWorldConfig *wc = &m->config.world;
    S2wLinkStatus st;
    size_t len = 0;

    if (r->send_info) {
        S2wLinkInfo info;

        info.cell_mm = wc->cell_mm;
        info.width = m->world.maze.width;
        info.height = m->world.maze.height;
        info.move_rounds = wc->move_rounds;
        info.turn_rounds = wc->turn_rounds;
        info.range_mm = wc->distance_range_mm;
        info.ticks_per_round = m->config.round_ticks;
        len = s2w_link_format_info(&info, log->input, sizeof log->input);
        r->send_info = false;
    }

    st.round = m->world.round + 1;
    st.motion = wr->motion;
    st.at_station = wr->pose.x == m->world.maze.station.x && wr->pose.y == m->world.maze.station.y;
    st.move_seq = r->move_seq;
    st.move_result = r->move_result;
    st.ability_seq = r->ability_seq;
    st.ability_result = r->ability_result;
    st.has_sensors = r->send_sensors;
    if (st.has_sensors) {
        /* Taken now: after the last round's movements, before this round's. */
        s2w_world_sense(&m->world, i, &st.sensors);
        log->sent_sensors = true;
        log->sensors = st.sensors;
        r->stats.senses++;
        r->send_sensors = false;
    }
    len += s2w_link_format_status(&st, log->input + len, sizeof log->input - len);
    log->input_len = len;
}

/* Abilities do not exist yet: every real one is refused. */
static int judge_ability(uint32_t value) {
    if (value == 0)
        return S2W_RESULT_NONE;
    return value <= 4 ? S2W_LINK_UNAVAILABLE : S2W_RESULT_INVALID;
}

int s2w_match_round(S2wMatch *m, S2wMatchRound *log) {
    S2wMatchRound scratch;
    S2wAction actions[S2W_MAX_ROBOTS];
    S2wResult results[S2W_MAX_ROBOTS];
    bool valid[S2W_MAX_ROBOTS];

    if (log == NULL)
        log = &scratch;
    if (!m->booted) {
        fail(m, "boot the match first");
        return S2W_MATCH_BAD_ARGUMENT;
    }
    if (s2w_match_over(m)) {
        fail(m, "the match is over");
        return S2W_MATCH_BAD_ARGUMENT;
    }

    log->round = m->world.round + 1;
    for (int i = 0; i < m->config.robot_count; i++) {
        MatchRobot *r = &m->robot[i];
        S2wRobotRound *lr = &log->robot[i];
        const S2wRequests *q = &lr->requests;
        int rc;

        reset_log(lr);
        actions[i] = S2W_STOP;
        valid[i] = true;
        if (m->world.robot[i].finished_round >= 0)
            continue; /* arrived: nothing left to do */

        format_input(m, i, lr);
        rc = run(m, i, m->config.round_ticks, lr);
        if (rc != S2W_MATCH_OK)
            return rc;
        r->stats.instructions += r->report->instructions;

        if (q->move) {
            valid[i] = q->move_value <= S2W_STOP;
            actions[i] = valid[i] ? (S2wAction)q->move_value : S2W_STOP;
        }
        if (q->ability) {
            r->ability_seq = q->ability_seq;
            r->ability_result = judge_ability(q->ability_value);
        }
    }

    s2w_world_step(&m->world, actions, results);

    for (int i = 0; i < m->config.robot_count; i++) {
        MatchRobot *r = &m->robot[i];
        S2wRobotRound *lr = &log->robot[i];

        if (!lr->requests.move)
            continue;
        lr->action = actions[i];
        lr->result = valid[i] ? (int)results[i] : (int)S2W_RESULT_INVALID;
        r->move_seq = lr->requests.move_seq;
        r->move_result = lr->result;
    }
    return S2W_MATCH_OK;
}

bool s2w_match_over(const S2wMatch *m) {
    return s2w_world_all_finished(&m->world) || m->world.round >= m->config.max_rounds;
}

int s2w_match_play(S2wMatch *m) {
    int rc = m->booted ? S2W_MATCH_OK : s2w_match_boot(m, NULL);

    while (rc == S2W_MATCH_OK && !s2w_match_over(m))
        rc = s2w_match_round(m, NULL);
    return rc;
}

const S2wWorld *s2w_match_world(const S2wMatch *m) {
    return &m->world;
}

void s2w_match_robot_stats(const S2wMatch *m, int robot, S2wMatchRobotStats *stats) {
    *stats = m->robot[robot].stats;
}

const char *s2w_match_error(const S2wMatch *m) {
    return m->error;
}
