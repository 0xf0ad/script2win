/* A match: firmware in the emulator driving robots in the world simulator. */
#include "s2w/match/match.h"

#include <inttypes.h>
#include <limits.h>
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
    uint32_t hack_sent;  /* the round of the last hacker's answer sent, 0: none */
    uint64_t last_instructions; /* executed in its previous round */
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
    c->seed = 1;
    c->robot_count = 1;
    c->round_ticks = 100000;
    c->boot_ticks = 4000000;
    c->max_rounds = 2000;
    c->sequential = false;
}

uint64_t s2w_match_guest_seed(uint64_t seed, int robot) {
    S2wRng rng;

    s2w_rng_seed(&rng, seed, S2W_STREAM_GUEST + (uint64_t)robot);
    return s2w_rng_next(&rng);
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
    /* The link carries numbers up to 2^31 - 1, ticks_per_round among them. */
    if (c->round_ticks == 0 || c->round_ticks > INT32_MAX || c->boot_ticks == 0 ||
        c->boot_ticks > S2W_EMU_MAX_TICKS || c->max_rounds == 0) {
        snprintf(error, error_size, "round_ticks (at most 2^31 - 1), boot_ticks (at most "
                                    "2^32) and max_rounds must be positive");
        return NULL;
    }
    /*
     * An ability's instructions come out of one round: at most all of it, and
     * then the robot does not run in that round.
     */
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        const S2wAbilityConfig *ab = &c->world.ability[a];

        if (ab->enabled && ab->compute >= 0 && (uint64_t)ab->compute > c->round_ticks) {
            snprintf(error, error_size, "the %s's compute (%" PRId64 ") must be at most "
                     "round_ticks (%" PRIu64 ")", s2w_ability_name(a), ab->compute,
                     c->round_ticks);
            return NULL;
        }
    }
    for (int i = 0; i < c->robot_count; i++) {
        if (c->flash[i] == NULL) {
            snprintf(error, error_size, "robot %d has no flash image", i);
            return NULL;
        }
    }

    m = new S2wMatch();
    m->config = *c;
    m->config.world.robot_count = c->robot_count;
    m->config.world.maze.seed = c->seed;
    if (s2w_world_init(&m->world, &m->config.world, error, error_size) != 0) {
        delete m;
        return NULL;
    }
    for (int i = 0; i < c->robot_count; i++) {
        MatchRobot *r = &m->robot[i];
        S2wEmuConfig e = c->emu;
        char why[1024];

        e.flash = c->flash[i];
        e.seed = s2w_match_guest_seed(c->seed, i);
        r->emu = s2w_emu_open(&e, why, sizeof why);
        if (r->emu == NULL) {
            snprintf(error, error_size, "robot %d: %s", i, why);
            s2w_match_close(m);
            return NULL;
        }
        r->report = (S2wRound *)malloc(sizeof *r->report);
        if (r->report == NULL)
            abort();
        r->stats.failed_round = -1;
        s2w_link_reader_init(&r->reader);
    }
    return m;
}

bool s2w_match_place(S2wMatch *m, int robot, S2wPose pose) {
    return !m->booted && robot >= 0 && robot < m->config.robot_count &&
           s2w_world_place(&m->world, robot, pose);
}

/*
 * Starts robot i's emulator on its input and budget; s2w_emu_finish() comes in
 * finish(). Both return the emulator's code: S2W_EMU_OK, or what went wrong.
 */
static int start(S2wMatch *m, int i, const S2wRobotRound *log) {
    MatchRobot *r = &m->robot[i];
    int rc = s2w_emu_start(r->emu, log->ticks, log->input, log->input_len);

    if (rc != S2W_EMU_OK)
        fail(m, "robot %d: %s", i, s2w_emu_error(r->emu));
    return rc;
}

/* Waits for robot i's run, charges its instructions and reads what it asked for. */
static int finish(S2wMatch *m, int i, S2wRobotRound *log) {
    MatchRobot *r = &m->robot[i];
    S2wRequests *q = &log->requests;
    int rc = s2w_emu_finish(r->emu, r->report);

    if (rc != S2W_EMU_OK) {
        fail(m, "robot %d: %s", i, s2w_emu_error(r->emu));
        return rc;
    }
    log->ran = true;
    log->report = r->report;
    s2w_world_spend_cpu(&m->world, i, r->report->instructions);
    s2w_requests_clear(q);
    s2w_link_read(&r->reader, r->report->uart1, r->report->uart1_len, q);

    r->stats.guest_resets = r->report->guest_resets;
    r->stats.moves += q->moves;
    r->stats.bad_lines += q->bad_lines;
    if (q->hello) {
        /* A new session: verdicts on the old one's requests mean nothing to it. */
        r->stats.hellos++;
        r->stats.protocol = q->hello_version;
        r->send_info = true;
        r->move_seq = 0;
        r->move_result = S2W_RESULT_NONE;
        r->ability_seq = 0;
        r->ability_result = S2W_RESULT_NONE;
    }
    if (q->sense)
        r->send_sensors = true;
    return S2W_EMU_OK;
}

