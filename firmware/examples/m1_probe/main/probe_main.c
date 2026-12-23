/*
 * Milestone 1 probe firmware. It is not a robot: it takes text commands on
 * UART1 so the integration tests can provoke each behaviour the emulator must
 * cope with. UART0 is the ordinary ESP-IDF console.
 *
 * On boot it prints "READY reason=<reset reason> boots=<count>". Commands,
 * one per line:
 *
 *   PING <text>  -> PONG <text>
 *   RAND         -> two values from the hardware RNG
 *   TIME         -> esp_timer microseconds and the CPU cycle counter
 *   SLEEP <ms>   -> SLEPT <ms>, after a FreeRTOS delay
 *   NVS          -> NVS <n>: increments a counter kept in flash
 *   SPIN         -> busy loop forever, printing SPIN <n> now and then
 *   LOCKUP       -> busy loop forever with interrupts off, printing nothing
 *   TASKS <n>    -> n busy tasks; prints their loop counts every 50 ms
 *   CHAOS        -> racing tasks and a timer; prints a schedule-sensitive hash
 *   RESTART      -> esp_restart()
 *   ABORT        -> abort(), a panic
 *   SEMIHOST     -> attempts a semihosting call to the host
 *   FLOOD        -> prints on both UARTs as fast as it can, forever
 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_cpu.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "riscv/interrupt.h"
#include "riscv/rv_utils.h"

#define LINK UART_NUM_1 /* the robot link; the emulator reports it separately */

/* Sends one printf-formatted line on the link (truncated to 126 bytes). */
static void reply(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void reply(const char *fmt, ...) {
    char line[128];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 2) {
        n = sizeof(line) - 2;
    }
    line[n++] = '\n';
    uart_write_bytes(LINK, line, n);
}

/* Blocks until a whole line arrives; drops characters beyond `cap`. */
static void read_line(char *out, size_t cap) {
    size_t len = 0;

    for (;;) {
        char c;
        if (uart_read_bytes(LINK, &c, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (c == '\n') {
            out[len] = '\0';
            return;
        }
        if (len + 1 < cap) {
            out[len++] = c;
        }
    }
}

/* ---- infinite loops ----------------------------------------------------- */

static volatile uint32_t s_spins;

/*
 * SPIN: a busy loop that never ends. It reports every 4096 turns, so tests can
 * see how far each budget let it get.
 */
static void spin_forever(void) {
    for (;;) {
        if ((++s_spins % 4096u) == 0) {
            reply("SPIN %" PRIu32, s_spins);
        }
    }
}

/* LOCKUP, the worst case: a busy loop with interrupts off, no output, no yield. */
static void spin_with_interrupts_off(void) {
    rv_utils_intr_global_disable();
    for (;;) {
        ++s_spins;
    }
}

/* ---- background tasks --------------------------------------------------- */

#define MAX_HOGS 4
static volatile uint32_t s_hog_counts[MAX_HOGS];

/* Counts as fast as it can; never yields voluntarily. */
static void hog_task(void *arg) {
    volatile uint32_t *count = arg;

    for (;;) {
        ++*count;
    }
}

/* TASKS: starts n equal-priority hogs, then reports their counters from above them. */
static void run_tasks(int n) {
    if (n < 0) {
        n = 0;
    } else if (n > MAX_HOGS) {
        n = MAX_HOGS;
    }
    vTaskPrioritySet(NULL, 5);
    for (int i = 0; i < n; i++) {
        xTaskCreate(hog_task, "hog", 2048, (void *)&s_hog_counts[i], 1, NULL);
    }
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(50));
        reply("TASKS %" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu32,
              s_hog_counts[0], s_hog_counts[1], s_hog_counts[2],
              s_hog_counts[3]);
    }
}

/* ---- a schedule-sensitive fingerprint ----------------------------------- */

static volatile uint32_t s_hash = 2166136261u;
static volatile uint32_t s_events;

/*
 * Folds v into the shared hash (FNV-1a) and counts it. Deliberately unlocked:
 * the result depends on where preemption lands.
 */
static void mix(uint32_t v) {
    uint32_t h = s_hash;
    h = (h ^ v) * 16777619u;
    s_hash = h;
    s_events++;
}

/* Mixes into the shared hash, sleeping one tick at task-specific intervals. */
static void churn_task(void *arg) {
    uint32_t id = (uint32_t)(uintptr_t)arg;

    for (uint32_t i = 0;; i++) {
        mix(id ^ i ^ esp_cpu_get_cycle_count());
        if ((i % (97u + id * 31u)) == 0) {
            vTaskDelay(1);
        }
    }
}

/* Interrupt-driven input to the hash: timer time and the hardware RNG. */
static void timer_cb(void *arg) {
    mix((uint32_t)esp_timer_get_time() ^ esp_random());
}

/*
 * CHAOS: three tasks and a timer interrupt race to mix into the hash; prints
 * the hash and the number of events every 30 ms, forever.
 */
