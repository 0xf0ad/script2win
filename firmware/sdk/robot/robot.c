/*
 * The participant SDK: robot.h's calls on top of the UART1 text protocol
 * described in docs/firmware-sdk.md.
 *
 * Parsing and formatting are written out by hand rather than with scanf and
 * printf, because every instruction counts against the robot's budget.
 */
#include "robot.h"

#include <stddef.h>
#include <string.h>

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"

#define LINK UART_NUM_1 /* the robot link; UART0 stays the console */
#define HOST_LINE_MAX 160    /* longest host line accepted */

static bool s_installed;      /* UART driver set up */
static bool s_started;        /* robot_init() has returned */
static char s_line[HOST_LINE_MAX]; /* host line being assembled */
static size_t s_len;
static bool s_overflow;       /* the current line is too long: drop it */

static RobotStatus s_status;
static MatchInfo s_info;
static SensorData s_sensors;
static uint32_t s_rounds;      /* R lines seen since power on */
static uint32_t s_info_round;  /* s_rounds when the last I line arrived */
static bool s_have_info;
static bool s_new_sensors;     /* readings arrived since the last SENSE */
static uint16_t s_move_seq;    /* number of the latest MOVE sent; 0 = none */
static uint16_t s_ability_seq;
static HackReport s_hack;      /* the latest answer to a hacker ... */
static HackReport s_hack_next; /* ... and one that arrived ahead of its round's R line */
static bool s_hack_waiting;

/* ---- parsing host lines ------------------------------------------------- */

/* Reads one space-separated decimal integer at *p. */
static bool parse_int(const char **p, int32_t *out) {
    const char *s = *p;
    bool negative = false;
    int32_t v = 0;

    while (*s == ' ') {
        s++;
    }
    if (*s == '-') {
        negative = true;
        s++;
    }
    if (*s < '0' || *s > '9') {
        return false;
    }
    while (*s >= '0' && *s <= '9') {
        int32_t d = *s++ - '0';

        if (v > (INT32_MAX - d) / 10) {
            return false; /* would overflow */
        }
        v = v * 10 + d;
    }
    *out = negative ? -v : v;
    *p = s;
    return true;
}

/* Reads up to `max` integers; returns how many were read. */
static int parse_fields(const char *s, int32_t *out, int max) {
    int n = 0;

    while (n < max && parse_int(&s, &out[n])) {
        n++;
    }
    while (*s == ' ') {
        s++;
    }
    return *s == '\0' ? n : -1; /* trailing junk: reject the line */
}

static bool valid_result(int32_t r) {
    return r >= RESULT_NONE && r <= RESULT_OUT_OF_RANGE && r != RESULT_PENDING;
}

/*
 * I <version> <cell_mm> <width> <height> <move_rounds> <turn_rounds> <range_mm> <ticks>
 *   <battery> <per_instruction> <per_move> <per_turn> <per_reading>
 */
static void on_info(const char *s) {
    int32_t f[13];

    if (parse_fields(s, f, 13) != 13 || f[0] != ROBOT_PROTOCOL_VERSION)
        return;

    s_info.cell_mm = f[1];
    s_info.maze_width = f[2];
    s_info.maze_height = f[3];
    s_info.move_rounds = f[4];
    s_info.turn_rounds = f[5];
    s_info.sensor_range_mm = f[6];
    s_info.ticks_per_round = (uint32_t)f[7];
    s_info.battery_capacity = f[8];
    s_info.energy_per_instruction = f[9];
    s_info.energy_per_move = f[10];
    s_info.energy_per_turn = f[11];
    s_info.energy_per_reading = f[12];
    s_have_info = true;
    s_info_round = s_rounds;
}

/* A <ability> <enabled> <energy> <compute> <cooldown> <rounds> <range_mm> <percent> <self> */
static void on_ability(const char *s) {
    int32_t f[9];
    AbilityInfo *a;

    if (parse_fields(s, f, 9) != 9 || f[0] <= ABILITY_NONE || f[0] >= ABILITY_COUNT)
        return;

    a = &s_info.abilities[f[0]];
    a->enabled = f[1] != 0;
    a->energy = f[2];
    a->instructions = f[3];
    a->cooldown_rounds = f[4];
    a->effect_rounds = f[5];
    a->range_mm = f[6];
    a->percent = f[7];
    a->self_percent = f[8];
}

/* H <found> <ahead> <right> <heading>: it belongs to the R line that follows. */
static void on_hack(const char *s) {
    int32_t f[4];

    if (parse_fields(s, f, 4) != 4) {
        return;
    }
    s_hack_next.found = f[0] != 0;
    s_hack_next.ahead = f[1];
    s_hack_next.right = f[2];
    s_hack_next.heading = f[3];
    s_hack_waiting = true;
}

/*
 * R <round> <motion> <at_station> <battery> <instructions> <move_seq> <move_result>
 *   <ability_seq> <ability_result> [<front> <right> <back> <left> <radar>]
 */
static void on_round(const char *s) {
    int32_t f[14];
    int n = parse_fields(s, f, 14);

    if ((n != 9 && n != 14) || f[1] < MOTION_IDLE || f[1] > MOTION_TURNING ||
        !valid_result(f[6]) || !valid_result(f[8])) {
        return;
    }
    s_status.round = (uint32_t)f[0];
    s_status.motion = (Motion)f[1];
    s_status.at_station = f[2] != 0;
    s_status.battery = f[3];
    s_status.last_instructions = (uint32_t)f[4];
    /* A verdict counts only for the request this firmware sent last. */
    if (s_move_seq != 0 && f[5] == s_move_seq)
        s_status.move_result = (ActionResult)f[6];
    if (s_ability_seq != 0 && f[7] == s_ability_seq)
        s_status.ability_result = (ActionResult)f[8];
    if (n == 14) {
        s_sensors.front_mm = f[9];
        s_sensors.right_mm = f[10];
        s_sensors.back_mm = f[11];
        s_sensors.left_mm = f[12];
        s_sensors.radar_mm = f[13];
        s_new_sensors = true;
    }
    if (s_hack_waiting) {
        s_hack = s_hack_next;
        s_hack.round = s_status.round;
        s_hack_waiting = false;
    }
    s_rounds++;
}

