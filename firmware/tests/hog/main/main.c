/*
 * Test firmware (tests/match/match_test.cpp): a robot that only burns its
 * budget. After robot_init() it spins forever on the main task and on two
 * more tasks of the same priority, and never moves or reads its sensors.
 *
 * The tests use it to show that extra tasks get no extra instructions, that
 * the battery runs out exactly when the instructions add up to it, and that
 * an opponent's appetite does not change a robot's own match.
 */
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "robot.h"

static volatile uint32_t s_spins[3];

static void spin(void *arg)
{
    volatile uint32_t *counter = (volatile uint32_t *)arg;

    for (;;) {
        (*counter)++;
    }
}

void app_main(void)
{
    robot_init();
    xTaskCreate(spin, "spin1", 2048, (void *)&s_spins[1], tskIDLE_PRIORITY + 1, NULL);
    xTaskCreate(spin, "spin2", 2048, (void *)&s_spins[2], tskIDLE_PRIORITY + 1, NULL);
    spin((void *)&s_spins[0]);
}
