#include "s2w/match/ability_stats.h"

#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "s2w/match/json.h"

#define CELLS_MAX 64 /* the most columns read from a robot's row */

/* ---- reading a replay --------------------------------------------------- */

static uint64_t fnv(uint64_t h, const char *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)p[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

/* The index of `name` in the header's columns, or -1. */
static int column(S2wJsonSpan columns, const char *name) {
    S2wJsonSpan cell[CELLS_MAX];
    long n = s2w_json_elements(columns, cell, CELLS_MAX);
    char text[32];

    for (long k = 0; k < n && k < CELLS_MAX; k++)
        if (s2w_json_get_string(cell[k], text, sizeof text) && strcmp(text, name) == 0)
            return (int)k;
    return -1;
}

static bool get_int(S2wJsonSpan v, int64_t lo, int64_t hi, int64_t *out) {
    return s2w_json_get_int(v, out) && *out >= lo && *out <= hi;
}

/* What one replay says, before it is appended. */
typedef struct Reading {
    int robots;
    S2wAbilityEntry entry[S2W_MAX_ROBOTS];
    int ability_col;
    int result_col;
    uint64_t key;
} Reading;

static int bad(char *error, size_t size, const char *path, size_t line, const char *what) {
    snprintf(error, size, "%s, line %zu: %s", path, line, what);
    return S2W_ABILITY_BAD_REPLAY;
}

/* The header: robots, abilities and columns. */
static int read_header(const char *path, S2wJsonSpan h, Reading *r, char *error, size_t size) {
    S2wJsonSpan robot[S2W_MAX_ROBOTS];
    S2wJsonSpan ability[S2W_ABILITY_COUNT];
    S2wJsonSpan columns;
    char format[32];
    int64_t version;
    long n;

    if (!s2w_json_get_string(s2w_json_member(h, "format"), format, sizeof format) ||
        strcmp(format, "s2w-replay") != 0) {
        snprintf(error, size, "%s: not a replay", path);
        return S2W_ABILITY_NOT_A_REPLAY;
    }
    if (!s2w_json_get_int(s2w_json_member(h, "version"), &version) ||
        version != S2W_REPLAY_VERSION)
        return bad(error, size, path, 1, "a replay of another version");
    n = s2w_json_elements(s2w_json_member(h, "robots"), robot, S2W_MAX_ROBOTS);
    if (n < 1 || n > S2W_MAX_ROBOTS)
        return bad(error, size, path, 1, "no robots, or too many");
    r->robots = (int)n;
    r->key = fnv(UINT64_C(14695981039346656037), "", 0);
    {
        S2wJsonSpan settings = s2w_json_member(h, "settings");

        if (settings.text == NULL)
            return bad(error, size, path, 1, "no settings");
        r->key = fnv(r->key, settings.text, settings.len);
    }
    for (int i = 0; i < r->robots; i++) {
        S2wAbilityEntry *e = &r->entry[i];

        memset(e, 0, sizeof *e);
        e->robots = r->robots;
        if (!s2w_json_get_string(s2w_json_member(robot[i], "name"), e->name, sizeof e->name) ||
            !s2w_json_get_string(s2w_json_member(robot[i], "sha256"), e->sha256,
                                 sizeof e->sha256) ||
            strlen(e->sha256) != 64)
            return bad(error, size, path, 1, "a robot without a name or firmware hash");
        r->key = fnv(r->key, e->name, strlen(e->name) + 1);
        r->key = fnv(r->key, e->sha256, 64);
    }
    n = s2w_json_elements(s2w_json_member(h, "abilities"), ability, S2W_ABILITY_COUNT);
    if (n != S2W_ABILITY_COUNT - 1)
        return bad(error, size, path, 1, "not one entry per ability");
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        S2wJsonSpan s = ability[a - S2W_SPEAKER];
        char name[32];
        bool enabled;
        int64_t cooldown;

        if (!s2w_json_get_string(s2w_json_member(s, "name"), name, sizeof name) ||
            strcmp(name, s2w_ability_name(a)) != 0 ||
            !s2w_json_get_bool(s2w_json_member(s, "enabled"), &enabled) ||
            !get_int(s2w_json_member(s, "cooldown"), 1, INT32_MAX, &cooldown))
            return bad(error, size, path, 1, "abilities out of order or without settings");
        for (int i = 0; i < r->robots; i++) {
            r->entry[i].ability[a].enabled = enabled;
            r->entry[i].ability[a].cooldown = (int)cooldown;
        }
    }
    columns = s2w_json_member(h, "columns");
    r->ability_col = column(columns, "ability");
    r->result_col = column(columns, "ability_result");
    if (r->ability_col < 0 || r->result_col < 0)
        return bad(error, size, path, 1, "no ability or ability_result column");
    return S2W_ABILITY_READ_OK;
}

