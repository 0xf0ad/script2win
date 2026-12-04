# script2win

A local robot competition platform in which real ESP32-C3 firmware drives robots
through a maze under a fixed instruction budget.

## Status

| Milestone | State |
|---|---|
| 1. ESP32-C3 emulation, UART link, instruction budget | done |
| 2. World simulator | done |
| 3. Firmware integration and participant SDK | done |
| 4. Resource accounting and two-robot rounds | not started |
| 5. PvP abilities | not started |
| 6. Visualization, replay, leaderboard | not started |

What works:

* **Emulation:** an ESP-IDF firmware boots in a patched build of Espressif's
  QEMU, exchanges bytes with a host process over UART1, and is stopped after
  exactly the number of instruction slots it was granted.
* **World:** a seeded random maze with the broadcast station in a random cell
  and two starts equally far from it, robots that move cell by cell and cannot
  pass walls or each other, distance sensors and a radar. Native test agents
  solve it; `s2w-sim` shows it.
* **Matches:** real firmware drives a robot through the maze. Participants write
  ordinary ESP-IDF code against a small SDK (`robot.h`); `s2w-match` plays a
  match. Two example robots, a wall follower and a maze-mapping explorer, reach
  the station, taking exactly the same path as the native agents they were
  ported from.

Not yet: energy and battery, abilities, recording and replay, a viewer.

## Layout

```
emulator/qemu/     build script, new QEMU files, patches
emulator/runner/   C-style C++ library and the s2w-emu tool
simulator/         the world: mazes, robots, sensors, test agents, s2w-sim
competition/       matches: firmware in the emulator drives the world; s2w-match
firmware/sdk/      the participant SDK (ESP-IDF component "robot")
firmware/examples/ example robots, and the probe firmware used by the tests
firmware/tests/    firmware that exercises the SDK for the tests
tests/             simulator, emulator and match tests, instruction-count plugin, stress tool
docs/              research, design, determinism, limitations, building
```

## Start here

* [Building and testing](docs/building.md), with packages for each distribution
* [What Espressif QEMU does and does not do](docs/qemu-research.md)
* [Architecture and the budget model](docs/architecture.md)
* [The world simulator: API and rules](docs/simulator.md)
* [Writing robot firmware: the SDK and the protocol](docs/firmware-sdk.md)
* [Determinism: what was tested](docs/determinism.md)
* [Limitations](docs/limitations.md)
