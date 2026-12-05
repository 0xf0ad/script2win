/*
 * Test firmware for the abilities (tests/match/match_test.cpp). Both robots
 * run it, in neighbouring cells and facing each other, so every ability one
 * uses lands on the other in the same round as the other's lands on it. It
 * runs a fixed script and prints what the SDK reported:
 *
 *   CHECK USE <round> <ability> <result>    the verdict, in the round it arrived
 *   CHECK HACK <round> <found> <ahead> <right> <heading>
 *   CHECK MOVE <round> <result>             a move asked for in the hammer's round
 *   CHECK SEEN <round> <front> <right> <back> <left> <radar>   every round from round 7
 *   CHECK TURNED <round asked> <round idle>  a quarter turn, while slowed by the hammer
 *
 * Rounds 1 to 5: HACKER, HACKER again (cooldown), HAMMER with a turn (the
 * turn is refused: the robot is swinging), SPEAKER, JAMMER. Then it reads
 * its sensors for 30 rounds, turns right, and keeps reading.
 */
#include <inttypes.h>
#include <stdio.h>

#include "robot.h"

/* Uses an ability and prints its verdict, which arrives in the next round. */
static RobotStatus use(Ability ability)
{
    RobotStatus st;

    robot_use_ability(ability);
    robot_wait_round();
    st = robot_get_status();
    printf("CHECK USE %" PRIu32 " %d %d\n", st.round, (int)ability, (int)st.ability_result);
    return st;
}

/* Reads the sensors (one round) and prints them with the round they arrived in. */
static RobotStatus seen(void)
{
    SensorData s = robot_read_sensors();
    RobotStatus st = robot_get_status();

    printf("CHECK SEEN %" PRIu32 " %" PRId32 " %" PRId32 " %" PRId32 " %" PRId32 " %" PRId32 "\n",
           st.round, s.front_mm, s.right_mm, s.back_mm, s.left_mm, s.radar_mm);
    return st;
}

void app_main(void)
{
    RobotStatus st;
    HackReport h;
    uint32_t asked;

    robot_init();

    st = use(ABILITY_HACKER);
    h = robot_get_hack_report();
    printf("CHECK HACK %" PRIu32 " %d %" PRId32 " %" PRId32 " %" PRId32 "\n", h.round,
           h.found ? 1 : 0, h.ahead, h.right, h.heading);
    use(ABILITY_HACKER);

    /* A robot swinging the hammer cannot start a motion in the same round. */
    robot_move(TURN_LEFT);
    st = use(ABILITY_HAMMER);
    printf("CHECK MOVE %" PRIu32 " %d\n", st.round, (int)st.move_result);

    use(ABILITY_SPEAKER);
    use(ABILITY_JAMMER);

    for (int i = 0; i < 30; i++) {
        st = seen();
    }

    robot_move(TURN_RIGHT);
    asked = st.round;
    do {
        st = seen();
    } while (st.move_result == RESULT_PENDING || st.motion != MOTION_IDLE);
    printf("CHECK TURNED %" PRIu32 " %" PRIu32 "\n", asked, st.round);

    for (;;) {
        seen();
    }
}
