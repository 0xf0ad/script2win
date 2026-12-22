/*
 * Ability use across many matches (docs/competition.md): what each robot did
 * with each ability in each match, read from replays, and a summary that
 * asks whether an ability is overused.
 *
 * Overused here means that robots win clearly more often in the matches in
 * which they use the ability than in those in which they do not. Each robot
 * is compared with itself, never with other robots: a robot that uses an
 * ability may win because it is the better robot, not because of the
 * ability. Even so the comparison shows an association, not a cause.
 *
 * A match in which an ability was switched off counts as one in which the
 * robot did not use it. So replays of the same robots with the ability on
 * and with it off, read together, compare the two directly.
 */
#ifndef S2W_MATCH_ABILITY_STATS_H
#define S2W_MATCH_ABILITY_STATS_H

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "s2w/match/replay.h"
#include "s2w/sim/world.h"

/* One ability, for one robot in one match. */
typedef struct S2wAbilityTally {
    bool enabled;     /* switched on in that match */
    int cooldown;     /* its cooldown_rounds there */
    uint32_t used;    /* accepted uses: RESULT_OK or RESULT_MISSED */
    uint32_t landed;  /* robots reached (speaker, hammer), readings distorted (jammer),
                         robots found (hacker) */
    uint32_t asked;   /* requests, accepted or refused */
    uint32_t cooling; /* requests refused because it was cooling down */
} S2wAbilityTally;

/* One robot in one match. */
typedef struct S2wAbilityEntry {
    char name[S2W_NAME_MAX + 1];
    char sha256[65];
    int robots;      /* robots in the match */
    uint32_t rounds; /* rounds in the maze: to its arrival, or to the end of the match */
    double score;    /* 1 for a win, 0 for a loss; a draw among k robots, 1/k each */
    S2wAbilityTally ability[S2W_ABILITY_COUNT]; /* by S2wAbility; [0] is unused */
} S2wAbilityEntry;

#define S2W_ABILITY_READ_OK 0
#define S2W_ABILITY_NOT_A_REPLAY (-1)
#define S2W_ABILITY_UNFINISHED (-2) /* no end line: the recording was cut short */
#define S2W_ABILITY_BAD_REPLAY (-3) /* unreadable, malformed or inconsistent */

/*
 * Reads the replay at `path` and appends an entry per robot to `out`. `key`
 * identifies the match (its settings, firmware and end), so that a match
 * read twice can be counted once. Returns S2W_ABILITY_READ_OK, or one of the
 * codes above with `error` set and nothing appended.
 */
int s2w_ability_read_replay(const char *path, std::vector<S2wAbilityEntry> *out, uint64_t *key,
                            char *error, size_t error_size);

/* What the comparison says about one ability. */
typedef enum {
    S2W_VERDICT_SWITCHED_OFF,        /* switched off in every match */
    S2W_VERDICT_NEVER_USED,          /* no robot used it */
    S2W_VERDICT_NO_CONTRAST,         /* every robot used it in all its matches, or in none */
    S2W_VERDICT_TOO_FEW,             /* under S2W_VERDICT_MIN_MATCHES with it, or without */
    S2W_VERDICT_NO_CLEAR_DIFFERENCE,
    S2W_VERDICT_OVERUSED,            /* robots win clearly more often when they use it */
    S2W_VERDICT_WINS_LESS            /* robots win clearly less often when they use it */
} S2wAbilityVerdict;

#define S2W_VERDICT_MIN_MATCHES 10

/* How much an ability is used, over the robots' matches in which it was switched on. */
typedef struct S2wAbilityUse {
    uint64_t matches; /* robots' matches with it switched on */
    uint64_t used_in; /* ... in which it was used at least once */
    uint64_t uses;
    uint64_t landed;
    uint64_t asked;   /* requests, accepted or refused */
    uint64_t cooling; /* ... refused because it was cooling down */
    uint64_t rounds;  /* rounds in the maze in those matches */
    uint64_t most;    /* the most uses their cooldowns allowed in those rounds */
} S2wAbilityUse;

/*
 * Whether robots win more often in the matches in which they use it. Only
 * robots with matches both ways count. `difference` is the mean, over those
 * robots, of each one's score with the ability less its score without,
 * weighted by used * unused / (used + unused) of its matches.
 */
typedef struct S2wAbilityEffect {
    uint64_t used;     /* matches in which it was used, of robots that also went without */
    uint64_t unused;   /* ... and those in which they did not use it */
    uint64_t off;      /* ... of which it was switched off */
    double difference; /* in score: 0.1 is 10 points */
    double half_width; /* of the 95% interval around `difference` */
    S2wAbilityVerdict verdict;
} S2wAbilityEffect;

typedef struct S2wAbilitySummary {
    uint64_t entries;   /* robots' matches */
    int fewest_robots;  /* in one match */
    int most_robots;
    double margin;      /* the smallest difference called overused, in score */
    uint64_t uses;      /* of every ability */
    S2wAbilityUse use[S2W_ABILITY_COUNT];
    S2wAbilityEffect effect[S2W_ABILITY_COUNT];
} S2wAbilitySummary;

/* One robot's matches against the same number of robots. */
typedef struct S2wAbilityRobot {
    char name[S2W_NAME_MAX + 1];
    char sha256[65];
    int robots;                        /* in each of these matches */
    uint32_t matches;
    uint32_t used[S2W_ABILITY_COUNT];  /* matches in which it used the ability */
    uint32_t off[S2W_ABILITY_COUNT];   /* matches in which the ability was switched off */
    double score_used[S2W_ABILITY_COUNT];   /* summed over the matches in which it used it */
    double score_unused[S2W_ABILITY_COUNT]; /* ... and over the rest */
    double square_used[S2W_ABILITY_COUNT];  /* the scores' squares, summed the same ways */
    double square_unused[S2W_ABILITY_COUNT];
} S2wAbilityRobot;

/*
 * Summarises `entries`. An ability is overused when the difference is at
 * least `margin` (in score) and its 95% interval lies above 0. `robots`
 * gets one element per robot and number of robots in its matches, ordered
 * by name, firmware and that number.
 */
void s2w_ability_summarise(const std::vector<S2wAbilityEntry> *entries, double margin,
                           S2wAbilitySummary *summary, std::vector<S2wAbilityRobot> *robots);

/* "OVERUSED: wins more when used", "too few matches to tell", ... */
const char *s2w_ability_verdict_text(S2wAbilityVerdict verdict);

/* The summary as text tables, for a terminal. */
void s2w_ability_report(const S2wAbilitySummary *summary,
                        const std::vector<S2wAbilityRobot> *robots, std::vector<char> *out);

#endif
