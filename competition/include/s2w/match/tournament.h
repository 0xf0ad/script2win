/*
 * Round-robin tournaments (docs/competition.md): who plays whom, the results
 * file, and the standings.
 *
 * Every pair of entrants meets on each seed twice, once in each starting
 * slot, so neither gets the better start. A win is worth 3 points, a draw 1.
 * Ties in points go to more arrivals at the station, then the earlier mean
 * round of arrival, then the lower mean energy used, then the name.
 */
#ifndef S2W_MATCH_TOURNAMENT_H
#define S2W_MATCH_TOURNAMENT_H

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "s2w/match/match.h"
#include "s2w/match/replay.h"

#define S2W_WIN_POINTS 3
#define S2W_DRAW_POINTS 1

/* One match of the schedule. */
typedef struct S2wFixture {
    int number;   /* from 1, in the order of the schedule */
    int robot[2]; /* entrants, by index: robot[0] starts in slot 0 */
    uint64_t seed;
} S2wFixture;

/* Seed by seed, each pair (i, j) with i < j as (i, j) then (j, i). */
void s2w_tournament_schedule(int entrants, const std::vector<uint64_t> *seeds,
                             std::vector<S2wFixture> *out);

/*
 * Reads an entrants file: one "name path/to/firmware.elf" per line, blank
 * lines and '#' comments allowed. A relative path is relative to the file's
 * directory. Names must be unique (s2w_entrant_name_ok()). Hashes each ELF.
 * Returns 0, or -1 with `error` set.
 */
int s2w_entrants_load(const char *path, std::vector<S2wEntrant> *out, char *error,
                      size_t error_size);

/* One line of results.jsonl. */
typedef struct S2wMatchResult {
    int number;
    uint64_t seed;
    char robot[2][S2W_NAME_MAX + 1];
    uint32_t rounds;
    int winner;               /* 0 or 1, the slot; -1 for a draw */
    S2wOutcomeReason reason;
    int64_t finished[2];      /* the round it reached the station; -1 if it did not */
    int path_left[2];         /* cells to the station at the end */
    int64_t energy_used[2];
    uint64_t world_digest;
    char replay[128];         /* relative to the tournament's directory */
} S2wMatchResult;

/* The line for `r`, newline included. */
void s2w_result_line(const S2wMatchResult *r, std::vector<char> *out);

/* Reads a line written by s2w_result_line(). False if it is not one. */
bool s2w_result_parse(const char *line, size_t len, S2wMatchResult *r);

typedef struct S2wStanding {
    char name[S2W_NAME_MAX + 1];
    int played;
    int won;
    int drawn;
    int lost;
    int points;
    int arrivals;
    int64_t arrival_rounds;   /* summed over its arrivals */
    int64_t energy_used;      /* summed over its matches */
} S2wStanding;

/* The standings of `count` entrants after `results`, best first. */
void s2w_standings(const char *const *names, int count,
                   const std::vector<S2wMatchResult> *results, std::vector<S2wStanding> *out);

/* The standings as a text table. */
void s2w_standings_text(const std::vector<S2wStanding> *standings, std::vector<char> *out);

/* What the standings page shows (viewer/viewer.html, tournament mode). */
typedef struct S2wTournamentPage {
    const char *settings;         /* the match settings, as TOML */
    const S2wEntrant *entrants;   /* name and sha256 are used */
    int count;
    const std::vector<uint64_t> *seeds;
    const std::vector<S2wFixture> *schedule;
    const std::vector<S2wMatchResult> *results;
    const std::vector<S2wStanding> *standings;
    const char *const *errors;    /* by fixture, for those with no result; may be NULL */
} S2wTournamentPage;

/* The page's data, one JSON object. */
void s2w_tournament_json(const S2wTournamentPage *page, std::vector<char> *out);

#endif