/* A round line: who asked for which ability, and who was told it was cooling down. */
static int read_round(const char *path, size_t line, S2wJsonSpan l, Reading *r, char *error,
                      size_t size) {
    S2wJsonSpan row[S2W_MAX_ROBOTS];
    S2wJsonSpan cell[CELLS_MAX];
    int need = (r->ability_col > r->result_col ? r->ability_col : r->result_col) + 1;

    if (s2w_json_elements(s2w_json_member(l, "robots"), row, S2W_MAX_ROBOTS) != r->robots)
        return bad(error, size, path, line, "not one row per robot");
    for (int i = 0; i < r->robots; i++) {
        int64_t ability, result;

        if (s2w_json_elements(row[i], cell, (size_t)need) < need ||
            !s2w_json_get_int(cell[r->ability_col], &ability) ||
            !s2w_json_get_int(cell[r->result_col], &result))
            return bad(error, size, path, line, "a robot's row is too short");
        if (ability < S2W_SPEAKER || ability >= S2W_ABILITY_COUNT)
            continue; /* none asked for, or not an ability */
        r->entry[i].ability[ability].asked++;
        if (result == S2W_RESULT_COOLDOWN)
            r->entry[i].ability[ability].cooling++;
    }
    return S2W_ABILITY_READ_OK;
}

/* The end line: who won, when each arrived, and each one's counters. */
static int read_end(const char *path, size_t line, S2wJsonSpan l, Reading *r, char *error,
                    size_t size) {
    S2wJsonSpan finished[S2W_MAX_ROBOTS];
    S2wJsonSpan left[S2W_MAX_ROBOTS];
    S2wJsonSpan stats[S2W_MAX_ROBOTS];
    int64_t rounds, winner;
    int64_t arrived[S2W_MAX_ROBOTS], path_left[S2W_MAX_ROBOTS];
    int64_t first = -1;
    bool ahead[S2W_MAX_ROBOTS] = {false};
    int tied = 0, best = -1;

    r->key = fnv(r->key, l.text, l.len);
    if (!get_int(s2w_json_member(l, "rounds"), 0, UINT32_MAX, &rounds) ||
        !get_int(s2w_json_member(l, "winner"), -1, r->robots - 1, &winner) ||
        s2w_json_elements(s2w_json_member(l, "finished"), finished, S2W_MAX_ROBOTS) !=
            r->robots ||
        s2w_json_elements(s2w_json_member(l, "path_left"), left, S2W_MAX_ROBOTS) != r->robots ||
        s2w_json_elements(s2w_json_member(l, "stats"), stats, S2W_MAX_ROBOTS) != r->robots)
        return bad(error, size, path, line, "an end line without the result");
    for (int i = 0; i < r->robots; i++) {
        S2wJsonSpan used[S2W_ABILITY_COUNT], landed[S2W_ABILITY_COUNT];
        S2wAbilityEntry *e = &r->entry[i];

        if (!get_int(finished[i], -1, rounds, &arrived[i]) ||
            !get_int(left[i], 0, INT32_MAX, &path_left[i]) ||
            s2w_json_elements(s2w_json_member(stats[i], "used"), used, S2W_ABILITY_COUNT) !=
                S2W_ABILITY_COUNT - 1 ||
            s2w_json_elements(s2w_json_member(stats[i], "landed"), landed, S2W_ABILITY_COUNT) !=
                S2W_ABILITY_COUNT - 1)
            return bad(error, size, path, line, "a robot's result or counters are missing");
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
            int64_t u, k;

            if (!get_int(used[a - S2W_SPEAKER], 0, UINT32_MAX, &u) ||
                !get_int(landed[a - S2W_SPEAKER], 0, UINT32_MAX, &k))
                return bad(error, size, path, line, "a robot's ability counters are bad");
            e->ability[a].used = (uint32_t)u;
            e->ability[a].landed = (uint32_t)k;
        }
        e->rounds = (uint32_t)(arrived[i] >= 0 ? arrived[i] : rounds);
        if (arrived[i] >= 0 && (first < 0 || arrived[i] < first))
            first = arrived[i];
    }
    /*
     * The robots the rule puts first, as s2w_match_outcome() does: the first to
     * arrive wins, several arriving first draw, and if nobody arrived all draw.
     */
    for (int i = 0; i < r->robots; i++)
        if (first < 0 || arrived[i] == first) {
            ahead[i] = true;
            tied++;
            best = i;
        }
    if (first >= 0 && tied == 1 ? winner != best : winner != -1)
        return bad(error, size, path, line, "the winner does not follow from the result");
    for (int i = 0; i < r->robots; i++)
        r->entry[i].score = ahead[i] ? 1.0 / tied : 0.0;
    return S2W_ABILITY_READ_OK;
}

