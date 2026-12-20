/*
 * s2w-tournament: plays every pair of robots against each other on several
 * seeds, records and checks every match, and ranks the robots.
 *
 *   s2w-tournament entrants.txt --out DIR    play a tournament, or finish one
 *   s2w-tournament --standings DIR           rank again from DIR/results.jsonl
 *
 * See docs/tournament.md.
 */
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <vector>

#include "s2w/match/config.h"
#include "s2w/match/json.h"
#include "s2w/match/replay.h"
#include "s2w/match/tournament.h"
#include "s2w/match/viewer.h"

static const char usage[] =
    "usage: s2w-tournament ENTRANTS.txt --out DIR [options]\n"
    "       s2w-tournament --standings DIR\n"
    "  ENTRANTS.txt     one robot per line: a name, then its firmware's path\n"
    "  --out DIR        where the replays, results and standings go; if DIR holds\n"
    "                   this tournament already, the matches it lacks are played\n"
    "  --config FILE    match settings (configs/default.toml); the seed is set per match\n"
    "  --seeds N        mazes each pair plays on, each in both slot orders (default 5);\n"
    "                   their seeds are random, and kept in DIR\n"
    "  --first-seed S   play on seeds S, S+1, S+2, ... instead, the last at most 2^63 - 1\n"
    "  --jobs N         matches played at once (default: half the processors)\n"
    "  --console N      bytes of each robot's console kept per round (default 2048)\n"
    "  --no-verify      do not play each match a second time to check its replay\n"
    "  --standings DIR  rank again from DIR/results.jsonl and rewrite the pages\n"
    "  --no-sandbox     run QEMU without bubblewrap (its seccomp filter stays on)\n"
    "  --qemu PATH  --rom-dir PATH  --bootloader PATH  --partition-table PATH\n"
    "  --esptool-python PATH   python that has esptool installed\n";

typedef struct Options {
    const char *entrants;
    const char *out;
    const char *config;
    const char *standings;
    int seeds;
    bool consecutive;    /* --first-seed was given */
    uint64_t first_seed;
    int jobs;
    uint32_t console_max;
    bool verify;
    bool sandbox;
    S2wHost host;
} Options;

typedef struct Tournament {
    char dir[PATH_MAX];
    std::vector<S2wEntrant> entrants; /* the copies in DIR/firmware */
    std::vector<uint64_t> seeds;
    uint32_t console_max;
    std::vector<char> settings;       /* DIR/settings.toml */
    S2wMatchConfig config;
    std::vector<S2wFixture> schedule;
} Tournament;

static int bad_usage(void) {
    fputs(usage, stderr);
    return 2;
}

static bool parse_number(const char *s, uint64_t max, uint64_t *out) {
    char *end;
    unsigned long long v;

    if (s[0] < '0' || s[0] > '9')
        return false;
    errno = 0;
    v = strtoull(s, &end, 10);
    if (errno != 0 || *end != '\0' || v > max)
        return false;
    *out = v;
    return true;
}

static int write_file(const char *path, const char *data, size_t len) {
    char tmp[PATH_MAX + 8];
    FILE *f;
    bool ok;

    snprintf(tmp, sizeof tmp, "%s.part", path);
    f = fopen(tmp, "wbe");
    if (f == NULL) {
        fprintf(stderr, "s2w-tournament: cannot write %s: %s\n", tmp, strerror(errno));
        return -1;
    }
    ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) {
        fprintf(stderr, "s2w-tournament: cannot write %s\n", path);
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int make_dir(const char *path) {
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        fprintf(stderr, "s2w-tournament: cannot create %s: %s\n", path, strerror(errno));
        return -1;
    }
    return 0;
}

/* ---- tournament.txt: what a resumed tournament must match ------------------ */

