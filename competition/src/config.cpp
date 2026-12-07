/*
 * Match settings from TOML: a small reader for the part of TOML they need,
 * and a writer for the same format.
 */
#include "s2w/match/config.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <vector>

typedef enum { TYPE_INT, TYPE_UNSIGNED, TYPE_U32, TYPE_U64, TYPE_I64, TYPE_BOOL } FieldType;

/* One setting: where it lives in S2wMatchConfig and what it may be. */
typedef struct {
    const char *table;
    const char *key;
    FieldType type;
    size_t offset;
    uint64_t min;
    uint64_t max;
    const char *note; /* the comment the writer puts above it */
} Field;

#define AT(member) offsetof(S2wMatchConfig, member)
#define ABILITY(a, member) AT(world.ability[a].member)

static const Field fields[] = {
    {"simulation", "seed", TYPE_U64, AT(seed), 0, UINT64_MAX,
     "maze, sensor noise, tie-breaks and each robot's hardware RNG"},
    {"simulation", "instruction_budget_per_round", TYPE_U64, AT(round_ticks), 1, INT32_MAX,
     "instruction slots (ticks) per robot per round"},
    {"simulation", "boot_instruction_budget", TYPE_U64, AT(boot_ticks), 1, 1ull << 32,
     "ticks each robot gets to boot before round 1"},
    {"simulation", "maximum_rounds", TYPE_U32, AT(max_rounds), 1, UINT32_MAX,
     "the match ends after this many rounds"},
    {"simulation", "icount_shift", TYPE_UNSIGNED, AT(emu.icount_shift), 0, 10,
     "one tick = 2^shift ns of virtual time (9: 100000 ticks = 51.2 ms)"},

    {"maze", "width", TYPE_INT, AT(world.maze.width), 3, 255, "cells"},
    {"maze", "height", TYPE_INT, AT(world.maze.height), 3, 255, "cells"},
    {"maze", "loop_percent", TYPE_INT, AT(world.maze.loop_percent), 0, 100,
     "share of the remaining walls removed to make loops; 0: one path only"},
    {"maze", "start_percent", TYPE_INT, AT(world.maze.start_percent), 1, 100,
     "how far the starts are from the station, of the furthest possible"},

    {"robot", "cell_mm", TYPE_INT, AT(world.cell_mm), 10, 10000, "side of one cell"},
    {"robot", "move_rounds", TYPE_INT, AT(world.move_rounds), 1, 100000,
     "rounds one cell of travel takes"},
    {"robot", "turn_rounds", TYPE_INT, AT(world.turn_rounds), 1, 100000,
     "rounds a quarter turn takes"},

    {"sensors", "distance_range_mm", TYPE_INT, AT(world.distance_range_mm), 1, INT_MAX,
     "distance sensors read -1 beyond this"},
    {"sensors", "distance_noise_mm", TYPE_INT, AT(world.distance_noise_mm), 0, INT_MAX,
     "each reading is off by up to this; keep it below cell_mm / 2"},
    {"sensors", "radar_range_mm", TYPE_INT, AT(world.radar_range_mm), 0, INT_MAX,
     "0: the station is heard everywhere"},
    {"sensors", "radar_noise_mm", TYPE_INT, AT(world.radar_noise_mm), 0, INT_MAX, ""},

    {"energy", "initial_battery", TYPE_I64, AT(world.energy.battery), 0, INT32_MAX,
     "a full battery, in energy units; 0: no battery (use is still counted)"},
    {"energy", "cpu_energy_per_instruction", TYPE_I64, AT(world.energy.per_instruction), 0,
     INT32_MAX, "each instruction the firmware executes, boot included"},
    {"energy", "motor_energy_per_move", TYPE_I64, AT(world.energy.per_move), 0, INT32_MAX,
     "one cell of travel, charged when the move starts"},
    {"energy", "motor_energy_per_turn", TYPE_I64, AT(world.energy.per_turn), 0, INT32_MAX,
     "one quarter turn, charged when it starts"},
    {"energy", "sensor_energy_per_read", TYPE_I64, AT(world.energy.per_reading), 0, INT32_MAX,
     "one set of readings: four distances and the radar"},

    {"speaker", "enabled", TYPE_BOOL, ABILITY(S2W_SPEAKER, enabled), 0, 1,
     "scrambles the distance sensors of the robots within reach"},
    {"speaker", "energy_per_use", TYPE_I64, ABILITY(S2W_SPEAKER, energy), 0, INT32_MAX, ""},
    {"speaker", "instructions_per_use", TYPE_I64, ABILITY(S2W_SPEAKER, compute), 0, INT32_MAX,
     "taken from the user's next round, and charged like its own"},
    {"speaker", "cooldown_rounds", TYPE_INT, ABILITY(S2W_SPEAKER, cooldown), 1, 1000000,
     "from one use to the next"},
    {"speaker", "effect_rounds", TYPE_INT, ABILITY(S2W_SPEAKER, rounds), 0, 1000000,
     "how long the readings stay scrambled"},
    {"speaker", "range_mm", TYPE_INT, ABILITY(S2W_SPEAKER, range_mm), 0, INT32_MAX,
     "its reach, in a straight line, through walls"},

    {"jammer", "enabled", TYPE_BOOL, ABILITY(S2W_JAMMER, enabled), 0, 1,
     "a signal stronger than the station's: other robots' radar reads short"},
    {"jammer", "energy_per_round", TYPE_I64, ABILITY(S2W_JAMMER, energy), 0, INT32_MAX,
     "drawn in every round it broadcasts in"},
    {"jammer", "instructions_per_use", TYPE_I64, ABILITY(S2W_JAMMER, compute), 0, INT32_MAX, ""},
    {"jammer", "cooldown_rounds", TYPE_INT, ABILITY(S2W_JAMMER, cooldown), 1, 1000000, ""},
    {"jammer", "effect_rounds", TYPE_INT, ABILITY(S2W_JAMMER, rounds), 0, 1000000,
     "how long it broadcasts"},
    {"jammer", "signal_percent", TYPE_INT, ABILITY(S2W_JAMMER, percent), 0, 100000,
     "its strength, in percent of the station's"},

    {"hammer", "enabled", TYPE_BOOL, ABILITY(S2W_HAMMER, enabled), 0, 1,
     "hits a robot in the cell in front; the user must stand still"},
    {"hammer", "energy_per_use", TYPE_I64, ABILITY(S2W_HAMMER, energy), 0, INT32_MAX, ""},
    {"hammer", "instructions_per_use", TYPE_I64, ABILITY(S2W_HAMMER, compute), 0, INT32_MAX, ""},
    {"hammer", "cooldown_rounds", TYPE_INT, ABILITY(S2W_HAMMER, cooldown), 1, 1000000, ""},
    {"hammer", "effect_rounds", TYPE_INT, ABILITY(S2W_HAMMER, rounds), 0, 1000000,
     "how long the robot hit (and the user) stay slowed"},
    {"hammer", "victim_slowdown_percent", TYPE_INT, ABILITY(S2W_HAMMER, percent), 0, 100000,
     "how much longer the victim's moves and turns take"},
    {"hammer", "user_slowdown_percent", TYPE_INT, ABILITY(S2W_HAMMER, self_percent), 0, 100000,
     "how much longer the user's own take: the hammer is heavy"},

    {"hacker", "enabled", TYPE_BOOL, ABILITY(S2W_HACKER, enabled), 0, 1,
     "asks the station where the nearest other robot is"},
    {"hacker", "energy_per_use", TYPE_I64, ABILITY(S2W_HACKER, energy), 0, INT32_MAX, ""},
    {"hacker", "instructions_per_use", TYPE_I64, ABILITY(S2W_HACKER, compute), 0, INT32_MAX, ""},
    {"hacker", "cooldown_rounds", TYPE_INT, ABILITY(S2W_HACKER, cooldown), 1, 1000000, ""},
};

