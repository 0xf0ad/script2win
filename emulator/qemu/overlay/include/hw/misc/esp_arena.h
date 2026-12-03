/*
 * script2win lockstep controller for the ESP32-C3 machine. Used by
 * hw/riscv/esp32c3.c when started with -M esp32c3,arena-fd=N.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_MISC_ESP_ARENA_H
#define HW_MISC_ESP_ARENA_H

#include "chardev/char.h"

#define ESP_ARENA_UART_COUNT 2

/* In-process backend for UART `index`; replaces the -serial chardev. */
Chardev *esp_arena_uart_chardev(int index);

/* Arm the first stop. `fd` is the control socket inherited from the runner. */
void esp_arena_start(int fd);

#endif