static void describe(const Tournament *t, std::vector<char> *out) {
    char line[256];

    out->clear();
    snprintf(line, sizeof line,
             "# A script2win tournament (docs/tournament.md). s2w-tournament checks\n"
             "# this file before it adds matches; do not edit it.\n"
             "console_max = %u\n", t->console_max);
    out->insert(out->end(), line, line + strlen(line));
    for (size_t i = 0; i < t->seeds.size(); i++) {
        snprintf(line, sizeof line, "seed = %" PRIu64 "\n", t->seeds[i]);
        out->insert(out->end(), line, line + strlen(line));
    }
    for (size_t i = 0; i < t->entrants.size(); i++) {
        snprintf(line, sizeof line, "entrant %s %s\n", t->entrants[i].name,
                 t->entrants[i].sha256);
        out->insert(out->end(), line, line + strlen(line));
    }
}

/*
 * Reads DIR/tournament.txt and settings.toml. Before seeds were random, the
 * file gave their number and the first of them, `seeds` and `first_seed`.
 */
static int read_description(Tournament *t, char *error, size_t error_size) {
    std::vector<char> text;
    char path[PATH_MAX + 32];
    const char *p;
    uint64_t first_seed = 0;
    int count = 0;

    snprintf(path, sizeof path, "%s/tournament.txt", t->dir);
    if (s2w_read_file(path, &text, error, error_size) != 0)
        return -1;
    text.push_back('\0');
    t->seeds.clear();
    t->console_max = 0;
    t->entrants.clear();
    for (p = text.data(); *p != '\0'; p = strchr(p, '\n') != NULL ? strchr(p, '\n') + 1 : "") {
        char name[S2W_NAME_MAX + 2];
        char sha[66];
        uint64_t v;
        int n;
        S2wEntrant e;

        if (sscanf(p, "seed = %" SCNu64, &v) == 1) {
            t->seeds.push_back(v);
        } else if (sscanf(p, "seeds = %d", &n) == 1) {
            count = n;
        } else if (sscanf(p, "first_seed = %" SCNu64, &v) == 1) {
            first_seed = v;
        } else if (sscanf(p, "console_max = %" SCNu64, &v) == 1) {
            t->console_max = (uint32_t)v;
        } else if (sscanf(p, "entrant %33s %65s", name, sha) == 2) {
            if (!s2w_entrant_name_ok(name) || strlen(sha) != 64) {
                snprintf(error, error_size, "%.900s: a bad entrant line", path);
                return -1;
            }
            memset(&e, 0, sizeof e);
            memcpy(e.name, name, strlen(name) + 1);
            memcpy(e.sha256, sha, sizeof e.sha256);
            snprintf(e.record_as, sizeof e.record_as, "../firmware/%s.elf", name);
            if (snprintf(e.path, sizeof e.path, "%s/firmware/%s.elf", t->dir, name) >=
                (int)sizeof e.path) {
                snprintf(error, error_size, "the path to %.900s is too long", t->dir);
                return -1;
            }
            t->entrants.push_back(e);
        }
    }
    for (int i = 0; i < count; i++)
        t->seeds.push_back(first_seed + (uint64_t)i);
    if (t->seeds.empty() || t->entrants.size() < 2) {
        snprintf(error, error_size, "%.900s is incomplete", path);
        return -1;
    }
    snprintf(path, sizeof path, "%s/settings.toml", t->dir);
    if (s2w_read_file(path, &t->settings, error, error_size) != 0)
        return -1;
    s2w_match_config_init(&t->config);
    if (s2w_match_config_parse(&t->config, t->settings.data(), t->settings.size(), path, error,
                               error_size) != 0)
        return -1;
    s2w_tournament_schedule((int)t->entrants.size(), &t->seeds, &t->schedule);
    return 0;
}

/* ---- results.jsonl ----------------------------------------------------------- */

/* Whether a results line was written under the old rule, when the nearer robot won. */
static bool old_rule(const char *line, size_t len) {
    char reason[64];

    return s2w_json_get_string(s2w_json_member(s2w_json_span(line, len), "reason"), reason,
                               sizeof reason) &&
           (strcmp(reason, "nearer the station") == 0 || strcmp(reason, "equally near") == 0);
}

