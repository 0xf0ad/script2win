# Espressif QEMU: what it actually does

Findings from reading and running Espressif's fork, tag
`esp-develop-9.2.2-20260417` (commit `40edccac41`, QEMU 9.2.2). This is the
release ESP-IDF v6.1.1 pins. A newer tag, `esp-develop-9.2.2-20261109`, exists
and has not been evaluated.

Upstream QEMU (11.1.2 on the development machine) has no `esp32c3` machine, so
the fork is required.

## ESP32-C3 peripheral coverage

Based on what `hw/riscv/esp32c3.c` instantiates. Only the rows marked
"exercised" are covered by this project's tests.

| Peripheral | Model | Notes |
|---|---|---|
| RV32IMC core, interrupt matrix | yes | exercised |
| UART0, UART1 | yes | exercised; 128-byte FIFOs, no bit-level timing on TX |
| SYSTIMER, timer groups, watchdogs | yes | exercised (FreeRTOS tick, `esp_timer`, interrupt watchdog) |
| SPI flash (SPI1), cache/MMU | yes | exercised (boot, NVS); 2, 4, 8 or 16 MB images only |
| eFuse, system clock, RTC control | partial | exercised for boot and software reset |
| Hardware RNG | yes | exercised; see the bug below |
| SHA, AES, RSA, HMAC, DS, XTS-AES, GDMA | yes | not tested; complete in zero virtual time |
| TWAI (CAN) | yes | not tested, not connected to anything |
| GPIO | stub | only the strapping register; writes are ignored, reads give 0 |
| USB Serial/JTAG | stub | reads give 0 |
| I2C, I2S, general SPI, RMT, LEDC/PWM, ADC | absent | not instantiated |
| Wi-Fi, Bluetooth | absent | |
| "virtual framebuffer", OpenCores Ethernet | QEMU-only extras | Ethernet is not created in lockstep mode |

An access to an unmodelled register does not fault: it reads as 0 and writes are
dropped. Firmware that polls such a peripheral for a "done" bit will spin until
its budget runs out.

## Instruction accounting

`-icount shift=N,align=off,sleep=off` makes every executed instruction advance
virtual time by exactly 2^N ns, and QEMU cuts translation blocks so that execution
stops precisely at the next virtual timer. With `sleep=off`, a CPU waiting in
`wfi` jumps straight to the next timer.

This is instruction counting, **not** cycle counting. There is no model of
pipeline stalls, flash cache misses or multi-cycle instructions.

`esp_cpu_get_cycle_count()` on this machine reads a counter derived from virtual
time at a nominal 160 MHz (6.25 ns per cycle). At shift 9 one instruction
therefore appears to take about 82 "cycles".

## Why stock `-icount` is not enough

Every item below was found in this fork. "Reproduced" means observed in a run;
"by reading" means the code allows it but no failure was provoked.

### 1. The hardware RNG is seeded from the host clock (reproduced)

`SYSCON_RND_DATA_REG`, which `esp_random()` reads, returned `rand()` after
`srand(time(NULL))`. Two runs with the same `-seed 1` returned different values.
Fixed: it now uses `qemu_guest_getrandom`, which honours `-seed`.

### 2. Guest time depends on when the host sends data (reproduced)

With a normal chardev, an idle guest keeps skipping forward through virtual time
while the host is thinking. Waiting 0.2 s versus 1.3 s before sending the same
command changed the guest's `esp_timer_get_time()` from 39 s to 254 s.
Fixed by the lockstep controller: the guest is frozen between rounds.

### 3. Idle time can be skipped before instructions are counted (reproduced)

QEMU's main thread may notice the CPU is halted after `wfi` but before the CPU
thread has added the just-executed instructions to the counter. It then skips to
"the next timer" from a stale time, and virtual time overshoots. Under host load
a small fraction of otherwise identical runs diverged, typically by 145
instructions in one round. Fixed: in strict mode only the CPU thread runs virtual
timers or skips idle time, between execution slices. Measurements are in
[determinism.md](determinism.md).

### 4. `wfi` over-charges instructions (reproduced)

`trans_wfi` did not end the translation block, so `icount` charged for the
instructions following `wfi` that never ran, and charged them again after
wake-up. An independent TCG plugin disagreed with `icount` by 9 instructions
after boot and 72 shortly afterwards. With the one-line fix the two agree exactly.

### 5. Smaller risks (by reading)

* A guest-requested reset stops the CPU, and the main thread could skip virtual
  time before performing the reset. Strict mode (item 3) covers this.
* Flash writes are asynchronous while cache refills read the same file
  synchronously. The refill now waits for pending writes.

## Build problem

`meson.build` in this tag declares libslirp "found" even when it is disabled, so
the build fails without the library. A two-line patch fixes it and keeps
user-mode networking out of the binary.
