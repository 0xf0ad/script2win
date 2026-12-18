# A guide to the documents

script2win runs real ESP32-C3 firmware in a patched QEMU and lets it drive a
robot through a maze. Every robot gets the same instruction budget each
round, the same battery and the same prices. The first to reach the station
wins; robots arriving in the same round draw, and so do robots that never
arrive. This page sums up each document.

## Where to start

| To | Read |
|---|---|
| build everything and watch a match | [building](building.md), then [replay](replay.md#watching) |
| watch a match in 3D, live, or as a movie | [webots](webots.md) |
| write a robot | [firmware-sdk](firmware-sdk.md), [energy](energy.md), [abilities](abilities.md), and the rules in [simulator](simulator.md#rules) |
| run matches and tournaments | [building](building.md), [configuration](configuration.md), [replay](replay.md), [tournament](tournament.md) |
| tune the abilities | [abilities](abilities.md), [ability-analysis](ability-analysis.md), [configuration](configuration.md#keys) |
| understand or change the platform | [architecture](architecture.md), [qemu-research](qemu-research.md), [simulator](simulator.md), [determinism](determinism.md), [limitations](limitations.md) |

## The documents

### Running matches

* **[Building and testing](building.md).** Packages for Debian, Ubuntu,
  Fedora, Alpine and NixOS, then four commands from a fresh machine to five
  passing test suites. Also commands to try every tool, and how to check the
  bubblewrap sandbox.
* **[Configuration](configuration.md).** Every key of the TOML settings file,
  with its default and range. The defaults apply first, then the file, then
  the command line. Anything the reader does not understand is refused with
  its line number.
* **[Replays and the viewer](replay.md).** `--record` writes a replay,
  `s2w-replay --verify` plays it again and compares every line, and `--html`
  makes one page that plays it offline in a browser. Also the file format,
  and who wins.
* **[Tournaments](tournament.md).** `s2w-tournament` plays every pair on
  every seed twice, once from each start, and checks each match by playing it
  again. It ranks the robots (3 points a win, 1 a draw) and writes a
  leaderboard page. A stopped tournament resumes.
* **[Webots](webots.md).** Optional: `s2w-webots` turns a replay into a
  Webots world, to watch a match in 3D, follow it while it is played, or
  record it as a movie. Webots decides nothing.
* **[Finding an overused ability](ability-analysis.md).** `s2w-abilities`
  reads many replays and asks whether robots win clearly more often when they
  use an ability, each robot compared with itself. A second tournament with
  the ability switched off makes the fair test.

### Writing a robot

* **[Writing robot firmware](firmware-sdk.md).** A robot is an ESP-IDF
  project using the SDK, `robot.h`. The guide covers its calls, rounds as the
  firmware sees them (readings arrive the next round, sleeping is free),
  energy, the rules, the example robots and the UART1 protocol.
* **[Energy](energy.md).** A battery holds 100,000,000 units: an instruction
  costs 1, a set of readings 10,000, a cell 50,000 and a quarter turn 25,000.
  An empty battery shuts a robot down where it stands. The example robots use
  about 38,000 units a round and never run out.
* **[Abilities](abilities.md).** The speaker scrambles nearby robots'
  distance sensors, the jammer pulls their radar readings short, the hammer
  slows the robot in front, and the hacker asks where the nearest robot is.
  Their costs, verdicts and effects, and how a round's requests are settled
  together.
* **[The world simulator](simulator.md).** The maze, movement, robots
  meeting, sensors and noise, the native test agents, and `s2w-sim`, which
  runs them without the emulator.

### The platform

* **[Architecture](architecture.md).** Three layers, each usable without the
  one above it: the emulator, the world and the competition. A match step by
  step, the budget (a tick is one instruction slot; 100,000 ticks last
  51.2 ms), the lockstep protocol with QEMU, isolation and the code style.
* **[What Espressif QEMU does](qemu-research.md).** Which peripherals the
  ESP32-C3 machine models, and four bugs that made identical runs differ, each
  reproduced and fixed.
* **[Determinism](determinism.md).** The claim that the same inputs give the
  same match, the tests and stress runs behind it, and what they do not
  establish.
* **[Limitations](limitations.md).** What is known not to work, not modelled
  or not tested, by area. Read it before relying on a result.

## A match in short

1. Each robot gets its own emulator and boots ESP-IDF in 4,000,000 ticks
   (instruction slots). The world does not move yet.
2. Every round, each robot is sent its status, with any readings it asked for
   in the round before. Its firmware then runs for exactly one budget,
   100,000 ticks or 51.2 ms of the chip's time, and the host reads what it
   asked for: a movement, readings, an ability.
3. The world applies every robot's requests together, judged on the state at
   the start of the round, and charges each battery.
4. The match ends when no robot can still arrive, or after 2,000 rounds.

The robots of a round run at the same time, each in its own QEMU process.
The match comes out the same as when they run one after another, because
nothing passes between them during a round.

## The defaults at a glance

`configs/default.toml` is the reference; these are the numbers that come up
most.

| | Default | Details |
|---|---|---|
| Budget | 100,000 ticks a round, 51.2 ms of chip time | [architecture](architecture.md#the-budget) |
| Boot | 4,000,000 ticks; ESP-IDF uses about 2,000,000 | [architecture](architecture.md#a-match) |
| Round limit | 2,000 | [configuration](configuration.md#keys) |
| Maze | 15 × 15 cells of 200 mm, 10% loops | [configuration](configuration.md#keys) |
| Robots | 1 to 8, one per `--elf` | [simulator](simulator.md#the-maze) |
| Motion | 4 rounds a cell, 2 a quarter turn | [simulator](simulator.md#movement) |
| Sensors | distances to 2,000 mm, ±10 mm; radar everywhere, ±50 mm | [simulator](simulator.md#sensors) |
| Battery | 100,000,000 units | [energy](energy.md#units) |
| Prices | 1 an instruction, 10,000 a reading, 50,000 a cell, 25,000 a quarter turn | [energy](energy.md#units) |
| Abilities | all four on | [abilities](abilities.md#the-defaults) |

## Finding a topic

| Question | Where |
|---|---|
| How is a match played, step by step? | [architecture](architecture.md#a-match) |
| Why does a round last 51.2 ms? | [architecture](architecture.md#round-duration) |
| When does a robot get its readings and its results? | [firmware-sdk](firmware-sdk.md#rounds) |
| What happens when two robots want the same cell? | [simulator](simulator.md#robots-meeting) |
| What do the lines on UART1 look like? | [firmware-sdk](firmware-sdk.md#the-protocol) |
| What does each thing cost? | [energy](energy.md#rules), [abilities](abilities.md#costs) |
| In what order are a round's moves and abilities settled? | [abilities](abilities.md#simultaneous-actions) |
| How does the explorer find its way? | [simulator](simulator.md#native-test-agents) |
| What can every setting be set to? | [configuration](configuration.md#keys) |
| Who wins a match? | [replay](replay.md#who-wins) |
| What is in a replay file? | [replay](replay.md#the-file) |
| Can I watch a match while it is played? | [webots](webots.md#following-a-match-as-it-is-played) |
| How does a tournament rank robots? | [tournament](tournament.md#the-ranking) |
| Is an ability overused? | [ability-analysis](ability-analysis.md) |
| Why did QEMU have to be patched? | [qemu-research](qemu-research.md), [architecture](architecture.md#why-patch-qemu) |
| What has not been tested? | [determinism](determinism.md#what-this-does-not-establish), [limitations](limitations.md) |
