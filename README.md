# script2win

A local robot competition platform in which real ESP32-C3 firmware drives
robots through a maze under a fixed instruction budget.

* **Emulation:** ESP-IDF firmware boots in a patched build of Espressif's
  QEMU, exchanges bytes with the host over UART1, and is stopped after
  exactly the number of instruction slots it was granted.
* **World:** a seeded random maze with a station in a random cell and one
  start per robot, all equally far from it. Robots move cell by cell, cannot
  pass walls or each other, and have distance sensors and a radar.
* **Matches:** participants write ordinary ESP-IDF code against a small SDK
  (`robot.h`). One to eight robots race in one maze under the same budget,
  battery and prices. Their emulators run at once, and running them in turn
  gives the same match, round for round. A TOML file sets the rules.
* **Abilities:** a speaker, a jammer, a hammer and a hacker let robots hinder
  or find each other, each for energy, instructions and a cooldown.
* **Replays and tournaments:** a match can be recorded, played again to check
  it line by line, and watched in a browser. `s2w-tournament` plays every
  pair of robots, checks every match and writes a leaderboard.
  `s2w-abilities` reports whether robots win clearly more often when they use
  an ability.
* **Webots (optional):** `s2w-webots` shows a replay in 3D in the Webots robot
  simulator, while it is played or as a movie. Webots decides nothing.

There are three example robots. A wall follower and a maze-mapping explorer
take exactly the paths of the simulator's native agents they were ported
from. A saboteur uses all four abilities.

## Layout

```
emulator/qemu/     build script, new QEMU files, patches
emulator/runner/   C-style C++ library and the s2w-emu tool
simulator/         the world: mazes, robots, sensors, energy, test agents, s2w-sim
competition/       matches: firmware in the emulator drives the world; settings, replays,
                   tournaments; s2w-match, s2w-replay, s2w-tournament, s2w-abilities,
                   s2w-webots
viewer/            the match viewer and leaderboard page (one HTML file, built into the tools)
tsawer/            background pictures for the viewer's pages (optional)
webots/            the Webots director, robot and station models, run-webots.sh (optional)
configs/           match settings (default.toml)
firmware/sdk/      the participant SDK (ESP-IDF component "robot")
firmware/examples/ example robots, and the probe firmware used by the tests
firmware/tests/    firmware for the tests: SDK and ability checks, a budget hog
tests/             simulator, emulator, match, replay and Webots tests, instruction-count
                   plugin, stress tools
docs/              research, design, determinism, limitations, building
```

## Documents

[A guide to the documents](docs/README.md) sums up each one and says where to
start. Most people want [Building and testing](docs/building.md), then
[Writing robot firmware](docs/firmware-sdk.md). Read
[Limitations](docs/limitations.md) before relying on a result.