/*
 * Runs `count` robots (`which`), each for its log's ticks: all started before
 * any is waited for, or one after another if the config says so. A robot whose
 * emulator fails is out; the match is void only if they all fail at once.
 */
static int run_robots(S2wMatch *m, const int *which, int count, S2wMatchRound *log) {
    int rc[S2W_MAX_ROBOTS];
    int failed = 0;

    for (int k = 0; k < count; k++) {
        rc[k] = start(m, which[k], &log->robot[which[k]]);
        if (rc[k] == S2W_EMU_OK && m->config.sequential)
            rc[k] = finish(m, which[k], &log->robot[which[k]]);
    }
    for (int k = 0; k < count && !m->config.sequential; k++)
        if (rc[k] == S2W_EMU_OK)
            rc[k] = finish(m, which[k], &log->robot[which[k]]);

    for (int k = 0; k < count; k++) {
        if (rc[k] == S2W_EMU_OK)
            continue;
        if (rc[k] == S2W_EMU_BAD_ARGUMENT)
            return S2W_MATCH_FAILED; /* a mistake made here, not the robot's */
        m->robot[which[k]].stats.failed_round = log->round;
        s2w_world_switch_off(&m->world, which[k]);
        failed++;
    }
    return failed == m->config.robot_count ? S2W_MATCH_FAILED : S2W_MATCH_OK;
}

static void reset_log(S2wRobotRound *log) {
    memset(log, 0, sizeof *log);
    log->action = S2W_STOP;
    log->result = S2W_RESULT_NONE;
    log->ability_result = S2W_RESULT_NONE;
}

int s2w_match_boot(S2wMatch *m, S2wMatchRound *log) {
    S2wMatchRound scratch;
    int which[S2W_MAX_ROBOTS];
    int rc;

    if (log == NULL)
        log = &scratch;
    if (m->booted) {
        fail(m, "the match has already booted");
        return S2W_MATCH_BAD_ARGUMENT;
    }
    log->round = 0;
    for (int i = 0; i < m->config.robot_count; i++) {
        reset_log(&log->robot[i]);
        log->robot[i].ticks = m->config.boot_ticks;
        which[i] = i;
    }
    rc = run_robots(m, which, m->config.robot_count, log);
    if (rc != S2W_MATCH_OK)
        return rc;
    for (int i = 0; i < m->config.robot_count; i++) {
        /* Movements and abilities are ignored: the world has not started. */
        if (log->robot[i].ran)
            m->robot[i].stats.boot_instructions = m->robot[i].report->instructions;
        log->robot[i].battery = m->world.robot[i].energy.battery;
    }
    m->booted = true;
    return S2W_MATCH_OK;
}

/* The lines robot i gets at the start of this round; readings are charged here. */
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
        info.energy = wc->energy;
        len = s2w_link_format_info(&info, log->input, sizeof log->input);
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++)
            len += s2w_link_format_ability(a, &wc->ability[a], log->input + len,
                                           sizeof log->input - len);
        r->send_info = false;
    }
    /*
     * The station's answer to a hacker, in the first round the robot runs
     * after using it: the next one, unless its instructions took that round.
     */
    if (wr->hack.round != 0 && wr->hack.round != r->hack_sent) {
        len += s2w_link_format_hack(&wr->hack, log->input + len, sizeof log->input - len);
        r->hack_sent = wr->hack.round;
    }

    st.has_sensors = r->send_sensors;
    if (st.has_sensors) {
        /* Taken now: after the last round's movements, before this round's. */
        s2w_world_sense(&m->world, i, &st.sensors);
        log->sent_sensors = true;
        log->sensors = st.sensors;
        r->stats.senses++;
        r->send_sensors = false;
    }
    st.round = m->world.round + 1;
    st.motion = wr->motion;
    st.at_station = wr->pose.x == m->world.maze.station.x && wr->pose.y == m->world.maze.station.y;
    st.battery = wr->energy.battery; /* after this round's reading */
    st.instructions = r->last_instructions;
    st.move_seq = r->move_seq;
    st.move_result = r->move_result;
    st.ability_seq = r->ability_seq;
    st.ability_result = r->ability_result;
    len += s2w_link_format_status(&st, log->input + len, sizeof log->input - len);
    log->input_len = len;
}

