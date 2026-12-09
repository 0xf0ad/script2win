# Espressif QEMU: what it actually does

Findings from Espressif's QEMU fork, tag `esp-develop-9.2.2-20260417` (commit
`40edccac41`, QEMU 9.2.2), the release ESP-IDF v6.1.1 pins. Upstream QEMU has
no `esp32c3` machine, so the fork is required. A newer tag,
`esp-develop-9.2.2-20261109`, has not been evaluated.

## What the ESP32-C3 machine has

| Peripheral | Modelled | Used by this project's tests |
|---|---|---|
| RV32IMC core, interrupt matrix | yes | yes |
| UART0, UART1 | yes; 128-byte FIFOs, no bit timing on TX | yes |
| SYSTIMER, timer groups, watchdogs | yes | yes |
| SPI flash, cache/MMU | yes; 2, 4, 8 or 16 MB images | yes (boot, NVS) |
| eFuse, system clock, RTC control | partly | for boot and reset |
| Hardware RNG | yes | yes; see problem 1 |
| SHA, AES, RSA, HMAC, DS, XTS-AES, GDMA | yes, in zero virtual time | no |
| TWAI (CAN) | yes, connected to nothing | no |
| GPIO, USB Serial/JTAG | stubs: reads give 0 | |
| I2C, I2S, general SPI, RMT, LEDC, ADC, Wi-Fi, Bluetooth | no | |

An unmodelled register reads 0 and ignores writes, so firmware that polls one
for a "done" bit spins until its budget runs out.

## Instruction counting

`-icount shift=N,align=off,sleep=off` makes every instruction advance virtual
time by exactly 2^N ns and stops execution exactly at the next virtual timer;
a CPU waiting in `wfi` jumps straight to that timer. This counts instructions,
**not** cycles: there are no stalls, cache misses or multi-cycle instructions.
`esp_cpu_get_cycle_count()` reads a nominal 160 MHz derived from virtual time,
so at shift 9 an instruction appears to take about 82 cycles.

## Why stock `-icount` is not enough

Four problems, each reproduced in this fork and fixed:

1. **The hardware RNG was seeded from the host clock**, so two runs with the
   same `-seed` read different values. It now uses `qemu_guest_getrandom`,
   which honours `-seed`.
2. **Guest time depended on when the host sent data.** An idle guest skips
   through virtual time while the host thinks: waiting 0.2 s or 1.3 s before
   the same command gave the guest 39 s or 254 s. The lockstep controller now
   freezes the guest between rounds.
3. **Idle time could be skipped before instructions were counted.** After a
   `wfi`, QEMU's main thread could skip to the next timer from a stale count.
   Under host load a few identical runs diverged, typically by 145
   instructions in a round. In strict mode only the CPU thread runs timers or
   skips idle time, between slices ([determinism.md](determinism.md)).
4. **`wfi` over-charged instructions.** It did not end the translation block,
   so the instructions after it were charged without running, then charged
   again after wake-up. An independent TCG plugin disagreed by 9 instructions
   after boot and 72 soon after; with the one-line fix they agree exactly.

Two smaller risks were found by reading and closed: a guest reset could let
the main thread skip time first (strict mode covers it), and a cache refill
could read flash while an asynchronous write was pending (it now waits).

The tag's `meson.build` also declares libslirp found when it is disabled, so
the build fails without it; a two-line patch fixes that and keeps user-mode
networking out of the binary.