int s2w_ability_read_replay(const char *path, std::vector<S2wAbilityEntry> *out, uint64_t *key,
                            char *error, size_t error_size) {
    std::vector<char> text;
    Reading r;
    size_t start = 0, line = 0;
    bool header = false, ended = false;

    if (s2w_read_file(path, &text, error, error_size) != 0)
        return S2W_ABILITY_BAD_REPLAY;
    while (start < text.size()) {
        const char *nl = (const char *)memchr(text.data() + start, '\n', text.size() - start);
        size_t end = nl != NULL ? (size_t)(nl - text.data()) : text.size();
        S2wJsonSpan l = s2w_json_span(text.data() + start, end - start);
        int rc;

        start = end + 1;
        line++;
        if (l.len == 0)
            continue;
        if (!header) {
            rc = read_header(path, l, &r, error, error_size);
            header = true;
        } else if (ended)
            rc = bad(error, error_size, path, line, "a line after the end line");
        else if (s2w_json_member(l, "end").text != NULL) {
            rc = read_end(path, line, l, &r, error, error_size);
            ended = true;
        } else
            rc = read_round(path, line, l, &r, error, error_size);
        if (rc != S2W_ABILITY_READ_OK)
            return rc;
    }
    if (!header) {
        snprintf(error, error_size, "%s: not a replay", path);
        return S2W_ABILITY_NOT_A_REPLAY;
    }
    if (!ended) {
        snprintf(error, error_size, "%s: cut short, with no end line", path);
        return S2W_ABILITY_UNFINISHED;
    }
    for (int i = 0; i < r.robots; i++)
        out->push_back(r.entry[i]);
    *key = r.key;
    return S2W_ABILITY_READ_OK;
}

/* ---- the summary -------------------------------------------------------- */

static int compare_robots(const void *pa, const void *pb) {
    const S2wAbilityRobot *a = (const S2wAbilityRobot *)pa;
    const S2wAbilityRobot *b = (const S2wAbilityRobot *)pb;
    int c = strcmp(a->name, b->name);

    if (c == 0)
        c = strcmp(a->sha256, b->sha256);
    if (c == 0)
        c = a->robots - b->robots;
    return c;
}