static int read_results(const Tournament *t, std::vector<S2wMatchResult> *out, bool repair) {
    std::vector<char> text;
    char path[PATH_MAX + 32];
    char error[1024];
    size_t at = 0;
    int line = 0;

    out->clear();
    snprintf(path, sizeof path, "%s/results.jsonl", t->dir);
    if (access(path, F_OK) != 0)
        return 0;
    if (s2w_read_file(path, &text, error, sizeof error) != 0) {
        fprintf(stderr, "s2w-tournament: %s\n", error);
        return -1;
    }
    /* A line cut short by a crash is dropped: its match is played again. */
    while (!text.empty() && text.back() != '\n')
        text.pop_back();
    if (repair && truncate(path, (off_t)text.size()) != 0) {
        fprintf(stderr, "s2w-tournament: cannot repair %s: %s\n", path, strerror(errno));
        return -1;
    }
    while (at < text.size()) {
        const char *p = text.data() + at;
        const char *end = (const char *)memchr(p, '\n', text.size() - at);
        S2wMatchResult r;
        const S2wFixture *f;

        at = (size_t)(end - text.data()) + 1;
        line++;
        if (!s2w_result_parse(p, (size_t)(end - p), &r) || r.number > (int)t->schedule.size()) {
            if (old_rule(p, (size_t)(end - p)))
                fprintf(stderr, "s2w-tournament: %s:%d: a result under the old rule, in which "
                        "the robot nearer the station won when nobody arrived; play the "
                        "tournament again in a new folder\n", path, line);
            else
                fprintf(stderr, "s2w-tournament: %s:%d: not a result of this tournament\n",
                        path, line);
            return -1;
        }
        f = &t->schedule[(size_t)r.number - 1];
        if (r.seed != f->seed || strcmp(r.robot[0], t->entrants[(size_t)f->robot[0]].name) != 0 ||
            strcmp(r.robot[1], t->entrants[(size_t)f->robot[1]].name) != 0) {
            fprintf(stderr, "s2w-tournament: %s:%d: match %d is not the one scheduled\n", path,
                    line, r.number);
            return -1;
        }
        for (size_t k = 0; k < out->size(); k++)
            if ((*out)[k].number == r.number) {
                fprintf(stderr, "s2w-tournament: %s:%d: match %d is there twice\n", path, line,
                        r.number);
                return -1;
            }
        out->push_back(r);
    }
    return 0;
}

static int by_number(const void *a, const void *b) {
    return ((const S2wMatchResult *)a)->number - ((const S2wMatchResult *)b)->number;
}

/* Writes standings.txt and index.html from results.jsonl, and prints the standings. */
static int finish(const Tournament *t, const char *const *errors) {
    std::vector<S2wMatchResult> results;
    std::vector<S2wStanding> standings;
    std::vector<const char *> names;
    std::vector<char> text;
    std::vector<char> json;
    std::vector<char> page;
    std::vector<char> settings(t->settings);
    S2wTournamentPage p;
    char path[PATH_MAX + 32];
    char error[256];

    if (read_results(t, &results, false) != 0)
        return -1;
    if (!results.empty())
        qsort(results.data(), results.size(), sizeof(S2wMatchResult), by_number);
    for (size_t i = 0; i < t->entrants.size(); i++)
        names.push_back(t->entrants[i].name);
    s2w_standings(names.data(), (int)names.size(), &results, &standings);
    s2w_standings_text(&standings, &text);
    snprintf(path, sizeof path, "%s/standings.txt", t->dir);
    if (write_file(path, text.data(), text.size()) != 0)
        return -1;

    settings.push_back('\0');
    p.settings = settings.data();
    p.entrants = t->entrants.data();
    p.count = (int)t->entrants.size();
    p.seeds = &t->seeds;
    p.schedule = &t->schedule;
    p.results = &results;
    p.standings = &standings;
    p.errors = errors;
    s2w_tournament_json(&p, &json);
    if (s2w_viewer_page(S2W_VIEWER_TOURNAMENT, json.data(), json.size(), &page, error,
                        sizeof error) != 0) {
        fprintf(stderr, "s2w-tournament: %s\n", error);
        return -1;
    }
    snprintf(path, sizeof path, "%s/index.html", t->dir);
    if (write_file(path, page.data(), page.size()) != 0)
        return -1;
    printf("\n%zu of %zu matches played\n\n", results.size(), t->schedule.size());
    fwrite(text.data(), 1, text.size(), stdout);
    printf("\n%s/index.html\n", t->dir);
    return results.size() == t->schedule.size() ? 0 : 1;
}