#define FIELD_COUNT (sizeof fields / sizeof fields[0])

static uint64_t get(const S2wMatchConfig *c, const Field *f) {
    const char *p = (const char *)c + f->offset;

    switch (f->type) {
    case TYPE_INT:      return (uint64_t)*(const int *)p;
    case TYPE_UNSIGNED: return *(const unsigned *)p;
    case TYPE_U32:      return *(const uint32_t *)p;
    case TYPE_U64:      return *(const uint64_t *)p;
    case TYPE_BOOL:     return *(const bool *)p ? 1 : 0;
    default:            return (uint64_t)*(const int64_t *)p;
    }
}

/* `v` has already been checked against the field's range. */
static void set(S2wMatchConfig *c, const Field *f, uint64_t v) {
    char *p = (char *)c + f->offset;

    switch (f->type) {
    case TYPE_INT:      *(int *)p = (int)v;           break;
    case TYPE_UNSIGNED: *(unsigned *)p = (unsigned)v; break;
    case TYPE_U32:      *(uint32_t *)p = (uint32_t)v; break;
    case TYPE_U64:      *(uint64_t *)p = v;           break;
    case TYPE_BOOL:     *(bool *)p = v != 0;          break;
    default:            *(int64_t *)p = (int64_t)v;   break;
    }
}

/* ---- reading ----------------------------------------------------------- */

