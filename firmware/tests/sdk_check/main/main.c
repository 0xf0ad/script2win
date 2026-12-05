/*
 * Test firmware for the participant SDK (tests/match/match_test.cpp). It
 * runs a fixed script and prints what the SDK reported on the console, so the
 * test can compare it with what the host sent and did:
 *
 *   CHECK RANDOM <n>                    esp_random() at boot, before robot_init()
 *   CHECK BOOT <n>                      boots since power on
 *   CHECK INFO <cell_mm> <width> <height> <move_rounds> <turn_rounds> <range_mm> <ticks>
 *              <battery> <per_instruction> <per_move> <per_turn> <per_reading>
 *   CHECK SEEN <round> <front> <right> <back> <left> <radar>
 *   CHECK STATUS <round> <battery> <last_instructions>   after every SEEN
 *   CHECK ABILITYINFO <ability> <enabled> <energy> <instructions> <cooldown> <rounds>
 *              <range_mm> <percent> <self_percent>
 *   CHECK MOVE <round> <result>         verdict on the latest robot_move()
 *   CHECK ABILITY <round> <result>
 *   CHECK HACK <round> <found> <ahead> <right> <heading>   after ABILITY_HACKER
 *
 * On its first boot it restarts itself at the end of the script, to show that
 * a robot gets back into the match after a reboot.
 */
#include <inttypes.h>
#include <stdio.h>

#include "esp_attr.h"
#include "esp_random.h"
#include "esp_system.h"
#include "robot.h"

/* Boot counter in RTC memory: survives a reboot, not a power cycle. */
static RTC_NOINIT_ATTR uint32_t s_boot_magic;
static RTC_NOINIT_ATTR uint32_t s_boots;

/* Reads the sensors (one round) and prints them with the round they arrived in. */
static RobotStatus seen(void)
{
    SensorData s = robot_read_sensors();
    RobotStatus st = robot_get_status();

    printf("CHECK SEEN %" PRIu32 " %" PRId32 " %" PRId32 " %" PRId32 " %" PRId32 " %" PRId32 "\n",
           st.round, s.front_mm, s.right_mm, s.back_mm, s.left_mm, s.radar_mm);
    printf("CHECK STATUS %" PRIu32 " %" PRId32 " %" PRIu32 "\n", st.round, st.battery,
           st.last_instructions);
    return st;
}

/* Keeps reading until the latest robot_move() has its verdict, then prints it. */
static RobotStatus await_move(void)
{
    RobotStatus st = robot_get_status();

    while (st.move_result == RESULT_PENDING) {
        st = seen();
    }
    printf("CHECK MOVE %" PRIu32 " %d\n", st.round, (int)st.move_result);
    return st;
}

static void check_ability(Ability ability)
{
    RobotStatus st;

    robot_use_ability(ability);
    robot_wait_round();
    st = robot_get_status();
    printf("CHECK ABILITY %" PRIu32 " %d\n", st.round, (int)st.ability_result);
    if (ability == ABILITY_HACKER) {
        HackReport h = robot_get_hack_report();

        printf("CHECK HACK %" PRIu32 " %d %" PRId32 " %" PRId32 " %" PRId32 "\n", h.round,
               h.found ? 1 : 0, h.ahead, h.right, h.heading);
    }
}

void app_main(void)
{
    RobotStatus st;

    if (s_boot_magic != 0x53324b31u) {
        s_boot_magic = 0x53324b31u;
        s_boots = 0;
    }
    s_boots++;
    printf("CHECK RANDOM %" PRIu32 "\n", esp_random());

    robot_init();
    MatchInfo info = robot_get_info();
    printf("CHECK BOOT %" PRIu32 "\n", s_boots);
    printf("CHECK INFO %d %d %d %d %d %d %" PRIu32 " %" PRId32 " %" PRId32 " %" PRId32
           " %" PRId32 " %" PRId32 "\n",
           info.cell_mm, info.maze_width, info.maze_height, info.move_rounds, info.turn_rounds,
           info.sensor_range_mm, info.ticks_per_round, info.battery_capacity,
           info.energy_per_instruction, info.energy_per_move, info.energy_per_turn,
           info.energy_per_reading);
    for (int a = ABILITY_SPEAKER; a < ABILITY_COUNT; a++) {
        const AbilityInfo *ab = &info.abilities[a];

        printf("CHECK ABILITYINFO %d %d %" PRId32 " %" PRId32 " %" PRId32 " %" PRId32 " %" PRId32
               " %" PRId32 " %" PRId32 "\n", a, ab->enabled ? 1 : 0, ab->energy,
               ab->instructions, ab->cooldown_rounds, ab->effect_rounds, ab->range_mm,
               ab->percent, ab->self_percent);
    }

    if (s_boots == 1) {
        seen();

        /* Two moves in one round: the last one counts. */
        robot_move(TURN_LEFT);
        robot_move(TURN_RIGHT);
        st = await_move(); /* OK, and the robot is still turning */

        /* A move while still turning is ignored. */
        robot_move(TURN_LEFT);
        st = await_move(); /* BUSY */
        while (st.motion != MOTION_IDLE) {
            st = seen();
        }

        robot_move((Movement)42);
        await_move(); /* INVALID */

        check_ability(ABILITY_HAMMER);  /* MISSED: alone in the maze */
        check_ability(ABILITY_NONE);    /* NONE */
        check_ability(ABILITY_HAMMER);  /* COOLDOWN */
        check_ability((Ability)9);      /* INVALID */
        check_ability(ABILITY_HACKER);  /* OK, and no other robot found */

        for (int i = 0; i < 3; i++) {
            seen();
        }
        printf("CHECK RESTARTING\n");
        esp_restart();
    }

    for (;;) {
        seen();
    }
}