/* ---- setting a tournament up ----------------------------------------------------- */

static int copy_firmware(Tournament *t, const S2wEntrant *from, char *error, size_t error_size) {
    std::vector<char> elf;
    S2wEntrant e;
    char path[PATH_MAX + 64];
    char record_as[64];

    snprintf(path, sizeof path, "%s/firmware/%s.elf", t->dir, from->name);
    snprintf(record_as, sizeof record_as, "../firmware/%s.elf", from->name);
    if (access(path, F_OK) != 0) {
        if (s2w_read_file(from->path, &elf, error, error_size) != 0 ||
            write_file(path, elf.data(), elf.size()) != 0)
            return -1;
    }
    if (s2w_entrant_init(&e, from->name, path, record_as, error, error_size) != 0)
        return -1;
    if (strcmp(e.sha256, from->sha256) != 0) {
        snprintf(error, error_size, "%.1500s is not %s's firmware (%.1500s): it changed since the "
                 "tournament started", path, from->name, from->path);
        return -1;
    }
    t->entrants.push_back(e);
    return 0;
}

/*
 * Draws `count` different seeds. They are 32-bit, far more mazes than anyone
 * will play, to keep the replays' names short and the seeds easy to copy.
 */
static int draw_seeds(size_t count, std::vector<uint64_t> *out) {
    out->clear();
    while (out->size() < count) {
        uint32_t seed;
        bool drawn = false;

        if (getrandom(&seed, sizeof seed, 0) != (ssize_t)sizeof seed) {
            fprintf(stderr, "s2w-tournament: cannot draw a random seed: %s\n", strerror(errno));
            return -1;
        }
        for (size_t i = 0; i < out->size() && !drawn; i++)
            drawn = (*out)[i] == seed;
        if (!drawn)
            out->push_back(seed);
    }
    return 0;
}

/*
 * Creates DIR, or checks that it holds this tournament. Random seeds are drawn
 * once: a tournament that is there already goes on with its own.
 */