typedef struct {
    const char *name;
    int line;
    char *error;
    size_t error_size;
} Reader;

static int problem(Reader *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static int problem(Reader *r, const char *fmt, ...) {
    va_list ap;
    int n = snprintf(r->error, r->error_size, "%s:%d: ", r->name, r->line);

    va_start(ap, fmt);
    if (n >= 0 && (size_t)n < r->error_size)
        vsnprintf(r->error + n, r->error_size - (size_t)n, fmt, ap);
    va_end(ap);
    return -1;
}

static bool is_name_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static const char *skip_blanks(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    return p;
}

/* True if only blanks and perhaps a comment are left. */
static bool at_line_end(const char *p, const char *end) {
    p = skip_blanks(p, end);
    return p == end || *p == '#';
}

/* Reads a bare name (a table or a key) into `out`; false if there is none. */
static bool read_name(const char **p, const char *end, char *out, size_t size) {
    size_t n = 0;

    while (*p < end && is_name_char(**p)) {
        if (n + 1 < size)
            out[n++] = **p;
        (*p)++;
    }
    out[n] = '\0';
    return n > 0;
}

/*
 * A non-negative decimal integer, with TOML's rules: no leading zeros, and
 * an underscore only between two digits. Explains anything else.
 */
static int read_number(Reader *r, const char **pp, const char *end, uint64_t *out) {
    const char *p = *pp;
    uint64_t v = 0;
    bool overflow = false;

    if (p < end && *p == '+')
        p++;
    if (p < end && *p == '-')
        return problem(r, "the value must not be negative");
    if (p < end && (*p == '"' || *p == '\''))
        return problem(r, "a whole number is expected here, not a string");
    if (p >= end || !isdigit((unsigned char)*p))
        return problem(r, "a whole number is expected here");
    if (*p == '0' && p + 1 < end && (isdigit((unsigned char)p[1]) || p[1] == '_' ||
                                     isalpha((unsigned char)p[1])))
        return problem(r, "write numbers in decimal, without leading zeros");
    while (p < end && (isdigit((unsigned char)*p) || *p == '_')) {
        if (*p == '_') {
            if (p + 1 >= end || !isdigit((unsigned char)p[1]) || !isdigit((unsigned char)p[-1]))
                return problem(r, "an underscore must sit between two digits");
        } else {
            unsigned d = (unsigned)(*p - '0');

            if (v > (UINT64_MAX - d) / 10)
                overflow = true;
            v = v * 10 + d;
        }
        p++;
    }
    if (p < end && (*p == '.' || *p == 'e' || *p == 'E'))
        return problem(r, "whole numbers only: energy and time are counted in whole units");
    if (overflow)
        return problem(r, "the number is too large");
    *out = v;
    *pp = p;
    return 0;
}

static const Field *find_field(const char *table, const char *key) {
    for (size_t i = 0; i < FIELD_COUNT; i++)
        if (!strcmp(fields[i].table, table) && !strcmp(fields[i].key, key))
            return &fields[i];
    return NULL;
}

/* A table is known by its first field: the index of that field, or -1. */
static int table_index(const char *table) {
    for (size_t i = 0; i < FIELD_COUNT; i++)
        if (!strcmp(fields[i].table, table))
            return (int)i;
    return -1;
}

/* TOML's true or false, followed by the end of the name. */
static int read_bool(Reader *r, const char **pp, const char *end, uint64_t *out) {
    const char *p = *pp;
    char word[8];

    if (!read_name(&p, end, word, sizeof word) || (strcmp(word, "true") && strcmp(word, "false")))
        return problem(r, "true or false is expected here");
    *out = strcmp(word, "true") == 0;
    *pp = p;
    return 0;
}

/*
 * One line, with `table` the current table ("" before the first header).
 * `table_seen` and `field_seen` are indexed like `fields`.
 */
static int read_line(Reader *r, const char *p, const char *end, char *table, size_t table_size,
                     bool *table_seen, bool *field_seen, S2wMatchConfig *config) {
    char key[64];
    uint64_t value;
    const Field *f;

    p = skip_blanks(p, end);
    if (at_line_end(p, end))
        return 0;

    if (*p == '[') {
        char name[64];

        p++;
        if (p < end && *p == '[')
            return problem(r, "arrays of tables are not used in these settings");
        p = skip_blanks(p, end);
        if (!read_name(&p, end, name, sizeof name))
            return problem(r, "a table name is expected after [");
        p = skip_blanks(p, end);
        if (p >= end || *p != ']')
            return problem(r, "] is expected after the table name");
        if (!at_line_end(p + 1, end))
            return problem(r, "nothing but a comment may follow a table header");
        if (table_index(name) < 0)
            return problem(r, "unknown table [%s]", name);
        if (table_seen[table_index(name)])
            return problem(r, "table [%s] appears twice", name);
        table_seen[table_index(name)] = true;
        snprintf(table, table_size, "%s", name);
        return 0;
    }

    if (!read_name(&p, end, key, sizeof key))
        return problem(r, "a key, a [table] or a comment is expected");
    p = skip_blanks(p, end);
    if (p >= end || *p != '=')
        return problem(r, "= is expected after %s", key);
    p = skip_blanks(p + 1, end);
    if (table[0] == '\0')
        return problem(r, "%s is outside any table; put it under one, such as [simulation]",
                       key);
    if (!strcmp(table, "simulation") && !strcmp(key, "round_duration_ms"))
        return problem(r, "round_duration_ms cannot be set: a round lasts "
                          "instruction_budget_per_round x 2^icount_shift ns");
    f = find_field(table, key);
    if (f == NULL)
        return problem(r, "unknown key %s in [%s]", key, table);
    if (field_seen[f - fields])
        return problem(r, "%s is set twice in [%s]", key, table);
    if ((f->type == TYPE_BOOL ? read_bool(r, &p, end, &value)
                              : read_number(r, &p, end, &value)) != 0)
        return -1;
    if (!at_line_end(p, end))
        return problem(r, "nothing but a comment may follow the value of %s", key);
    if (value < f->min || value > f->max)
        return problem(r, "%s must be between %" PRIu64 " and %" PRIu64, key, f->min, f->max);
    field_seen[f - fields] = true;
    set(config, f, value);
    return 0;
}

int s2w_match_config_parse(S2wMatchConfig *config, const char *text, size_t len,
                           const char *name, char *error, size_t error_size) {
    S2wMatchConfig result = *config; /* changed only if the whole text is good */
    bool table_seen[FIELD_COUNT] = {false};
    bool field_seen[FIELD_COUNT] = {false};
    char table[64] = "";
    const char *p = text;
    const char *end = text + len;
    Reader r = {name, 0, error, error_size};
    int rc = 0;

    while (p < end && rc == 0) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl != NULL ? nl : end;

        r.line++;
        if (line_end > p && line_end[-1] == '\r')
            line_end--;
        for (const char *q = p; q < line_end && rc == 0; q++)
            if (*q == '\0')
                rc = problem(&r, "the file contains a NUL byte");
        if (rc == 0)
            rc = read_line(&r, p, line_end, table, sizeof table, table_seen, field_seen,
                           &result);
        p = nl != NULL ? nl + 1 : end;
    }
    if (rc == 0)
        *config = result;
    return rc;
}