static void on_line(const char *line) {
    if (line[0] == 'R' && line[1] == ' ')      on_round(line + 2);
    else if (line[0] == 'I' && line[1] == ' ') on_info(line + 2);
    else if (line[0] == 'A' && line[1] == ' ') on_ability(line + 2);
    else if (line[0] == 'H' && line[1] == ' ') on_hack(line + 2);
    /* Anything else is ignored. */
}

static void feed(const uint8_t *data, int n) {
    for (int i = 0; i < n; i++) {
        char c = (char)data[i];

        if (c == '\n') {
            if (!s_overflow) {
                s_line[s_len] = '\0';
                on_line(s_line);
            }
            s_len = 0;
            s_overflow = false;
        } else if (c != '\r') {
            if (s_len + 1 < sizeof s_line) {
                s_line[s_len++] = c;
            } else {
                s_overflow = true;
            }
        }
    }
}

/*
 * Handles everything that has arrived. If nothing has and `block` is set,
 * sleeps until something does (the CPU idles meanwhile).
 */
static void pump(bool block) {
    uint8_t buf[64];
    size_t avail = 0;

    uart_get_buffered_data_len(LINK, &avail);
    if (avail == 0) {
        if (!block) {
            return;
        }
        int n = uart_read_bytes(LINK, buf, 1, portMAX_DELAY);
        if (n > 0) {
            feed(buf, n);
        }
        uart_get_buffered_data_len(LINK, &avail);
    }
    while (avail > 0) {
        int n = uart_read_bytes(LINK, buf, avail < sizeof buf ? avail : sizeof buf, 0);
        if (n <= 0) {
            break;
        }
        feed(buf, n);
        avail -= (size_t)n;
    }
}

/* ---- sending requests --------------------------------------------------- */

/* Appends the decimal digits of v at p; returns the new end. */
static char *put_uint(char *p, uint32_t v) {
    char digits[10];
    int n = 0;

    do {
        digits[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v != 0);
    while (n > 0) {
        *p++ = digits[--n];
    }
    return p;
}

/* Sends "<word> <a> <b>\n"; b is left out if negative. */
static void send(const char *word, uint32_t a, int32_t b) {
    char line[32];
    size_t len = strlen(word);
    char *p = line;

    memcpy(p, word, len);
    p += len;
    *p++ = ' ';
    p = put_uint(p, a);
    if (b >= 0) {
        *p++ = ' ';
        p = put_uint(p, (uint32_t)b);
    }
    *p++ = '\n';
    uart_write_bytes(LINK, line, (size_t)(p - line));
}

static void ensure_started(void) {
    if (!s_started)
        robot_init();
}

/* ---- the API ------------------------------------------------------------ */

void robot_init(void) {
    if (!s_installed) {
        const uart_config_t cfg = {
            .baud_rate = 921600,
            .data_bits = UART_DATA_8_BITS,
            .parity = UART_PARITY_DISABLE,
            .stop_bits = UART_STOP_BITS_1,
            .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
            .source_clk = UART_SCLK_DEFAULT,
        };
        /* 1 KB receive buffer; no transmit buffer, so writes go straight out. */
        ESP_ERROR_CHECK(uart_driver_install(LINK, 1024, 0, 0, NULL, 0));
        ESP_ERROR_CHECK(uart_param_config(LINK, &cfg));
        ESP_ERROR_CHECK(uart_set_pin(LINK, 4, 5, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
        s_installed = true;
    }

    /* A fresh session: the host forgets earlier requests when it sees HELLO. */
    memset(&s_status, 0, sizeof s_status);
    memset(&s_hack, 0, sizeof s_hack);
    s_hack_waiting = false;
    s_move_seq = 0;
    s_ability_seq = 0;
    s_have_info = false;
    s_new_sensors = false;
    send("HELLO", ROBOT_PROTOCOL_VERSION, -1);

    /* The host answers with an I line, then the round's R line. */
    while (!s_have_info || s_rounds == s_info_round) {
        pump(true);
    }
    s_started = true;
}

SensorData robot_read_sensors(void) {
    ensure_started();
    pump(false); /* older lines first, so the next readings are the reply */
    s_new_sensors = false;
    uart_write_bytes(LINK, "SENSE\n", 6);
    while (!s_new_sensors)
        pump(true);
    return s_sensors;
}

void robot_move(Movement movement) {
    ensure_started();
    s_move_seq = (uint16_t)(s_move_seq % 65535u + 1u);
    send("MOVE", (uint32_t)movement, s_move_seq);
    s_status.move_result = RESULT_PENDING;
}

void robot_use_ability(Ability ability) {
    ensure_started();
    s_ability_seq = (uint16_t)(s_ability_seq % 65535u + 1u);
    send("ABILITY", (uint32_t)ability, s_ability_seq);
    s_status.ability_result = RESULT_PENDING;
}

HackReport robot_get_hack_report(void) {
    ensure_started();
    pump(false);
    return s_hack;
}

RobotStatus robot_get_status(void) {
    ensure_started();
    pump(false);
    return s_status;
}

void robot_wait_round(void) {
    uint32_t seen;

    ensure_started();
    seen = s_rounds;
    while (s_rounds == seen)
        pump(true);
}

MatchInfo robot_get_info(void) {
    ensure_started();
    return s_info;
}