static int set_up(const Options *o, Tournament *t) {
    std::vector<S2wEntrant> entrants;
    std::vector<char> description;
    std::vector<char> old_description;
    Tournament old;
    bool resuming;
    char path[PATH_MAX + 32];
    char error[4096];

    if (s2w_entrants_load(o->entrants, &entrants, error, sizeof error) != 0) {
        fprintf(stderr, "s2w-tournament: %s\n", error);
        return -1;
    }
    if (entrants.size() < 2) {
        fprintf(stderr, "s2w-tournament: %s: a tournament needs at least two robots\n",
                o->entrants);
        return -1;
    }
    snprintf(t->dir, sizeof t->dir, "%s", o->out);
    while (strlen(t->dir) > 1 && t->dir[strlen(t->dir) - 1] == '/')
        t->dir[strlen(t->dir) - 1] = '\0';
    snprintf(path, sizeof path, "%s/tournament.txt", t->dir);
    resuming = access(path, F_OK) == 0;
    if (resuming) {
        memcpy(old.dir, t->dir, sizeof old.dir);
        if (read_description(&old, error, sizeof error) != 0) {
            fprintf(stderr, "s2w-tournament: %s\n", error);
            return -1;
        }
    }
    t->seeds.clear();
    if (o->consecutive) {
        for (int i = 0; i < o->seeds; i++)
            t->seeds.push_back(o->first_seed + (uint64_t)i);
    } else if (resuming && old.seeds.size() == (size_t)o->seeds) {
        t->seeds = old.seeds;
    } else if (draw_seeds((size_t)o->seeds, &t->seeds) != 0) {
        return -1;
    }
    t->console_max = o->console_max;
    s2w_match_config_init(&t->config);
    if (o->config != NULL &&
        s2w_match_config_load(&t->config, o->config, error, sizeof error) != 0) {
        fprintf(stderr, "s2w-tournament: %s\n", error);
        return -1;
    }
    t->config.seed = t->seeds[0];
    s2w_match_config_format(&t->config, &t->settings);

    if (make_dir(t->dir) != 0)
        return -1;
    snprintf(path, sizeof path, "%s/firmware", t->dir);
    if (make_dir(path) != 0)
        return -1;
    snprintf(path, sizeof path, "%s/matches", t->dir);
    if (make_dir(path) != 0)
        return -1;
    t->entrants.clear();
    for (size_t i = 0; i < entrants.size(); i++)
        if (copy_firmware(t, &entrants[i], error, sizeof error) != 0) {
            fprintf(stderr, "s2w-tournament: %s\n", error);
            return -1;
        }

    /* A new tournament writes what it is; an old one must be the same. */
    describe(t, &description);
    if (resuming) {
        describe(&old, &old_description);
        if (old_description != description || old.settings != t->settings) {
            fprintf(stderr, "s2w-tournament: %s holds a different tournament (other robots, "
                    "firmware, seeds or settings); use another --out\n", t->dir);
            return -1;
        }
    } else {
        snprintf(path, sizeof path, "%s/settings.toml", t->dir);
        if (write_file(path, t->settings.data(), t->settings.size()) != 0)
            return -1;
        snprintf(path, sizeof path, "%s/tournament.txt", t->dir);
        if (write_file(path, description.data(), description.size()) != 0)
            return -1;
    }
    s2w_tournament_schedule((int)t->entrants.size(), &t->seeds, &t->schedule);
    return 0;
}

/* ---- playing --------------------------------------------------------------- */

enum { PENDING, PLAYED, VOID };

typedef struct Job {
    const S2wFixture *fixture;
    int state;
    S2wMatchResult result;
    char error[600];
} Job;

typedef struct Run {
    const Options *options;
    const Tournament *t;
    pthread_mutex_t lock;
    std::vector<Job> jobs;
    size_t next;      /* the next job to start */
    size_t written;   /* jobs before this are in results.jsonl (or void) */
    size_t done;
    FILE *results;
    bool failed;      /* results.jsonl could not be written */
} Run;

/*
 * Records, checks and pages one match. Fills job->result or job->error and
 * returns PLAYED or VOID, for the caller to store in job->state under the lock.
 */