int s2w_match_config_load(S2wMatchConfig *config, const char *path, char *error,
                          size_t error_size) {
    std::vector<char> text;
    char buffer[4096];
    FILE *f = fopen(path, "rb");
    size_t n;
    int rc;

    if (f == NULL) {
        snprintf(error, error_size, "%s: %s", path, strerror(errno));
        return -1;
    }
    while ((n = fread(buffer, 1, sizeof buffer, f)) > 0)
        text.insert(text.end(), buffer, buffer + n);
    rc = ferror(f) ? -1 : 0;
    fclose(f);
    if (rc != 0) {
        snprintf(error, error_size, "%s: cannot read the file", path);
        return -1;
    }
    return s2w_match_config_parse(config, text.data(), text.size(), path, error, error_size);
}

/* ---- writing ----------------------------------------------------------- */

static void add(std::vector<char> *out, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void add(std::vector<char> *out, const char *fmt, ...) {
    char line[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n > 0)
        out->insert(out->end(), line, line + (n < (int)sizeof line ? n : (int)sizeof line - 1));
}

void s2w_match_config_format(const S2wMatchConfig *config, std::vector<char> *out) {
    const char *table = "";

    out->clear();
    add(out, "# script2win match settings (see docs/configuration.md)\n");
    for (size_t i = 0; i < FIELD_COUNT; i++) {
        const Field *f = &fields[i];

        if (strcmp(f->table, table) != 0) {
            table = f->table;
            add(out, "\n[%s]\n", table);
        }
        if (f->note[0] != '\0')
            add(out, "# %s\n", f->note);
        if (f->type == TYPE_BOOL)
            add(out, "%s = %s\n", f->key, get(config, f) ? "true" : "false");
        else
            add(out, "%s = %" PRIu64 "\n", f->key, get(config, f));
    }
}

void s2w_match_config_write(const S2wMatchConfig *config, FILE *out) {
    std::vector<char> text;

    s2w_match_config_format(config, &text);
    fwrite(text.data(), 1, text.size(), out);
}
