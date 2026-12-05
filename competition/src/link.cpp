/* The robot link protocol, host side. */
#include "s2w/match/link.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

void s2w_link_reader_init(S2wLinkReader *r) {
    r->len = 0;
    r->too_long = false;
}

void s2w_requests_clear(S2wRequests *q) {
    memset(q, 0, sizeof *q);
}

/* Reads one decimal number of at most 10 digits at *p, after exactly one space. */
static bool number(const char **p, uint32_t *out) {
    const char *s = *p;
    uint64_t v = 0;
    int digits = 0;

    if (*s++ != ' ')
        return false;
    while (*s >= '0' && *s <= '9' && digits < 10) {
        v = v * 10 + (uint64_t)(*s++ - '0');
        digits++;
    }
    if (digits == 0 || v > UINT32_MAX || (*s >= '0' && *s <= '9'))
        return false;
    *out = (uint32_t)v;
    *p = s;
    return true;
}

/* True if `line` is `word` followed by exactly `count` numbers. */
static bool parse(const char *line, const char *word, uint32_t *values, int count) {
    size_t n = strlen(word);
    const char *p = line + n;

    if (strncmp(line, word, n) != 0)
        return false;
    for (int i = 0; i < count; i++)
        if (!number(&p, &values[i]))
            return false;
    return *p == '\0';
}

static void request(const char *line, S2wRequests *q) {
    uint32_t v[2];

    q->lines++;
    if (parse(line, "HELLO", v, 1)) {
        /* A new session: requests earlier in the round came from before a reboot. */
        q->hello = true;
        q->hello_version = v[0];
        q->move = false;
        q->sense = false;
        q->ability = false;
    } else if (parse(line, "MOVE", v, 2) && v[1] <= S2W_LINK_SEQ_MAX) {
        q->move = true;
        q->move_value = v[0];
        q->move_seq = v[1];
        q->moves++;
    } else if (parse(line, "SENSE", v, 0)) {
        q->sense = true;
    } else if (parse(line, "ABILITY", v, 2) && v[1] <= S2W_LINK_SEQ_MAX) {
        q->ability = true;
        q->ability_value = v[0];
        q->ability_seq = v[1];
    } else {
        q->bad_lines++;
    }
}

void s2w_link_read(S2wLinkReader *r, const char *data, size_t len, S2wRequests *q) {
    for (size_t i = 0; i < len; i++) {
        char c = data[i];

        if (c == '\n') {
            if (r->too_long) {
                q->lines++;
                q->bad_lines++;
            } else {
                r->line[r->len] = '\0';
                request(r->line, q);
            }
            r->len = 0;
            r->too_long = false;
        } else if (c == '\r') {
            continue; /* tolerate CRLF */
        } else if (r->len < S2W_LINK_LINE_MAX) {
            r->line[r->len++] = c;
        } else {
            r->too_long = true;
        }
    }
}

/* snprintf's result as a line length, or 0 if it did not fit. */
static size_t fitted(int n, size_t size) {
    return n > 0 && (size_t)n < size ? (size_t)n : 0;
}

size_t s2w_link_format_info(const S2wLinkInfo *i, char *out, size_t size) {
    const S2wEnergyConfig *e = &i->energy;
    int n = snprintf(out, size,
                     "I %d %d %d %d %d %d %d %" PRIu64 " %" PRId64 " %" PRId64 " %" PRId64
                     " %" PRId64 " %" PRId64 "\n",
                     S2W_LINK_VERSION, i->cell_mm, i->width, i->height, i->move_rounds,
                     i->turn_rounds, i->range_mm, i->ticks_per_round, e->battery,
                     e->per_instruction, e->per_move, e->per_turn, e->per_reading);

    return fitted(n, size);
}

size_t s2w_link_format_ability(int ability, const S2wAbilityConfig *a, char *out,
                               size_t size) {
    int n = snprintf(out, size, "A %d %d %" PRId64 " %" PRId64 " %d %d %d %d %d\n", ability,
                     a->enabled ? 1 : 0, a->energy, a->compute, a->cooldown, a->rounds,
                     a->range_mm, a->percent, a->self_percent);

    return fitted(n, size);
}

size_t s2w_link_format_hack(const S2wHackReport *h, char *out, size_t size) {
    int n = snprintf(out, size, "H %d %d %d %d\n", h->found ? 1 : 0, h->ahead, h->right,
                     h->heading);

    return fitted(n, size);
}

size_t s2w_link_format_status(const S2wLinkStatus *s, char *out, size_t size) {
    int n = snprintf(out, size,
                     "R %" PRIu32 " %d %d %" PRId64 " %" PRIu64 " %" PRIu32 " %d %" PRIu32 " %d",
                     s->round, (int)s->motion, s->at_station ? 1 : 0, s->battery, s->instructions,
                     s->move_seq, s->move_result, s->ability_seq, s->ability_result);
    size_t len = fitted(n, size);

    if (len == 0)
        return 0;
    if (s->has_sensors) {
        const S2wSensors *v = &s->sensors;

        n = snprintf(out + len, size - len, " %" PRId32 " %" PRId32 " %" PRId32 " %" PRId32
                     " %" PRId32, v->front_mm, v->right_mm, v->back_mm, v->left_mm, v->radar_mm);
        if (fitted(n, size - len) == 0)
            return 0;
        len += (size_t)n;
    }
    if (len + 2 > size)
        return 0;
    out[len++] = '\n';
    out[len] = '\0';
    return len;
}