static int play(Run *run, Job *job) {
    const Tournament *t = run->t;
    const S2wFixture *f = job->fixture;
    S2wMatchConfig config = t->config;
    S2wEntrant robots[2];
    S2wReplayResult rr;
    S2wVerifyResult vr;
    std::vector<char> replay;
    std::vector<char> page;
    char path[PATH_MAX + 128];
    char part[PATH_MAX + 136];
    char html[PATH_MAX + 128];
    char error[4096];
    FILE *out;
    int rc;

    robots[0] = t->entrants[(size_t)f->robot[0]];
    robots[1] = t->entrants[(size_t)f->robot[1]];
    snprintf(job->result.replay, sizeof job->result.replay, "matches/%04d-%s-%s-s%" PRIu64 ".jsonl",
             f->number, robots[0].name, robots[1].name, f->seed);
    snprintf(path, sizeof path, "%s/%s", t->dir, job->result.replay);
    snprintf(part, sizeof part, "%s.part", path);
    config.seed = f->seed;
    config.robot_count = 2;

    out = fopen(part, "wbe");
    if (out == NULL) {
        snprintf(job->error, sizeof job->error, "cannot write %.400s: %s", part, strerror(errno));
        return VOID;
    }
    rc = s2w_replay_record(&config, &run->options->host, robots, t->console_max,
                           s2w_replay_write_line, out, &rr, error, sizeof error);
    if (fclose(out) != 0 && rc == S2W_MATCH_OK) {
        rc = S2W_REPLAY_STOPPED;
        snprintf(error, sizeof error, "cannot write %.3000s", part);
    }
    if (rc == S2W_MATCH_OK && rename(part, path) != 0) {
        rc = S2W_REPLAY_STOPPED;
        snprintf(error, sizeof error, "cannot rename %.3000s: %s", part, strerror(errno));
    }
    if (rc != S2W_MATCH_OK) {
        unlink(part);
        snprintf(job->error, sizeof job->error, "%.590s", error);
        return VOID;
    }
    if (run->options->verify) {
        if (s2w_replay_verify(path, &run->options->host, NULL, &vr, error, sizeof error) != 0) {
            snprintf(job->error, sizeof job->error, "could not be played again: %.550s", error);
            return VOID;
        }
        if (!vr.same) {
            /* Keep the replay for diagnosis: playing the match again would overwrite it. */
            char kept[PATH_MAX + 144];
            const char *name = job->result.replay;
            int stem = (int)strlen(name) - 6;

            snprintf(kept, sizeof kept, "%.*s-diverged.jsonl", (int)(strlen(path) - 6), path);
            if (rename(path, kept) == 0)
                snprintf(job->error, sizeof job->error, "played again, it differs from line "
                         "%zu: %.360s (its replay is kept as %.*s-diverged.jsonl)", vr.line,
                         vr.detail, stem, name);
            else
                snprintf(job->error, sizeof job->error, "played again, it differs from line "
                         "%zu: %.500s", vr.line, vr.detail);
            return VOID;
        }
    }
    snprintf(html, sizeof html, "%.*s.html", (int)(strlen(path) - 6), path);
    if (s2w_read_file(path, &replay, error, sizeof error) != 0 ||
        s2w_viewer_page(S2W_VIEWER_REPLAY, replay.data(), replay.size(), &page, error,
                        sizeof error) != 0 ||
        write_file(html, page.data(), page.size()) != 0) {
        snprintf(job->error, sizeof job->error, "no page: %.580s", error);
        return VOID;
    }

    job->result.number = f->number;
    job->result.seed = f->seed;
    for (int i = 0; i < 2; i++) {
        const S2wEnergy *e = &rr.end[i].energy;

        memcpy(job->result.robot[i], robots[i].name, sizeof job->result.robot[i]);
        job->result.finished[i] = rr.end[i].finished_round;
        job->result.path_left[i] = rr.outcome.path_left[i];
        job->result.energy_used[i] = e->cpu + e->motor + e->sensors + e->abilities;
    }
    job->result.rounds = rr.rounds;
    job->result.winner = rr.outcome.winner;
    job->result.reason = rr.outcome.reason;
    job->result.world_digest = rr.world_digest;
    return PLAYED;
}

static void report(const Run *run, const Job *job) {
    const S2wFixture *f = job->fixture;
    const char *a = run->t->entrants[(size_t)f->robot[0]].name;
    const char *b = run->t->entrants[(size_t)f->robot[1]].name;

    printf("[%zu/%zu] match %d, %s against %s, seed %" PRIu64 ": ", run->done, run->jobs.size(),
           f->number, a, b, f->seed);
    if (job->state == VOID)
        printf("void: %s\n", job->error);
    else if (job->result.winner >= 0)
        printf("%s won (%s), %u rounds\n", job->result.robot[job->result.winner],
               s2w_outcome_reason_name(job->result.reason), job->result.rounds);
    else
        printf("a draw (%s), %u rounds\n", s2w_outcome_reason_name(job->result.reason),
               job->result.rounds);
    fflush(stdout);
}

