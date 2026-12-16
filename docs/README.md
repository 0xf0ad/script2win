# A guide to the documents

script2win runs real ESP32-C3 firmware in a patched QEMU and lets it drive a
robot through a maze. Every robot gets the same instruction budget each round,
the same battery and the same prices, and the first to reach the station wins.
The fourteen documents here explain how that works, how to write a robot, how
to run and watch matches and tournaments, and how far the results can be
trusted. This page says what each one covers and where to start.

## Where to start

| To | Read |
|---|---|
| build everything and watch a match | [building](building.md), then [replay](replay.md#watching) |
| watch a match in 3D, live, or as a movie | [webots](webots.md) |
| write a robot | [firmware-sdk](firmware-sdk.md), [energy](energy.md), [abilities](abilities.md), and the rules in [simulator](simulator.md#rules) |
| run matches and tournaments | [building](building.md), [configuration](configuration.md), [replay](replay.md), [tournament](tournament.md) |
| tune the abilities | [abilities](abilities.md), [ability-analysis](ability-analysis.md), [configuration](configuration.md#keys) |
| understand or change the platform | [architecture](architecture.md), [qemu-research](qemu-research.md), [simulator](simulator.md), [determinism](determinism.md), [limitations](limitations.md) |

## How the pieces fit

The code has three layers, each usable without the one above it, and the
documents follow them.

| Layer | Code | What it does | Documents |
|---|---|---|---|
| Emulator | `emulator/` | runs one firmware for an exact number of instructions and carries the bytes of its UART1; knows nothing about mazes | [qemu-research](qemu-research.md), [architecture](architecture.md) |
| World | `simulator/` | the maze, the robots, their sensors, batteries and abilities, and the rules; knows nothing about QEMU | [simulator](simulator.md), [energy](energy.md), [abilities](abilities.md) |
| Competition | `competition/`, `viewer/`, `webots/` | joins the two: plays matches, reads the settings, records and checks replays, runs tournaments, shows matches in a browser or in Webots | [configuration](configuration.md), [replay](replay.md), [tournament](tournament.md), [webots](webots.md) |

Robot firmware sees none of this, only the SDK, `robot.h`
([firmware-sdk](firmware-sdk.md)).

### A match in short

1. Each robot gets its own emulator and boots ESP-IDF in 4,000,000 ticks
   (instruction slots). The world does not move yet.
2. Every round, each robot is sent its status, with the readings it asked for
   in the round before. Its firmware then runs for exactly one budget, 100,000
   ticks or 51.2 ms of the chip's time, and the host reads what it asked for:
   a movement, readings, an ability.
3. The world applies every robot's requests together, judging them all on the
   state at the start of the round, and charges each battery.
4. The match ends when no robot can still arrive, or after 2,000 rounds. The
   first robot to reach the station wins; if none does, it is a draw.

The robots of a round run at the same time, each in its own QEMU process. The
match comes out the same as when they run one after another, because nothing
passes between them during a round.

## The documents

### [Building and testing](building.md)

How to get from a fresh Linux machine to a passing test suite.

* The packages for Debian and Ubuntu, Fedora, Alpine and NixOS, the minimum
  versions, and where ESP-IDF 6 comes from.
* Four commands: build the patched QEMU, build the firmware, build the host
  tools, run the tests. The tests come in four suites (simulator, emulator,
  matches, replays); a test whose firmware is not built is skipped.
* Commands to try each tool: a match, a match recorded then checked and
  watched, a tournament, the native simulator, the stress tools.
* The bubblewrap sandbox: how to check that it works, and what happens where
  it does not.

### [What Espressif QEMU does and does not do](qemu-research.md)

What was found in Espressif's QEMU fork before building on it.

* Which ESP32-C3 peripherals are modelled. The CPU, UARTs, timers, flash and
  random number generator are, and the tests use them; GPIO is a stub; I2C,
  SPI, ADC, Wi-Fi and Bluetooth are absent. An unmodelled register reads 0.
* `-icount` counts instructions, not cycles.
* Four bugs that made identical runs differ or miscount, each reproduced and
  fixed: the random number generator seeded from the host clock, guest time
  that depended on when the host sent data, idle time skipped before the
  instructions were counted, and `wfi` charging for instructions that never
  ran.

### [Architecture and the budget model](architecture.md)

How the three layers fit, and what a tick of budget means.

* A match step by step, and why running every robot's emulator at once
  cannot change the result.
* The budget: a tick is one instruction slot of 2^shift ns, so 100,000 ticks
  last 51.2 ms. A busy CPU executes one instruction per tick; an idle one lets
  ticks pass, and unused ticks are lost.
* The lockstep protocol between the host and the patched QEMU: grant some
  ticks and some UART bytes, get back a report.
* Reboots and power cycles, errors (a failed emulator voids the match),
  firmware images, the sandbox, and why QEMU was patched rather than timed
  from outside.
* The host code style: C-style C++11.

### [The world simulator](simulator.md)

The maze and its rules, independent of QEMU.

* The C API and a complete controller loop. A controller sees four distances,
  the radar, its motion, its last result and its battery, never its position.
* The maze: a random perfect maze with some walls knocked down to make loops,
  the station in a random cell, and one to eight starts at the same
  shortest-path distance from it.
* Movement (4 rounds a cell, 2 a quarter turn), robots meeting (no two in one
  cell, contested cells take turns, any number fit in the station), and the
  sensors and their noise.
* How determinism is kept: integer arithmetic driven by the seed, nothing
  else.
* The two native agents, a wall follower and an explorer: how the explorer
  deals with robots in its way, and how often each arrives.
* `s2w-sim`, which runs them without the emulator.

### [Writing robot firmware](firmware-sdk.md)

The participant's guide: what a robot is and how it talks to the match.

* A first robot: three things to set in an ESP-IDF project, then a match with
  `--trace --console`.
* The SDK calls (`robot_init`, `robot_read_sensors`, `robot_move`,
  `robot_use_ability`, ...) and their types.
* Rounds as the firmware sees them: readings asked for in one round arrive at
  the start of the next, thinking past the end of a round misses rounds,
  sleeping is free, and an ability takes instructions from the next round.
* What the SDK itself costs (about 11,000 instructions a round), reboots, the
  energy prices and how to spend less.
* The rules: UART1 belongs to the SDK, console output ends up in replays that
  anyone can read, and only the CPU, memory, timers, UARTs and flash work.
* The example robots, and the text protocol on UART1 for anyone writing their
  own link code.

### [Energy](energy.md)

The battery: what costs what, and why those prices.

* Everything is counted in whole units. A full battery holds 100,000,000; an
  instruction costs 1, a set of readings 10,000, a cell of travel 50,000 and a
  quarter turn 25,000.
* When each is charged (boot included; sleeping and refused moves are free),
  and what an empty battery does: the robot shuts down and stays in the maze
  as an obstacle.
* The calibration. The example robots, measured in 24 mazes, spend about
  38,000 units a round, roughly a third each on thinking, moving and sensing,
  and never run out. A firmware that never sleeps runs out in round 981.

### [Abilities](abilities.md)

The four ways to hinder or find another robot.

* The speaker scrambles nearby robots' distance sensors, the jammer pulls
  their radar readings short, the hammer slows down the robot in front, and
  the hacker asks the station where the nearest other robot is. Each costs
  energy and instructions and has a cooldown.
* The verdicts, in the order they are checked. A refused request costs
  nothing.
* What each does round by round, with the jammer's formula.
* How the requests of a round are resolved together, so that two robots
  hammering each other both hit.
* The saboteur against the explorer on five mazes, and what the default
  prices amount to.
* Whether an ability is overused, in short, with a pointer to
  [ability-analysis](ability-analysis.md).

### [Configuration](configuration.md)

The TOML settings file that `s2w-match` reads.

* Every key with its default and range: the seed and budgets, the maze, the
  robot, the sensors, energy, and each ability. `configs/default.toml` holds
  them all.
* The file overrides the defaults, the command line overrides the file, and
  `--print-config` shows the result.
* Why a round's length cannot be set on its own, and which part of TOML is
  accepted. Anything else is refused with the line number and the reason.

### [Replays and the viewer](replay.md)

Recording a match, checking it, and watching it.

* `--record` writes a replay. `s2w-replay --verify` plays it again in the
  emulator and compares every line, byte for byte. `--html` makes one page
  that plays it in a browser, offline.
* What the viewer shows: the maze, the abilities at work, the readings, a
  panel per robot, events, a timeline, battery and instruction charts, and
  console output.
* The file format, line by line.
* Who wins a match: the first to the station; if nobody arrives, it is a
  draw.

### [Watching a match in 3D with Webots](webots.md)

An optional way to watch: the match in the Webots robot simulator, which
only shows it.

* Setting Webots up, and `s2w-webots`, which turns a replay into a Webots
  world whose director plays it, with the viewer's marks for abilities and
  readings, labels and keys.
* Following a match while `s2w-match` is still playing it, and recording a
  match as an MP4 movie or an HTML5 animation.
* How the director checks itself, and how it works.

### [Tournaments and the leaderboard](tournament.md)

Round robins with `s2w-tournament`.

* The robots file and the options.
* The schedule: every pair on every seed twice, once from each start.
* The ranking: 3 points a win and 1 a draw, then arrivals, mean arrival
  round, mean energy used and name.
* What it writes, including a leaderboard page that links to every replay.
* Every match is played twice to check it, and one that differs is void. A
  stopped tournament resumes and ends with the same files as one played in
  one go.

### [Finding an overused ability](ability-analysis.md)

How to use `s2w-abilities`, which reads many replays and asks of each ability
whether robots win clearly more often in the matches in which they use it.

* What it reads: replays and tournament folders, each match once, finished
  matches only.
* The report's three tables, column by column, and the verdicts.
* The fair test: a second tournament with the ability switched off, read
  with the first. Done for the jammer: no ability is overused, and the
  jammer costs the saboteur more than it gains.
* The margin, what to do when it cannot tell, and what a result does not
  show: each robot is compared with itself, which shows an association,
  not a cause.

### [Determinism: what was tested](determinism.md)

The claim that the same inputs give the same match, and the evidence for it.

* The claim, and that it is an observation on one machine, not a proof.
* The tests that check it, one row each.
* The race that only appeared when the tests ran in parallel: 25 of 800 stress
  runs differed before the fix, 0 of 1,200 after.
* Whole matches played many times at once, from two robots to crowds of
  eight: none differed.
* What this does not establish, and how tournaments catch a divergence if one
  ever appears.

### [Limitations](limitations.md)

What is known not to work, not modelled, or not tested, by area: fidelity,
determinism, security, operation, matches and the SDK, energy, abilities,
replays and tournaments, Webots, and the world. For example, instructions are counted
rather than cycles, QEMU is not a hardened security boundary, a replay does not
record the QEMU build it was played with, and tournaments play two-robot
matches only. Read it before relying on a result.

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