static S2wAbilityRobot *robot_of(std::vector<S2wAbilityRobot> *robots,
                                 const S2wAbilityEntry *e) {
    S2wAbilityRobot r;

    for (size_t i = 0; i < robots->size(); i++) {
        S2wAbilityRobot *g = &(*robots)[i];

        if (g->robots == e->robots && strcmp(g->name, e->name) == 0 &&
            strcmp(g->sha256, e->sha256) == 0)
            return g;
    }
    memset(&r, 0, sizeof r);
    memcpy(r.name, e->name, sizeof r.name);
    memcpy(r.sha256, e->sha256, sizeof r.sha256);
    r.robots = e->robots;
    robots->push_back(r);
    return &robots->back();
}

/* Whether robots that used ability `a` won more often in those matches. */
static void effect_of(const std::vector<S2wAbilityRobot> *robots, int a, S2wAbilityEffect *f) {
    double sum = 0, weights = 0, spread = 0;

    memset(f, 0, sizeof *f);
    for (size_t i = 0; i < robots->size(); i++) {
        const S2wAbilityRobot *g = &(*robots)[i];
        double used = g->used[a], unused = g->matches - g->used[a];
        double mean_used, mean_unused, squares, w, v;

        if (g->used[a] == 0 || g->used[a] == g->matches)
            continue;
        mean_used = g->score_used[a] / used;
        mean_unused = g->score_unused[a] / unused;
        /* Pooled variance of its scores around the two means; 1/4, the most a share in
         * [0, 1] can have, when there is too little to tell. */
        squares = g->square_used[a] - used * mean_used * mean_used + g->square_unused[a] -
                  unused * mean_unused * mean_unused;
        v = used + unused > 2 ? squares / (used + unused - 2) : 0.25;
        if (v < 0)
            v = 0;
        w = used * unused / (used + unused);
        sum += w * (mean_used - mean_unused);
        weights += w;
        spread += w * v;
        f->used += g->used[a];
        f->unused += g->matches - g->used[a];
        f->off += g->off[a];
    }
    if (weights > 0) {
        f->difference = sum / weights;
        f->half_width = 1.96 * sqrt(spread) / weights;
    }
}

void s2w_ability_summarise(const std::vector<S2wAbilityEntry> *entries, double margin,
                           S2wAbilitySummary *s, std::vector<S2wAbilityRobot> *robots) {
    memset(s, 0, sizeof *s);
    s->margin = margin;
    robots->clear();
    for (size_t k = 0; k < entries->size(); k++) {
        const S2wAbilityEntry *e = &(*entries)[k];
        S2wAbilityRobot *g = robot_of(robots, e);

        s->entries++;
        if (s->fewest_robots == 0 || e->robots < s->fewest_robots)
            s->fewest_robots = e->robots;
        if (e->robots > s->most_robots)
            s->most_robots = e->robots;
        g->matches++;
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
            const S2wAbilityTally *t = &e->ability[a];
            S2wAbilityUse *u = &s->use[a];
            uint32_t cooldown = t->cooldown > 0 ? (uint32_t)t->cooldown : 1;

            if (t->enabled) {
                u->matches++;
                u->used_in += t->used > 0;
                u->uses += t->used;
                u->landed += t->landed;
                u->asked += t->asked;
                u->cooling += t->cooling;
                u->rounds += e->rounds;
                /* One use every `cooldown` rounds, from round 1. */
                u->most += ((uint64_t)e->rounds + cooldown - 1) / cooldown;
                s->uses += t->used;
            } else {
                g->off[a]++;
            }
            if (t->enabled && t->used > 0) {
                g->used[a]++;
                g->score_used[a] += e->score;
                g->square_used[a] += e->score * e->score;
            } else {
                g->score_unused[a] += e->score;
                g->square_unused[a] += e->score * e->score;
            }
        }
    }
    if (!robots->empty())
        qsort(robots->data(), robots->size(), sizeof (*robots)[0], compare_robots);
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        S2wAbilityEffect *f = &s->effect[a];

        effect_of(robots, a, f);
        if (s->use[a].matches == 0)
            f->verdict = S2W_VERDICT_SWITCHED_OFF;
        else if (s->use[a].uses == 0)
            f->verdict = S2W_VERDICT_NEVER_USED;
        else if (f->used == 0)
            f->verdict = S2W_VERDICT_NO_CONTRAST;
        else if (f->used < S2W_VERDICT_MIN_MATCHES || f->unused < S2W_VERDICT_MIN_MATCHES)
            f->verdict = S2W_VERDICT_TOO_FEW;
        else if (f->difference >= margin && f->difference - f->half_width > 0)
            f->verdict = S2W_VERDICT_OVERUSED;
        else if (f->difference <= -margin && f->difference + f->half_width < 0)
            f->verdict = S2W_VERDICT_WINS_LESS;
        else
            f->verdict = S2W_VERDICT_NO_CLEAR_DIFFERENCE;
    }
}