/* Appends finished jobs to results.jsonl in schedule order. Call with the lock held. */
static void write_ready(Run *run) {
    std::vector<char> line;

    while (run->written < run->jobs.size() && run->jobs[run->written].state != PENDING) {
        const Job *job = &run->jobs[run->written++];

        if (job->state != PLAYED || run->failed)
            continue;
        s2w_result_line(&job->result, &line);
        if (fwrite(line.data(), 1, line.size(), run->results) != line.size() ||
            fflush(run->results) != 0) {
            fprintf(stderr, "s2w-tournament: cannot write results.jsonl: %s\n",
                    strerror(errno));
            run->failed = true;
        }
    }
}

static void *worker(void *context) {
    Run *run = (Run *)context;

    for (;;) {
        Job *job;
        int state;

        pthread_mutex_lock(&run->lock);
        if (run->next >= run->jobs.size() || run->failed) {
            pthread_mutex_unlock(&run->lock);
            return NULL;
        }
        job = &run->jobs[run->next++];
        pthread_mutex_unlock(&run->lock);

        state = play(run, job);

        pthread_mutex_lock(&run->lock);
        job->state = state;
        run->done++;
        report(run, job);
        write_ready(run);
        pthread_mutex_unlock(&run->lock);
    }
}

/*
 * Stack for each worker. Playing a match takes more than the 128 KiB a new
 * thread gets by default with musl (Alpine); glibc's default is the stack size
 * limit, usually 8 MiB, so ask for that everywhere.
 */
#define WORKER_STACK_SIZE ((size_t)8 << 20)