int s2w_match_round(S2wMatch *m, S2wMatchRound *log) {
    S2wMatchRound scratch;
    S2wCommand commands[S2W_MAX_ROBOTS];
    S2wVerdict verdicts[S2W_MAX_ROBOTS];
    bool valid[S2W_MAX_ROBOTS];
    int which[S2W_MAX_ROBOTS] = {0};
    int count = 0;
    int rc;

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

    /* Who runs this round, and what each is told. */
    log->round = m->world.round + 1;
    for (int i = 0; i < m->config.robot_count; i++) {
        reset_log(&log->robot[i]);
        commands[i].action = S2W_STOP;
        commands[i].ability = S2W_ABILITY_NONE;
        valid[i] = true;
        if (!s2w_world_racing(&m->world, i) || !s2w_world_has_power(&m->world, i))
            continue; /* arrived, or out of energy: its firmware is off */
        /* Its last ability's instructions run first (open() keeps them within the budget). */
        log->robot[i].ticks = m->config.round_ticks - (uint64_t)m->world.robot[i].compute_due;
        if (log->robot[i].ticks == 0) {
            /* They take the whole round: its input waits for the next one. */
            m->robot[i].last_instructions = 0; /* the firmware executes nothing in it */
            continue;
        }
        format_input(m, i, &log->robot[i]);
        if (s2w_world_has_power(&m->world, i))
            which[count++] = i; /* the reading may have taken the last of it */
    }

    rc = run_robots(m, which, count, log);
    if (rc != S2W_MATCH_OK)
        return rc;

    for (int k = 0; k < count; k++) {
        int i = which[k];
        MatchRobot *r = &m->robot[i];
        const S2wRequests *q = &log->robot[i].requests;
        uint64_t n;

        if (!log->robot[i].ran)
            continue; /* its emulator failed, and left no report */
        n = r->report->instructions;
        r->stats.instructions += n;
        r->stats.rounds_run++;
        r->stats.busy_rounds += n == log->robot[i].ticks;
        if (n > r->stats.peak_instructions)
            r->stats.peak_instructions = n;
        r->last_instructions = n;
        /* Requests from a robot whose battery ran out this round are refused by the world. */
        if (q->move) {
            valid[i] = q->move_value <= S2W_STOP;
            commands[i].action = valid[i] ? (S2wAction)q->move_value : S2W_STOP;
        }
        if (q->ability) /* the world judges the number; one too large for an int is invalid */
            commands[i].ability = q->ability_value <= INT32_MAX ? (int)q->ability_value : -1;
    }

    s2w_world_play(&m->world, commands, verdicts);

    for (int i = 0; i < m->config.robot_count; i++) {
        MatchRobot *r = &m->robot[i];
        S2wRobotRound *lr = &log->robot[i];

        lr->battery = m->world.robot[i].energy.battery;
        if (lr->requests.ability) {
            lr->ability_result = verdicts[i].ability;
            r->ability_seq = lr->requests.ability_seq;
            r->ability_result = lr->ability_result;
            r->stats.abilities++;
        }
        if (!lr->requests.move)
            continue;
        lr->action = commands[i].action;
        lr->result = valid[i] ? (int)verdicts[i].action : (int)S2W_RESULT_INVALID;
        r->move_seq = lr->requests.move_seq;
        r->move_result = lr->result;
    }
    return S2W_MATCH_OK;
}

bool s2w_match_over(const S2wMatch *m) {
    return s2w_world_over(&m->world) || m->world.round >= m->config.max_rounds;
}

const S2wWorld *s2w_match_world(const S2wMatch *m) {
    return &m->world;
}

const S2wMatchConfig *s2w_match_settings(const S2wMatch *m) {
    return &m->config;
}

void s2w_match_outcome(const S2wWorld *w, S2wOutcome *o) {
    std::vector<int> distance;
    int64_t best_round = -1;
    int count = 0;

    s2w_maze_distances(&w->maze, w->maze.station.x, w->maze.station.y, &distance);
    o->winner = -1;
    for (int i = 0; i < S2W_MAX_ROBOTS; i++)
        o->path_left[i] = 0;
    for (int i = 0; i < w->robot_count; i++) {
        const S2wRobot *r = &w->robot[i];
        int d = distance[(size_t)(r->pose.y * w->maze.width + r->pose.x)];

        o->path_left[i] = r->finished_round >= 0 ? 0 : d < 0 ? INT_MAX : d;
        if (r->finished_round >= 0 && (best_round < 0 || r->finished_round < best_round))
            best_round = r->finished_round;
    }
    if (best_round < 0) {
        o->reason = S2W_OUTCOME_NOBODY_ARRIVED;
        return;
    }
    for (int i = 0; i < w->robot_count; i++)
        if (w->robot[i].finished_round == best_round) {
            o->winner = i;
            count++;
        }
    o->reason = count == 1 ? S2W_OUTCOME_ARRIVED_FIRST : S2W_OUTCOME_SAME_ROUND;
    if (count != 1)
        o->winner = -1;
}

const char *s2w_outcome_reason_name(S2wOutcomeReason reason) {
    switch (reason) {
    case S2W_OUTCOME_ARRIVED_FIRST:  return "arrived first";
    case S2W_OUTCOME_SAME_ROUND:     return "arrived in the same round";
    case S2W_OUTCOME_NOBODY_ARRIVED: return "nobody arrived";
    }
    return "?";
}

void s2w_match_robot_stats(const S2wMatch *m, int robot, S2wMatchRobotStats *stats) {
    *stats = m->robot[robot].stats;
}

const char *s2w_match_robot_error(const S2wMatch *m, int robot) {
    return s2w_emu_error(m->robot[robot].emu);
}

const char *s2w_match_error(const S2wMatch *m) {
    return m->error;
}
