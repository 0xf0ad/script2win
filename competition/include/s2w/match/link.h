/*
 * The robot link, host side: reading the requests a firmware writes to its
 * UART1 and formatting the lines sent back. Plain text, one request or reply
 * per line; docs/firmware-sdk.md describes the protocol.
 *
 * Firmware -> host:
 *   HELLO <version>            the SDK started (after boot or a reboot)
 *   MOVE <movement> <seq>      this round's movement; the last one counts
 *   SENSE                      send readings at the start of the next round
 *   ABILITY <ability> <seq>
 *
 * Host -> firmware, at the start of a round:
 *   I <version> <cell_mm> <width> <height> <move_rounds> <turn_rounds> <range_mm> <ticks>
 *     <battery> <per_instruction> <per_move> <per_turn> <per_reading>
 *   A <ability> <enabled> <energy> <compute> <cooldown> <rounds> <range_mm> <percent>
 *     <self_percent>
 *   H <found> <ahead> <right> <heading>
 *   R <round> <motion> <at_station> <battery> <instructions> <move_seq> <move_result>
 *     <ability_seq> <ability_result> [<front> <right> <back> <left> <radar>]
 *
 * The I line and four A lines (abilities 1 to 4) answer HELLO. An H line, the
 * station's answer to a hacker, comes the round after one was used. The R
 * line comes every round and is always the last; the readings are on it only
 * after a SENSE.
 */
#ifndef S2W_MATCH_LINK_H
#define S2W_MATCH_LINK_H

#include <stddef.h>
#include <stdint.h>

#include "s2w/sim/world.h"

#define S2W_LINK_VERSION 3
#define S2W_LINK_LINE_MAX 63 /* longest request, newline excluded; longer ones are dropped */
#define S2W_LINK_SEQ_MAX 65535u

/* Everything one robot asked for in one round. A HELLO cancels the requests before it. */
typedef struct S2wRequests {
    bool hello;
    uint32_t hello_version;
    bool move;               /* a MOVE arrived; the fields are the last one's */
    uint32_t move_value;     /* as sent, not yet checked against S2wAction */
    uint32_t move_seq;
    bool sense;
    bool ability;
    uint32_t ability_value;
    uint32_t ability_seq;
    uint32_t lines;          /* complete lines read */
    uint32_t moves;          /* MOVE lines, counting those overridden by a later one */
    uint32_t bad_lines;      /* unknown, malformed or too long */
} S2wRequests;

/* Assembles request lines across rounds: a line counts in the round its newline arrives. */
typedef struct S2wLinkReader {
    char line[S2W_LINK_LINE_MAX + 1];
    size_t len;
    bool too_long;
} S2wLinkReader;

void s2w_link_reader_init(S2wLinkReader *reader);
void s2w_requests_clear(S2wRequests *requests);

/* Reads `len` bytes of firmware output, adding complete lines to `requests`. */
void s2w_link_read(S2wLinkReader *reader, const char *data, size_t len, S2wRequests *requests);

/* The facts on the I line. */
typedef struct S2wLinkInfo {
    int cell_mm;
    int width;
    int height;
    int move_rounds;
    int turn_rounds;
    int range_mm;
    uint64_t ticks_per_round;
    S2wEnergyConfig energy;  /* battery 0: no battery */
} S2wLinkInfo;

/* The R line. Results are S2wResult values. */
typedef struct S2wLinkStatus {
    uint32_t round;
    S2wMotion motion;
    bool at_station;
    int64_t battery;         /* left; -1 without a battery */
    uint64_t instructions;   /* executed in the robot's previous round; 0 in round 1 */
    uint32_t move_seq;       /* the last MOVE judged since HELLO; 0 = none */
    int move_result;
    uint32_t ability_seq;
    int ability_result;
    bool has_sensors;
    S2wSensors sensors;
} S2wLinkStatus;

/*
 * Write one line, newline included, NUL-terminated. Return its length, or 0
 * if `size` is too small.
 */
size_t s2w_link_format_info(const S2wLinkInfo *info, char *out, size_t size);
size_t s2w_link_format_ability(int ability, const S2wAbilityConfig *config, char *out,
                               size_t size);
size_t s2w_link_format_hack(const S2wHackReport *report, char *out, size_t size);
size_t s2w_link_format_status(const S2wLinkStatus *status, char *out, size_t size);

#endif