static int play_all(const Options *o, Tournament *t) {
    std::vector<S2wMatchResult> done;
    std::vector<const char *> errors(t->schedule.size(), NULL);
    std::vector<pthread_t> threads;
    pthread_attr_t attr;
    char path[PATH_MAX + 32];
    char error[4096];
    Run run;
    int voids = 0;

    if (o->sandbox && s2w_emu_check_sandbox(o->host.bwrap, error, sizeof error) != S2W_EMU_OK) {
        fprintf(stderr, "s2w-tournament: the sandbox is not available: %s\n"
                        "Install bubblewrap and allow unprivileged user namespaces "
                        "(see docs/building.md), or pass --no-sandbox.\n", error);
        return 2;
    }
    if (read_results(t, &done, true) != 0)
        return 2;
    run.options = o;
    run.t = t;
    run.next = 0;
    run.written = 0;
    run.done = 0;
    run.failed = false;
    for (size_t i = 0; i < t->schedule.size(); i++) {
        bool played = false;
        Job job;

        for (size_t k = 0; k < done.size() && !played; k++)
            played = done[k].number == t->schedule[i].number;
        if (played)
            continue;
        memset(&job, 0, sizeof job);
        job.fixture = &t->schedule[i];
        job.state = PENDING;
        run.jobs.push_back(job);
    }
    printf("%zu robots, %zu matches: %zu played already, %zu to play, %d at a time\n",
           t->entrants.size(), t->schedule.size(), done.size(), run.jobs.size(), o->jobs);
    fflush(stdout);

    snprintf(path, sizeof path, "%s/results.jsonl", t->dir);
    run.results = fopen(path, "abe");
    if (run.results == NULL) {
        fprintf(stderr, "s2w-tournament: cannot write %s: %s\n", path, strerror(errno));
        return 2;
    }
    pthread_mutex_init(&run.lock, NULL);
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, WORKER_STACK_SIZE);
    for (int i = 0; i < o->jobs && (size_t)i < run.jobs.size(); i++) {
        pthread_t thread;

        if (pthread_create(&thread, &attr, worker, &run) != 0) {
            fprintf(stderr, "s2w-tournament: cannot start a thread\n");
            break;
        }
        threads.push_back(thread);
    }
    pthread_attr_destroy(&attr);
    if (threads.empty() && !run.jobs.empty())
        run.failed = true;
    for (size_t i = 0; i < threads.size(); i++)
        pthread_join(threads[i], NULL);
    pthread_mutex_destroy(&run.lock);
    if (fclose(run.results) != 0)
        run.failed = true;
    if (run.failed)
        return 2;

    for (size_t i = 0; i < run.jobs.size(); i++)
        if (run.jobs[i].state == VOID) {
            errors[(size_t)run.jobs[i].fixture->number - 1] = run.jobs[i].error;
            voids++;
        }
    if (voids > 0)
        fprintf(stderr, "s2w-tournament: %d %s void; run the same command again to play %s\n",
                voids, voids == 1 ? "match is" : "matches are", voids == 1 ? "it" : "them");
    return finish(t, errors.data()) == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    Options o;
    Tournament t;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);

    memset(&o, 0, sizeof o);
    o.seeds = 5;
    o.jobs = cpus > 1 ? (int)(cpus / 2) : 1;
    o.console_max = 2048;
    o.verify = true;
    o.sandbox = true;
    o.host.qemu = S2W_DEFAULT_QEMU;
    o.host.rom_dir = S2W_DEFAULT_ROM_DIR;
    o.host.bootloader = S2W_DEFAULT_BOOTLOADER;
    o.host.partition_table = S2W_DEFAULT_PARTITION_TABLE;
    o.host.python = S2W_DEFAULT_ESPTOOL_PYTHON;
    o.host.bwrap = S2W_DEFAULT_BWRAP;
    o.host.tmp_dir = getenv("TMPDIR") != NULL && getenv("TMPDIR")[0] != '\0' ? getenv("TMPDIR")
                                                                            : "/tmp";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;
        uint64_t n;

        if (!strcmp(a, "--no-verify"))         { o.verify = false; continue; }
        if (!strcmp(a, "--no-sandbox"))        { o.sandbox = false; continue; }
        if (a[0] != '-') {
            if (o.entrants != NULL)
                return bad_usage();
            o.entrants = a;
            continue;
        }
        if (i + 1 >= argc)                     return bad_usage();
        v = argv[++i];
        if      (!strcmp(a, "--out"))              o.out = v;
        else if (!strcmp(a, "--config"))           o.config = v;
        else if (!strcmp(a, "--standings"))        o.standings = v;
        else if (!strcmp(a, "--qemu"))             o.host.qemu = v;
        else if (!strcmp(a, "--rom-dir"))          o.host.rom_dir = v;
        else if (!strcmp(a, "--bootloader"))       o.host.bootloader = v;
        else if (!strcmp(a, "--partition-table"))  o.host.partition_table = v;
        else if (!strcmp(a, "--esptool-python"))   o.host.python = v;
        else if (!strcmp(a, "--seeds") && parse_number(v, 1000, &n) && n > 0)
            o.seeds = (int)n;
        else if (!strcmp(a, "--first-seed") && parse_number(v, UINT64_MAX / 2, &n)) {
            o.consecutive = true;
            o.first_seed = n;
        } else if (!strcmp(a, "--jobs") && parse_number(v, 256, &n) && n > 0)
            o.jobs = (int)n;
        else if (!strcmp(a, "--console") && parse_number(v, 1 << 20, &n))
            o.console_max = (uint32_t)n;
        else
            return bad_usage();
    }
    if (!o.sandbox)
        o.host.bwrap = NULL;
    /* results.jsonl holds seeds as signed 64-bit numbers. */
    if (o.first_seed > (uint64_t)INT64_MAX - (uint64_t)(o.seeds - 1)) {
        fprintf(stderr, "s2w-tournament: the last seed, --first-seed + --seeds - 1, must be "
                        "at most 2^63 - 1\n");
        return 2;
    }
    if (o.standings != NULL) {
        char error[1024];

        if (o.entrants != NULL || o.out != NULL)
            return bad_usage();
        snprintf(t.dir, sizeof t.dir, "%s", o.standings);
        if (read_description(&t, error, sizeof error) != 0) {
            fprintf(stderr, "s2w-tournament: %s\n", error);
            return 2;
        }
        return finish(&t, NULL) < 0 ? 2 : 0;
    }
    if (o.entrants == NULL || o.out == NULL)
        return bad_usage();
    if (set_up(&o, &t) != 0)
        return 2;
    return play_all(&o, &t);
}
