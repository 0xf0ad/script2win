# script2win

A local robot competition platform in which real ESP32-C3 firmware drives robots
through a maze under a fixed instruction budget.

## Status

| Milestone | State |
|---|---|
| 1. ESP32-C3 emulation, UART link, instruction budget | done |
| 2. World simulator | not started |
| 3. Firmware integration and participant SDK | not started |
| 4. Resource accounting and two-robot rounds | not started |
| 5. PvP abilities | not started |
| 6. Visualization, replay, leaderboard | not started |

There is no maze or robot yet. What works is the foundation: an ESP-IDF firmware
boots in a patched build of Espressif's QEMU, exchanges bytes with a host process
over UART1, and is stopped after exactly the number of instruction slots it was
granted.

## Layout

```
emulator/qemu/     build script, new QEMU files, patches
emulator/runner/   C-style C++ library and the s2w-emu tool
firmware/examples/ ESP-IDF probe firmware used by the tests
tests/             integration tests, instruction-count plugin, stress tool
docs/              research, design, determinism, limitations, building
```

## Start here

* [Building and testing](docs/building.md), with packages for each distribution
* [What Espressif QEMU does and does not do](docs/qemu-research.md)
* [Architecture and the budget model](docs/architecture.md)
* [Determinism: what was tested](docs/determinism.md)
* [Limitations](docs/limitations.md)