const char *s2w_ability_verdict_text(S2wAbilityVerdict verdict) {
    switch (verdict) {
    case S2W_VERDICT_SWITCHED_OFF:        return "switched off in every match";
    case S2W_VERDICT_NEVER_USED:          return "never used";
    case S2W_VERDICT_NO_CONTRAST:         return "cannot tell: each robot used it always or never";
    case S2W_VERDICT_TOO_FEW:             return "too few matches to tell";
    case S2W_VERDICT_NO_CLEAR_DIFFERENCE: return "no clear difference";
    case S2W_VERDICT_OVERUSED:            return "OVERUSED: wins more when used";
    case S2W_VERDICT_WINS_LESS:           return "wins less when used";
    }
    return "?";
}

/* ---- the report --------------------------------------------------------- */

static void say(std::vector<char> *out, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

static void say(std::vector<char> *out, const char *format, ...) {
    char buf[512];
    va_list ap;
    int n;

    va_start(ap, format);
    n = vsnprintf(buf, sizeof buf, format, ap);
    va_end(ap);
    if (n > 0)
        out->insert(out->end(), buf, buf + (n < (int)sizeof buf ? n : (int)sizeof buf - 1));
}

/* `part` of `whole` as a whole percentage, or "-" when there is no whole. */
static void percent(char *buf, size_t size, double part, double whole) {
    if (whole > 0)
        snprintf(buf, size, "%.0f%%", 100.0 * part / whole);
    else
        snprintf(buf, size, "-");
}

static void ratio(char *buf, size_t size, double part, double whole) {
    if (whole > 0)
        snprintf(buf, size, "%.2f", part / whole);
    else
        snprintf(buf, size, "-");
}

/* A difference in score, in points of win rate: "+12.5". */
static void points(char *buf, size_t size, double difference) {
    snprintf(buf, size, "%+.1f", 100.0 * difference);
}

/* A robot's name, with the start of its firmware hash when another firmware has that name. */
static void label(const std::vector<S2wAbilityRobot> *robots, size_t i, char *buf, size_t size) {
    const S2wAbilityRobot *g = &(*robots)[i];

    for (size_t j = 0; j < robots->size(); j++)
        if (strcmp((*robots)[j].name, g->name) == 0 &&
            strcmp((*robots)[j].sha256, g->sha256) != 0) {
            snprintf(buf, size, "%s@%.8s", g->name, g->sha256);
            return;
        }
    snprintf(buf, size, "%s", g->name);
}

void s2w_ability_report(const S2wAbilitySummary *s, const std::vector<S2wAbilityRobot> *robots,
                        std::vector<char> *out) {
    int width = 5; /* "robot" */
    bool mixed = s->fewest_robots != s->most_robots;

    if (s->fewest_robots == s->most_robots)
        say(out, "%" PRIu64 " robots' matches, in matches of %d robots.\n", s->entries,
            s->most_robots);
    else
        say(out, "%" PRIu64 " robots' matches, in matches of %d to %d robots.\n", s->entries,
            s->fewest_robots, s->most_robots);

    say(out, "\nUse, in the robots' matches with the ability switched on:\n\n");
    say(out, "           robots'   used   uses per   share    of the   asked while   landed\n");
    say(out, "ability    matches     in      match  of uses     most       cooling  per use\n");
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        const S2wAbilityUse *u = &s->use[a];
        char in[16], per[16], share[16], most[16], cooling[16], landed[16];

        percent(in, sizeof in, (double)u->used_in, (double)u->matches);
        ratio(per, sizeof per, (double)u->uses, (double)u->matches);
        percent(share, sizeof share, (double)u->uses, (double)s->uses);
        percent(most, sizeof most, (double)u->uses, (double)u->most);
        percent(cooling, sizeof cooling, (double)u->cooling, (double)u->asked);
        ratio(landed, sizeof landed, (double)u->landed, (double)u->uses);
        say(out, "%-9s %8" PRIu64 " %6s %10s %8s %8s %13s %8s\n", s2w_ability_name(a),
            u->matches, in, per, share, most, cooling, landed);
    }

    say(out, "\nWins when used: each robot's win rate in the matches it used the ability in,\n"
             "less its rate in the others, averaged over the robots that did both; in points,\n"
             "a draw counting as a share of a win. Overused from %+.1f points.\n\n",
        100.0 * s->margin);
    say(out, "                   not                      95%%\n");
    say(out, "ability    used   used   (off)  difference  interval         verdict\n");
    for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
        const S2wAbilityEffect *f = &s->effect[a];
        char difference[16] = "-", interval[40] = "-", off[24];

        if (f->used > 0) {
            /* A difference in win rate lies between -100 and +100 points. */
            double low = f->difference - f->half_width, high = f->difference + f->half_width;
            char lo[16], hi[16];

            points(difference, sizeof difference, f->difference);
            points(lo, sizeof lo, low < -1 ? -1 : low);
            points(hi, sizeof hi, high > 1 ? 1 : high);
            snprintf(interval, sizeof interval, "%s to %s", lo, hi);
        }
        snprintf(off, sizeof off, "(%" PRIu64 ")", f->off);
        say(out, "%-9s %5" PRIu64 " %6" PRIu64 " %7s %11s  %-16s %s\n", s2w_ability_name(a),
            f->used, f->unused, off, difference, interval, s2w_ability_verdict_text(f->verdict));
    }

    for (size_t i = 0; i < robots->size(); i++) {
        char name[S2W_NAME_MAX + 16];
        int n;

        label(robots, i, name, sizeof name);
        n = (int)strlen(name);
        if (n > width)
            width = n;
    }
    say(out, "\nBy robot: the matches it used each ability in, and its win rate in them and in\n"
             "the rest. Abilities a robot never used are left out.\n\n");
    say(out, "%-*s %s%-8s %-21s %9s %9s %11s\n", width, "robot", mixed ? "robots  " : "",
        "ability", "used in", "won using", "won not", "difference");
    for (size_t i = 0; i < robots->size(); i++) {
        const S2wAbilityRobot *g = &(*robots)[i];
        char name[S2W_NAME_MAX + 16];

        label(robots, i, name, sizeof name);
        for (int a = S2W_SPEAKER; a < S2W_ABILITY_COUNT; a++) {
            uint32_t unused = g->matches - g->used[a];
            char used_in[40], with[16], without[16], difference[16] = "-";

            if (g->used[a] == 0)
                continue;
            if (g->off[a] > 0)
                snprintf(used_in, sizeof used_in, "%u of %u (%u off)", g->used[a], g->matches,
                         g->off[a]);
            else
                snprintf(used_in, sizeof used_in, "%u of %u", g->used[a], g->matches);
            percent(with, sizeof with, g->score_used[a], g->used[a]);
            percent(without, sizeof without, g->score_unused[a], unused);
            if (unused > 0)
                points(difference, sizeof difference,
                       g->score_used[a] / g->used[a] - g->score_unused[a] / unused);
            if (mixed)
                say(out, "%-*s %6d  %-8s %-21s %9s %9s %11s\n", width, name, g->robots,
                    s2w_ability_name(a), used_in, with, without, difference);
            else
                say(out, "%-*s %-8s %-21s %9s %9s %11s\n", width, name, s2w_ability_name(a),
                    used_in, with, without, difference);
        }
    }
}
