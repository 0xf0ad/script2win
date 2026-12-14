/*
 * Saboteur robot: an explorer that steers by the radar and gets in the
 * other robot's way.
 *
 * It explores like the explorer example (firmware/examples/components/
 * maze_explorer), but of the cells it has not visited it heads for the one
 * whose route plus straight-line distance to the station is shortest, as
 * the radar read next to it. On the way it uses the four abilities:
 *
 *   HACKER   every HACK_EVERY rounds, to find out where the nearest robot is;
 *   SPEAKER  when the last answer put that robot within the speaker's
 *            reach: its distance sensors read nonsense for a while;
 *   JAMMER   when it was within JAM_CELLS: its radar reads short, pulled
 *            toward this robot;
 *   HAMMER   when a move forward was refused because a robot was in the way:
 *            that robot is in the cell in front, so hit it.
 *
 * It keeps a quarter of its battery for driving: no ability that would take
 * it below that.
 */
#include <stdio.h>

#include "maze_explorer.h"
#include "robot.h"

#define HACK_EVERY 100   /* rounds between two hacks */
#define FRESH_ROUNDS 4   /* how long a hacker's answer is worth acting on */
#define JAM_CELLS 6      /* jam a robot within this many cells, in a straight line */

typedef struct {
    MatchInfo info;
    uint32_t ready[ABILITY_COUNT]; /* the first round each ability can be used in again */
    HackReport target;             /* the last answer that found the other robot */
    uint32_t next_hack;
} Saboteur;

/* What ability `a` will take from the battery in all. */
static int64_t energy_of(const Saboteur *s, Ability a) {
    const AbilityInfo *ab = &s->info.abilities[a];
    int64_t energy = ab->energy;

    if (a == ABILITY_JAMMER) {
        energy *= ab->effect_rounds; /* drawn round by round */
    }
    return energy + (int64_t)ab->instructions * s->info.energy_per_instruction;
}

/* True if ability `a` can be used now and leaves the reserve alone. */
static bool ready(const Saboteur *s, Ability a, const RobotStatus *st) {
    if (!s->info.abilities[a].enabled || st->round < s->ready[a]) {
        return false;
    }
    return st->battery < 0 || st->battery - energy_of(s, a) > s->info.battery_capacity / 4;
}

/* Uses ability `a` this round and notes the first round it can be used again. */
static void use(Saboteur *s, Ability a, const RobotStatus *st) {
    robot_use_ability(a);
    s->ready[a] = st->round + (uint32_t)s->info.abilities[a].cooldown_rounds;
}

/* True if the other robot was found recently, within `mm` in a straight line. */
static bool target_within(const Saboteur *s, const RobotStatus *st, int64_t mm) {
    const HackReport *h = &s->target;
    int64_t cells2 = (int64_t)h->ahead * h->ahead + (int64_t)h->right * h->right;
    int64_t cell = s->info.cell_mm;

    return h->found && st->round - h->round <= FRESH_ROUNDS && cells2 * cell * cell <= mm * mm;
}

/*
 * The ability to use this round, or ABILITY_NONE: the hammer if a robot just
 * blocked the move ahead, else the speaker or the jammer if a recent hack put
 * the nearest robot within its reach, else a hack when one is due. Each only if
 * ready() allows it.
 */
static Ability choose(Saboteur *s, const RobotStatus *st, bool blocked_ahead) {
    int64_t jam_mm = (int64_t)JAM_CELLS * s->info.cell_mm;

    if (blocked_ahead && ready(s, ABILITY_HAMMER, st)) {
        return ABILITY_HAMMER;
    }
    if (target_within(s, st, s->info.abilities[ABILITY_SPEAKER].range_mm) &&
        ready(s, ABILITY_SPEAKER, st)) {
        return ABILITY_SPEAKER;
    }
    if (target_within(s, st, jam_mm) && ready(s, ABILITY_JAMMER, st)) {
        return ABILITY_JAMMER;
    }
    if (st->round >= s->next_hack && ready(s, ABILITY_HACKER, st)) {
        s->next_hack = st->round + HACK_EVERY;
        return ABILITY_HACKER;
    }
    return ABILITY_NONE;
}

/*
 * The robot's program: sets up the explorer with the radar, then each round
 * picks a move and an ability and sends them. It never returns; with a maze
 * too big for the map it just lets the rounds pass.
 */
void app_main(void) {
    static Explorer explorer;
    static Saboteur s;
    int max_side;

    robot_init();
    s.info = robot_get_info();
    s.next_hack = 1;
    max_side = s.info.maze_width > s.info.maze_height ? s.info.maze_width : s.info.maze_height;
    if (!explorer_init(&explorer, s.info.cell_mm, max_side, 8)) {
        printf("saboteur: a %dx%d maze is too big for this robot's map\n", s.info.maze_width,
               s.info.maze_height);
        for (;;) {
            robot_wait_round();
        }
    }
    if (!explorer_use_radar(&explorer)) {
        printf("saboteur: no memory for the radar map; exploring without it\n");
    }

    for (;;) {
        SensorData sd = robot_read_sensors();
        RobotStatus st = robot_get_status();
        HackReport h = robot_get_hack_report();
        /* A move forward refused because of a robot: it is in the cell in front. */
        bool blocked_ahead = explorer.pending == MOVE_FORWARD &&
                             st.move_result == RESULT_BLOCKED && st.motion == MOTION_IDLE;
        Movement m = explorer_act(&explorer, &sd, &st);
        Ability a;

        if (h.round == st.round && h.found) {
            s.target = h;
        }
        a = choose(&s, &st, blocked_ahead);
        if (a == ABILITY_HAMMER) {
            /* A robot swinging the hammer cannot move: a step aside waits for the next round. */
            explorer_cancel(&explorer);
            m = STOP;
        }
        if (a != ABILITY_NONE) {
            use(&s, a, &st);
        }
        if (m != STOP) {
            robot_move(m);
        }
    }
}
