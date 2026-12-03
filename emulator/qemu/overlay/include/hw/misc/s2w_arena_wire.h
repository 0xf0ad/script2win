/*
 * Wire format between the patched QEMU and the host runner.
 *
 * This header is the single definition of the protocol: QEMU and the C++
 * runner both include it. Both ends are processes on the same little-endian
 * host, connected by an inherited socket pair, so the structs go on the wire
 * as they are laid out in memory (no padding; see the size checks below).
 *
 *   QEMU -> host  report (round 0, before the first guest instruction)
 *   host -> QEMU  grant  (RUN, n ticks, bytes for UART1)
 *   QEMU -> host  report (after exactly n ticks)
 *   ...
 *
 * While QEMU waits for a grant the guest is completely frozen.
 */
#ifndef S2W_ARENA_WIRE_H
#define S2W_ARENA_WIRE_H

#include <stdint.h>

#define S2W_MAGIC_GRANT   0x47573253u /* "S2WG" */
#define S2W_MAGIC_REPORT  0x52573253u /* "S2WR" */

#define S2W_CMD_RUN       1u
#define S2W_CMD_QUIT      2u

/* Largest host -> UART1 payload accepted in one grant. */
#define S2W_MAX_RX        4096u
/* Guest output kept per round. Anything beyond is discarded and counted. */
#define S2W_MAX_UART1_TX  4096u
#define S2W_MAX_UART0_TX  16384u
/* Largest budget for one grant. */
#define S2W_MAX_TICKS     (1ull << 32)

struct s2w_grant {
    uint32_t magic;
    uint32_t command;
    uint64_t ticks;     /* instruction slots to run before the next stop */
    uint32_t rx_len;    /* bytes following this header, for UART1 RX */
    uint32_t reserved;
};

struct s2w_report {
    uint32_t magic;
    uint32_t round;              /* 0 = ready, then 1, 2, ... */
    uint64_t vtime_ns;           /* guest virtual time at the stop */
    uint64_t ticks;              /* slots granted for this round */
    uint64_t instructions;       /* guest instructions executed this round */
    uint64_t total_instructions; /* ... since power on */
    uint32_t guest_resets;       /* guest-initiated resets since power on */
    uint32_t uart1_len;          /* payload: uart1 bytes, then uart0 bytes */
    uint32_t uart0_len;
    uint32_t uart1_dropped;
    uint32_t uart0_dropped;
    uint32_t ns_per_tick;
};

#ifdef __cplusplus
static_assert(sizeof(s2w_grant) == 24, "grant layout");
static_assert(sizeof(s2w_report) == 64, "report layout");
#else
_Static_assert(sizeof(struct s2w_grant) == 24, "grant layout");
_Static_assert(sizeof(struct s2w_report) == 64, "report layout");
#endif

#endif
