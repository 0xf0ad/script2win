# script2win

A local robot competition platform in which real ESP32-C3 firmware drives robots
through a maze under a fixed instruction budget.

* **Emulation:** an ESP-IDF firmware boots in a patched build of Espressif's
  QEMU, exchanges bytes with a host process over UART1, and is stopped after
  exactly the number of instruction slots it was granted.
* **World:** a seeded random maze with the broadcast station in a random cell
  and one start per robot, all equally far from it, robots that move cell by
  cell and cannot pass walls or each other, distance sensors and a radar.
  Native test agents solve it; `s2w-sim` shows it.
* **Matches:** real firmware drives a robot through the maze. Participants write
  ordinary ESP-IDF code against a small SDK (`robot.h`); `s2w-match` plays a
  match. Two of the three example robots, a wall follower and a maze-mapping
  explorer, reach the station taking exactly the same path as the native
  agents they were ported from; the third, the saboteur, is described below.
* **Energy and up to eight robots:** every robot has a battery that pays for
  its instructions, readings, moves and turns, and shuts down when it is
  empty. Two to eight firmware race in the same maze under the same budget,
  battery and prices, their emulators running at the same time, each from its
  own start at the same distance from the station. Running them at once or one
  after the other gives the same match, round for round, and a robot's match
  does not depend on how much its opponents compute. A TOML file sets the
  rules.
* **Abilities:** a robot can use a speaker (scrambles nearby robots' distance
  sensors), a jammer (misleads their radar), a hammer (slows down a robot in
  front) or a hacker (asks the station where the nearest other robot is).
  Each costs energy and instructions and has a cooldown; the world checks
  every request and resolves all robots' requests of a round together. The saboteur example
  uses all four.
* **Replays and tournaments:** a match can be recorded to a replay file, played
  again in the emulator to check it line by line, and watched in a browser: the
  maze, the robots and what their abilities did, their batteries, readings and
  console output, round by round. `s2w-tournament` plays every pair of robots
  on several mazes in both starting slots, checks every match by playing it
  twice, ranks the robots and writes a leaderboard page linking to every
  replay. Played again, or stopped and resumed, it writes the same files.
  `s2w-abilities` reads many replays and reports whether robots win clearly
  more often when they use an ability
  ([docs/ability-analysis.md](docs/ability-analysis.md)).
* **Webots (optional):** `s2w-webots` turns a replay into a world for the
  Webots robot simulator, where a supervisor plays the match in 3D as the
  viewer draws it, follows a match while it is still being played, or records
  it as a movie or an HTML5 animation. Webots only shows the match; it decides
  nothing ([docs/webots.md](docs/webots.md)).

## Layout

```
emulator/qemu/     build script, new QEMU files, patches
emulator/runner/   C-style C++ library and the s2w-emu tool
simulator/         the world: mazes, robots, sensors, energy, test agents, s2w-sim
competition/       matches: firmware in the emulator drives the world; settings, replays,
                   tournaments; s2w-match, s2w-replay, s2w-tournament, s2w-abilities,
                   s2w-webots
viewer/            the match viewer and leaderboard page (one HTML file, built into the tools)
webots/            the Webots director, robot and station models, run-webots.sh (optional)
configs/           match settings (default.toml)
firmware/sdk/      the participant SDK (ESP-IDF component "robot")
firmware/examples/ example robots, and the probe firmware used by the tests
firmware/tests/    firmware for the tests: SDK and ability checks, a budget hog
tests/             simulator, emulator, match, replay and Webots tests, instruction-count
                   plugin, stress tools
docs/              research, design, determinism, limitations, building
```

## Start here

* [A guide to the documents](docs/README.md): what each covers and where to start
* [Building and testing](docs/building.md), with packages for each distribution
* [What Espressif QEMU does and does not do](docs/qemu-research.md)
* [Architecture and the budget model](docs/architecture.md)
* [The world simulator: API and rules](docs/simulator.md)
* [Writing robot firmware: the SDK and the protocol](docs/firmware-sdk.md)
* [Energy: the battery, the prices and their calibration](docs/energy.md)
* [Abilities: the rules, simultaneous use and the defaults](docs/abilities.md)
* [Configuration: the settings file](docs/configuration.md)
* [Replays and the viewer](docs/replay.md)
* [Watching a match in 3D with Webots](docs/webots.md)
* [Tournaments and the leaderboard](docs/tournament.md)
* [Finding an overused ability with s2w-abilities](docs/ability-analysis.md)
* [Determinism: what was tested](docs/determinism.md)
* [Limitations](docs/limitations.md)
