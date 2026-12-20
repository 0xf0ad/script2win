#include "s2w/match/tournament.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "s2w/match/json.h"

/* ---- the schedule ------------------------------------------------------- */

void s2w_tournament_schedule(int entrants, const std::vector<uint64_t> *seeds,
                             std::vector<S2wFixture> *out) {
    out->clear();
    for (size_t s = 0; s < seeds->size(); s++) {
        for (int i = 0; i < entrants; i++) {
            for (int j = i + 1; j < entrants; j++) {
                for (int swap = 0; swap < 2; swap++) {
                    S2wFixture f;

                    f.number = (int)out->size() + 1;
                    f.robot[0] = swap ? j : i;
                    f.robot[1] = swap ? i : j;
                    f.seed = (*seeds)[s];
                    out->push_back(f);
                }
            }
        }
    }
}

/* ---- the entrants file -------------------------------------------------- */

static bool space(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

int s2w_entrants_load(const char *path, std::vector<S2wEntrant> *out, char *error, size_t error_size) {
    std::vector<char> text;
    char dir[PATH_MAX];
    size_t at = 0;
    int line = 0;

    out->clear();
    if (s2w_read_file(path, &text, error, error_size) != 0)
        return -1;
    snprintf(dir, sizeof dir, "%s", path);
    if (strrchr(dir, '/') != NULL)
        *strrchr(dir, '/') = '\0';
    else
        snprintf(dir, sizeof dir, ".");
    while (at < text.size()) {
        const char *p = text.data() + at;
        const char *end = (const char *)memchr(p, '\n', text.size() - at);
        const char *hash;
        char name[64];
        char file[PATH_MAX];
        char full[2 * PATH_MAX + 2];
        size_t n;
        S2wEntrant e;

        if (end == NULL)
            end = text.data() + text.size();
        at = (size_t)(end - text.data()) + 1;
        line++;
        hash = (const char *)memchr(p, '#', (size_t)(end - p));
        if (hash != NULL)
            end = hash;
        while (p < end && space(*p))
            p++;
        while (end > p && space(end[-1]))
            end--;
        if (p == end)
            continue;
        for (n = 0; p + n < end && !space(p[n]); n++) { }
        if (n >= sizeof name || p + n == end) {
            snprintf(error, error_size, "%s:%d: write a name, then the firmware's path", path,
                     line);
            return -1;
        }
        memcpy(name, p, n);
        name[n] = '\0';
        for (p += n; p < end && space(*p); p++) { }
        if ((size_t)(end - p) >= sizeof file) {
            snprintf(error, error_size, "%s:%d: the path is too long", path, line);
            return -1;
        }
        memcpy(file, p, (size_t)(end - p));
        file[end - p] = '\0';
        if (file[0] == '/')
            snprintf(full, sizeof full, "%s", file);
        else
            snprintf(full, sizeof full, "%s/%s", dir, file);
        for (size_t k = 0; k < out->size(); k++)
            if (strcmp((*out)[k].name, name) == 0) {
                snprintf(error, error_size, "%s:%d: %s is entered twice", path, line, name);
                return -1;
            }
        if (s2w_entrant_init(&e, name, full, NULL, error, error_size) != 0) {
            char why[1024];

            snprintf(why, sizeof why, "%s", error);
            snprintf(error, error_size, "%s:%d: %s", path, line, why);
            return -1;
        }
        out->push_back(e);
    }
    return 0;
}

/* ---- results.jsonl ------------------------------------------------------ */

static void pair(std::vector<char> *out, const char *key, int64_t a, int64_t b) {
    out->push_back(',');
    s2w_json_key(out, key);
    out->push_back('[');
    s2w_json_int(out, a);
    out->push_back(',');
    s2w_json_int(out, b);
    out->push_back(']');
}

void s2w_result_line(const S2wMatchResult *r, std::vector<char> *out) {
    out->clear();
    s2w_json_raw(out, "{\"match\":");
    s2w_json_int(out, r->number);
    s2w_json_raw(out, ",\"seed\":");
    s2w_json_uint(out, r->seed);
    s2w_json_raw(out, ",\"robots\":[");
    s2w_json_cstring(out, r->robot[0]);
    out->push_back(',');
    s2w_json_cstring(out, r->robot[1]);
    s2w_json_raw(out, "],\"rounds\":");
    s2w_json_uint(out, r->rounds);
    s2w_json_raw(out, ",\"winner\":");
    s2w_json_int(out, r->winner);
    s2w_json_raw(out, ",\"reason\":");
    s2w_json_cstring(out, s2w_outcome_reason_name(r->reason));
    pair(out, "finished", r->finished[0], r->finished[1]);
    pair(out, "path_left", r->path_left[0], r->path_left[1]);
    pair(out, "energy_used", r->energy_used[0], r->energy_used[1]);
    s2w_json_raw(out, ",\"world\":");
    s2w_json_hex64(out, r->world_digest);
    s2w_json_raw(out, ",\"replay\":");
    s2w_json_cstring(out, r->replay);
    s2w_json_raw(out, "}\n");
}

static bool get_pair(S2wJsonSpan obj, const char *key, int64_t *a, int64_t *b) {
    S2wJsonSpan v = s2w_json_member(obj, key);

    return s2w_json_get_int(s2w_json_element(v, 0), a) &&
           s2w_json_get_int(s2w_json_element(v, 1), b) && s2w_json_element(v, 2).text == NULL;
}

bool s2w_result_parse(const char *line, size_t len, S2wMatchResult *r) {
    S2wJsonSpan o = s2w_json_span(line, len);
    S2wJsonSpan robots = s2w_json_member(o, "robots");
    char reason[64];
    int64_t number, seed, rounds, winner, p0, p1;
    int k;

    memset(r, 0, sizeof *r);
    if (!s2w_json_get_int(s2w_json_member(o, "match"), &number) || number < 1 ||
        number > INT_MAX || !s2w_json_get_int(s2w_json_member(o, "seed"), &seed) ||
        seed < 0 || !s2w_json_get_int(s2w_json_member(o, "rounds"), &rounds) || rounds < 0 ||
        rounds > UINT32_MAX || !s2w_json_get_int(s2w_json_member(o, "winner"), &winner) ||
        winner < -1 || winner > 1 ||
        !s2w_json_get_string(s2w_json_member(o, "reason"), reason, sizeof reason) ||
        !s2w_json_get_string(s2w_json_element(robots, 0), r->robot[0], sizeof r->robot[0]) ||
        !s2w_json_get_string(s2w_json_element(robots, 1), r->robot[1], sizeof r->robot[1]) ||
        !get_pair(o, "finished", &r->finished[0], &r->finished[1]) ||
        !get_pair(o, "path_left", &p0, &p1) || p0 < 0 || p0 > INT_MAX || p1 < 0 ||
        p1 > INT_MAX || !get_pair(o, "energy_used", &r->energy_used[0], &r->energy_used[1]) ||
        !s2w_json_get_hex64(s2w_json_member(o, "world"), &r->world_digest) ||
        !s2w_json_get_string(s2w_json_member(o, "replay"), r->replay, sizeof r->replay))
        return false;
    for (k = 0; k < S2W_OUTCOME_REASONS; k++)
        if (strcmp(reason, s2w_outcome_reason_name((S2wOutcomeReason)k)) == 0)
            break;
    if (k == S2W_OUTCOME_REASONS || !s2w_entrant_name_ok(r->robot[0]) ||
        !s2w_entrant_name_ok(r->robot[1]))
        return false;
    r->number = (int)number;
    r->seed = (uint64_t)seed;
    r->rounds = (uint32_t)rounds;
    r->winner = (int)winner;
    r->reason = (S2wOutcomeReason)k;
    r->path_left[0] = (int)p0;
    r->path_left[1] = (int)p1;
    return true;
}

/* ---- standings ---------------------------------------------------------- */

/* Compares a/b with c/d for non-negative counts, without division; 0/0 sorts last. */
static int compare_means(int64_t a, int64_t b, int64_t c, int64_t d) {
    if (b == 0 || d == 0)
        return (b == 0) - (d == 0);
    if (a * d != c * b)
        return a * d < c * b ? -1 : 1;
    return 0;
}

static int better_first(const void *x, const void *y) {
    const S2wStanding *a = (const S2wStanding *)x;
    const S2wStanding *b = (const S2wStanding *)y;
    int c;

    if (a->points != b->points)
        return a->points > b->points ? -1 : 1;
    if (a->arrivals != b->arrivals)
        return a->arrivals > b->arrivals ? -1 : 1;
    c = compare_means(a->arrival_rounds, a->arrivals, b->arrival_rounds, b->arrivals);
    if (c != 0)
        return c;
    c = compare_means(a->energy_used, a->played, b->energy_used, b->played);
    if (c != 0)
        return c;
    return strcmp(a->name, b->name);
}

void s2w_standings(const char *const *names, int count,
                   const std::vector<S2wMatchResult> *results, std::vector<S2wStanding> *out) {
    out->assign((size_t)count, S2wStanding());
    for (int i = 0; i < count; i++) {
        memset(&(*out)[(size_t)i], 0, sizeof(S2wStanding));
        snprintf((*out)[(size_t)i].name, sizeof (*out)[(size_t)i].name, "%s", names[i]);
    }
    for (size_t k = 0; k < results->size(); k++) {
        const S2wMatchResult *r = &(*results)[k];

        for (int slot = 0; slot < 2; slot++) {
            S2wStanding *s = NULL;

            for (int i = 0; i < count && s == NULL; i++)
                if (strcmp(names[i], r->robot[slot]) == 0)
                    s = &(*out)[(size_t)i];
            if (s == NULL)
                continue;
            s->played++;
            if (r->winner == slot) {
                s->won++;
                s->points += S2W_WIN_POINTS;
            } else if (r->winner < 0) {
                s->drawn++;
                s->points += S2W_DRAW_POINTS;
            } else {
                s->lost++;
            }
            if (r->finished[slot] >= 0) {
                s->arrivals++;
                s->arrival_rounds += r->finished[slot];
            }
            s->energy_used += r->energy_used[slot];
        }
    }
    if (!out->empty())
        qsort(out->data(), out->size(), sizeof(S2wStanding), better_first);
}

static void append(std::vector<char> *out, const char *text) {
    out->insert(out->end(), text, text + strlen(text));
}

/* 12,345,678 */
static void grouped(char *buf, size_t size, int64_t v) {
    char digits[32];
    size_t n, k = 0;

    snprintf(digits, sizeof digits, "%" PRId64, v < 0 ? -v : v);
    n = strlen(digits);
    if (v < 0 && k + 1 < size)
        buf[k++] = '-';
    for (size_t i = 0; i < n && k + 1 < size; i++) {
        if (i > 0 && (n - i) % 3 == 0 && k + 1 < size)
            buf[k++] = ',';
        if (k + 1 < size)
            buf[k++] = digits[i];
    }
    buf[k] = '\0';
}

void s2w_standings_text(const std::vector<S2wStanding> *standings, std::vector<char> *out) {
    char line[256];
    int width = 5;

    out->clear();
    for (size_t i = 0; i < standings->size(); i++)
        if ((int)strlen((*standings)[i].name) > width)
            width = (int)strlen((*standings)[i].name);
    snprintf(line, sizeof line, "%5s  %-*s  %6s  %4s  %5s  %4s  %6s  %8s  %12s  %16s\n", "place",
             width, "robot", "played", "won", "drawn", "lost", "points", "arrivals",
             "mean arrival", "mean energy used");
    append(out, line);
    for (size_t i = 0; i < standings->size(); i++) {
        const S2wStanding *s = &(*standings)[i];
        char arrival[32] = "-";
        char energy[32] = "-";

        if (s->arrivals > 0)
            snprintf(arrival, sizeof arrival, "%.1f", (double)s->arrival_rounds / s->arrivals);
        if (s->played > 0)
            grouped(energy, sizeof energy, (s->energy_used + s->played / 2) / s->played);
        snprintf(line, sizeof line, "%5zu  %-*s  %6d  %4d  %5d  %4d  %6d  %8d  %12s  %16s\n",
                 i + 1, width, s->name, s->played, s->won, s->drawn, s->lost, s->points,
                 s->arrivals, arrival, energy);
        append(out, line);
    }
}

/* ---- the standings page ------------------------------------------------- */

static void page_name(const char *replay, std::vector<char> *out) {
    size_t n = strlen(replay);

    if (n > 6 && strcmp(replay + n - 6, ".jsonl") == 0)
        n -= 6;
    std::vector<char> name(replay, replay + n);
    append(&name, ".html");
    s2w_json_string(out, name.data(), name.size());
}

void s2w_tournament_json(const S2wTournamentPage *p, std::vector<char> *out) {
    std::vector<bool> played(p->schedule->size() + 1, false);
    bool first;
    char buf[64];

    out->clear();
    s2w_json_raw(out, "{\"format\":\"s2w-tournament\",\"version\":1,\"settings\":");
    s2w_json_cstring(out, p->settings);
    s2w_json_raw(out, ",\"seeds\":[");
    for (size_t i = 0; i < p->seeds->size(); i++) {
        if (i > 0)
            out->push_back(',');
        s2w_json_uint(out, (*p->seeds)[i]);
    }
    s2w_json_raw(out, "],\"ranking\":");
    s2w_json_cstring(out, "Ranked by points (3 for a win, 1 for a draw), then arrivals at the "
                          "station, then the earlier mean round of arrival, then the lower mean "
                          "energy used, then name.");
    s2w_json_raw(out, ",\"entrants\":[");
    for (int i = 0; i < p->count; i++) {
        if (i > 0)
            out->push_back(',');
        s2w_json_raw(out, "{\"name\":");
        s2w_json_cstring(out, p->entrants[i].name);
        s2w_json_raw(out, ",\"sha256\":");
        s2w_json_cstring(out, p->entrants[i].sha256);
        out->push_back('}');
    }
    s2w_json_raw(out, "],\"standings\":[");
    for (size_t i = 0; i < p->standings->size(); i++) {
        const S2wStanding *s = &(*p->standings)[i];

        if (i > 0)
            out->push_back(',');
        s2w_json_raw(out, "{\"name\":");
        s2w_json_cstring(out, s->name);
        snprintf(buf, sizeof buf, ",\"played\":%d,\"won\":%d,\"drawn\":%d,\"lost\":%d", s->played,
                 s->won, s->drawn, s->lost);
        s2w_json_raw(out, buf);
        snprintf(buf, sizeof buf, ",\"points\":%d,\"arrivals\":%d", s->points, s->arrivals);
        s2w_json_raw(out, buf);
        s2w_json_raw(out, ",\"mean_arrival\":");
        if (s->arrivals > 0)
            snprintf(buf, sizeof buf, "%.1f", (double)s->arrival_rounds / s->arrivals);
        else
            snprintf(buf, sizeof buf, "null");
        s2w_json_raw(out, buf);
        s2w_json_raw(out, ",\"mean_energy\":");
        if (s->played > 0)
            s2w_json_int(out, (s->energy_used + s->played / 2) / s->played);
        else
            s2w_json_raw(out, "null");
        out->push_back('}');
    }
    s2w_json_raw(out, "],\"matches\":[");
    first = true;
    for (size_t i = 0; i < p->results->size(); i++) {
        const S2wMatchResult *r = &(*p->results)[i];

        if (r->number >= 1 && (size_t)r->number < played.size())
            played[(size_t)r->number] = true;
        if (!first)
            out->push_back(',');
        first = false;
        s2w_json_raw(out, "{\"number\":");
        s2w_json_int(out, r->number);
        s2w_json_raw(out, ",\"seed\":");
        s2w_json_uint(out, r->seed);
        s2w_json_raw(out, ",\"robots\":[");
        s2w_json_cstring(out, r->robot[0]);
        out->push_back(',');
        s2w_json_cstring(out, r->robot[1]);
        s2w_json_raw(out, "],\"page\":");
        page_name(r->replay, out);
        s2w_json_raw(out, ",\"rounds\":");
        s2w_json_uint(out, r->rounds);
        s2w_json_raw(out, ",\"winner\":");
        s2w_json_int(out, r->winner);
        s2w_json_raw(out, ",\"reason\":");
        s2w_json_cstring(out, s2w_outcome_reason_name(r->reason));
        pair(out, "finished", r->finished[0], r->finished[1]);
        pair(out, "path_left", r->path_left[0], r->path_left[1]);
        out->push_back('}');
    }
    s2w_json_raw(out, "],\"void\":[");
    first = true;
    for (size_t i = 0; i < p->schedule->size(); i++) {
        const S2wFixture *f = &(*p->schedule)[i];

        if (played[(size_t)f->number])
            continue;
        if (!first)
            out->push_back(',');
        first = false;
        s2w_json_raw(out, "{\"number\":");
        s2w_json_int(out, f->number);
        s2w_json_raw(out, ",\"seed\":");
        s2w_json_uint(out, f->seed);
        s2w_json_raw(out, ",\"robots\":[");
        s2w_json_cstring(out, p->entrants[f->robot[0]].name);
        out->push_back(',');
        s2w_json_cstring(out, p->entrants[f->robot[1]].name);
        s2w_json_raw(out, "],\"error\":");
        s2w_json_cstring(out, p->errors != NULL && p->errors[i] != NULL ? p->errors[i]
                                                                         : "not played");
        out->push_back('}');
    }
    s2w_json_raw(out, "]}");
}