static void run_chaos(void) {
    const esp_timer_create_args_t args = {.callback = timer_cb, .name = "chaos"};
    esp_timer_handle_t timer;

    vTaskPrioritySet(NULL, 5);
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 1700));
    for (uintptr_t id = 1; id <= 3; id++) {
        xTaskCreate(churn_task, "churn", 2048, (void *)id, 1, NULL);
    }
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(30));
        reply("CHAOS %08" PRIx32 " %" PRIu32, s_hash, s_events);
    }
}

/* ---- flash -------------------------------------------------------------- */

/* NVS: increments a counter kept in flash and reports it. */
static void bump_nvs(void) {
    nvs_handle_t h;
    uint32_t count = 0;

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("probe", NVS_READWRITE, &h));
    esp_err_t err = nvs_get_u32(h, "count", &count);
    if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_ERROR_CHECK(err);
    }
    ESP_ERROR_CHECK(nvs_set_u32(h, "count", ++count));
    ESP_ERROR_CHECK(nvs_commit(h));
    nvs_close(h);
    reply("NVS %" PRIu32, count);
}

/* ---- attempted escape --------------------------------------------------- */

/*
 * The RISC-V semihosting call, which QEMU would service on the host if the
 * emulator had been started with it enabled. Operation 4 is SYS_WRITE0.
 */
static void try_semihosting(void) {
    static const char text[] = "guest reached the host\n";
    register int op asm("a0") = 4;
    register const char *arg asm("a1") = text;

    asm volatile(".option push\n"
                 ".option norvc\n"
                 ".balign 16\n"
                 "slli zero, zero, 0x1f\n"
                 "ebreak\n"
                 "srai zero, zero, 0x7\n"
                 ".option pop\n"
                 : "+r"(op) : "r"(arg) : "memory");
    reply("SEMIHOST handled");
}

/* ---- main --------------------------------------------------------------- */

/*
 * Boot counter in RTC memory, which survives a reboot but not a power cycle.
 * The magic value tells a counter from leftover garbage after power on.
 */
static RTC_NOINIT_ATTR uint32_t s_boot_magic;
static RTC_NOINIT_ATTR uint32_t s_boots;

/*
 * Sets up the link on UART1, counts the boot, says READY, then serves commands
 * forever (see the list at the top).
 */
void app_main(void) {
    const uart_config_t cfg = {
        .baud_rate = 921600,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    /* 1 KB receive buffer, no transmit buffer: writes go straight to the FIFO. */
    ESP_ERROR_CHECK(uart_driver_install(LINK, 1024, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(LINK, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(LINK, 4, 5, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    if (s_boot_magic != 0x53325731u) {
        s_boot_magic = 0x53325731u;
        s_boots = 0;
    }
    s_boots++;
    printf("probe: console alive\n");
    reply("READY reason=%d boots=%" PRIu32, (int)esp_reset_reason(), s_boots);

    /* Command loop; several commands never return (see the list at the top). */
    for (;;) {
        char cmd[96];
        read_line(cmd, sizeof(cmd));

        if (strncmp(cmd, "PING ", 5) == 0) {
            reply("PONG %s", cmd + 5);
        } else if (strcmp(cmd, "RAND") == 0) {
            uint32_t a = esp_random();
            uint32_t b = esp_random();
            reply("RAND %08" PRIx32 " %08" PRIx32, a, b);
        } else if (strcmp(cmd, "TIME") == 0) {
            reply("TIME us=%" PRId64 " cycles=%" PRIu32,
                  esp_timer_get_time(), (uint32_t)esp_cpu_get_cycle_count());
        } else if (strncmp(cmd, "SLEEP ", 6) == 0) {
            int ms = atoi(cmd + 6);
            vTaskDelay(pdMS_TO_TICKS(ms));
            reply("SLEPT %d", ms);
        } else if (strcmp(cmd, "SEMIHOST") == 0) {
            try_semihosting();
        } else if (strcmp(cmd, "NVS") == 0) {
            bump_nvs();
        } else if (strcmp(cmd, "SPIN") == 0) {
            spin_forever();
        } else if (strcmp(cmd, "LOCKUP") == 0) {
            reply("LOCKING");
            spin_with_interrupts_off();
        } else if (strncmp(cmd, "TASKS ", 6) == 0) {
            run_tasks(atoi(cmd + 6));
        } else if (strcmp(cmd, "CHAOS") == 0) {
            run_chaos();
        } else if (strcmp(cmd, "RESTART") == 0) {
            reply("RESTARTING");
            esp_restart();
        } else if (strcmp(cmd, "ABORT") == 0) {
            abort();
        } else if (strcmp(cmd, "FLOOD") == 0) {
            for (;;) {
                reply("FLOOD 0123456789012345678901234567890123456789");
                printf("flood on the console too\n");
            }
        } else {
            reply("ERR command %s not found", cmd);
        }
    }
}
