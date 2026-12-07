# Writing robot firmware

A robot is an ordinary ESP-IDF application for the ESP32-C3. It runs, unmodified,
in the emulator and drives its robot through a small SDK, `robot.h`, which
talks to the match host over UART1. You never deal with the emulator or the
world simulator directly.

## A first robot

The wall follower in `firmware/examples/wall_follower` is a complete robot in
about 50 lines. A project needs three things:

1. In the project's `CMakeLists.txt`, before `include(... project.cmake)`:

   ```cmake
   set(EXTRA_COMPONENT_DIRS "path/to/script2win/firmware/sdk")
   ```

2. In `main/CMakeLists.txt`: `PRIV_REQUIRES robot`.

3. An `sdkconfig.defaults` that keeps the console on UART0 only (copy the
   examples'). Use ESP-IDF's default single-app partition table.

Build it and run a match:

```bash
scripts/build-firmware.sh path/to/your/project
```

```bash
./build/competition/s2w-match --elf path/to/your/project/build/robot.elf --seed 7 --trace --console
```

`--trace` prints every line sent to the robot and every request it made;
`--console` prints its `printf` output. `--elf` once per robot races up to
eight robots in one maze, in slot order (the same file may be given twice).
`--config` takes a settings file ([configuration.md](configuration.md)).

## The API

```c
void        robot_init(void);                  /* waits for the match to start */
SensorData  robot_read_sensors(void);          /* sleeps one round, returns fresh readings */
void        robot_move(Movement movement);     /* returns at once */
void        robot_use_ability(Ability ability);/* returns at once */
HackReport  robot_get_hack_report(void);       /* the hacker's latest answer, at once */
RobotStatus robot_get_status(void);            /* returns at once */
void        robot_wait_round(void);            /* sleeps until the next round */
MatchInfo   robot_get_info(void);              /* maze size, cell size, timing, prices */
```

The header, `firmware/sdk/robot/include/robot.h`, documents every type.

| Type | Values |
|---|---|
| `Movement` | `MOVE_FORWARD`, `MOVE_BACKWARD`, `TURN_LEFT`, `TURN_RIGHT`, `STOP` |
| `SensorData` | `front_mm`, `right_mm`, `back_mm`, `left_mm` (relative to the heading), `radar_mm` |
| `RobotStatus` | `round`, `motion` (idle, moving, turning), `at_station`, `move_result`, `ability_result`, `battery`, `last_instructions` |
| `Ability` | `ABILITY_NONE`, `ABILITY_SPEAKER`, `ABILITY_JAMMER`, `ABILITY_HAMMER`, `ABILITY_HACKER` |
| `ActionResult` | `RESULT_NONE`, `OK`, `BUSY`, `BUMPED`, `BLOCKED`, `INVALID`, `PENDING`, `UNAVAILABLE`, `NO_ENERGY`, `COOLDOWN`, `MISSED`, `OUT_OF_RANGE` |
| `MatchInfo` | `cell_mm`, `maze_width`, `maze_height`, `move_rounds`, `turn_rounds`, `sensor_range_mm`, `ticks_per_round`, `battery_capacity`, `energy_per_instruction`, `energy_per_move`, `energy_per_turn`, `energy_per_reading`, `abilities[]` |
| `AbilityInfo` | `enabled`, `energy`, `instructions`, `cooldown_rounds`, `effect_rounds`, `range_mm`, `percent`, `self_percent` |
| `HackReport` | `round` (when it arrived; 0 none yet), `found`, `ahead`, `right` (cells, relative to this robot), `heading` (0–3, relative) |

The robot is never told its position or heading. It knows the maze's size, and
works out the rest from its own moves and readings.

## Rounds

A match is a boot phase followed by rounds. In round *k*:

1. At the start, the host sends the robot its status for round *k*, plus
   readings if it asked for them in round *k − 1*.
2. The firmware runs for exactly one budget: 100,000 instruction slots
   (*ticks*), which is 51.2 ms of the emulated chip's time.
3. At the end, the host reads what the firmware asked for, and the world
   applies every robot's movement and ability at once. Readings asked for in
   round *k* are taken after that, so they show where the robots are at the
   start of round *k + 1*.

Consequences:

* `robot_read_sensors()` asks in this round and returns at the start of the next.
  A loop that reads once per round and decides at once loses nothing: every
  decision is made on readings that are current.
* `robot_move()` returns at once. Its result is `RESULT_PENDING` until the next
  round's status arrives. Call it more than once in a round and the last call
  counts.
* A firmware that thinks for longer than one round misses rounds: its robot
  does nothing in them. When it reads again it gets the newest status.
* While the firmware waits inside the SDK, the CPU sleeps. Sleeping uses up
  ticks but executes no instructions, and costs no energy. Unused ticks are
  lost at the end of the round. Extra FreeRTOS tasks share the same budget, so
  they buy no extra time.
* `RobotStatus.last_instructions` says how many instructions the firmware
  executed in the previous round. That number, against `ticks_per_round`,
  shows how much of its budget it is using.
* An ability takes its `instructions` out of the next round's budget: after
  `ABILITY_SPEAKER` (10,000 by default) the firmware gets 90,000 ticks instead
  of 100,000. `ABILITY_HACKER` takes all 100,000 by default, so the firmware
  does not run in the next round at all: it carries on in the round after,
  where the verdict, the hacker's answer and that round's readings wait for
  it. `RobotStatus.round` then goes up by two.

`robot_init()` returns in round 1. Boot comes before that: 4,000,000 ticks for
ESP-IDF to start, of which it uses about 2,000,000. Anything the firmware does
before calling `robot_init()` also comes out of the boot budget. The maze is not
known until `robot_init()` returns.

### What the SDK costs

A loop that reads the sensors every round uses about 11,000 instructions per
round with nothing else to do, which at the default prices is also 11,000
units of energy. Most of that is ESP-IDF's UART driver and FreeRTOS's tick,
not the robot's logic. The explorer's mapping and route search add little on
top: about 11,500 per round in a 9 × 9 maze.

### Reboots

A panic, a watchdog reset or `esp_restart()` reboots the chip. The world keeps
going: the robot stands still for about 19 rounds while ESP-IDF boots again.
Then `robot_init()` reconnects and returns at the start of the next round. RAM
is lost; RTC memory (`RTC_NOINIT_ATTR`) and flash writes survive until the
match ends.

## Energy

The robot runs on a battery ([energy.md](energy.md) has the full rules and
how the prices were chosen). At the default prices, in units:

| What | Costs | When |
|---|---|---|
| an instruction | 1 | every one the firmware executes, boot included |
| a set of readings | 10,000 | when `robot_read_sensors()` gets them |
| one cell of travel | 50,000 | when the move starts |
| a quarter turn | 25,000 | when the turn starts |
| an ability | 205,000 to 1,100,000; the jammer 10,000, then 1,000,000 for each round it broadcasts in | when it is accepted ([abilities.md](abilities.md)) |
| sleeping, `robot_get_status()`, a refused move or ability | 0 | |

A full battery holds 100,000,000. `RobotStatus.battery` is what is left at the
start of the round, after paying for any readings delivered with it;
`MatchInfo` gives the capacity and the prices of the match being played. A
`battery` of −1 means the match has no battery limit.

When the battery is empty the robot shuts down: its firmware stops, a move
already under way finishes, and the robot stays where it is for the rest of
the match, in the other robot's way. Requests sent in the round the battery
runs out are refused.

At these prices the example robots arrive with about a third of the battery or more
to spare, while a firmware that never sleeps runs out in round 981. Ways to
spend less:

* Sleep instead of spinning: wait in `robot_read_sensors()` or
  `robot_wait_round()`.
* Read the sensors only when the answer can change a decision. While a move
  is under way (`motion` is not idle) the robot cannot act on them anyway.
* Avoid moves and turns that do not lead anywhere new.
* Keep the boot lean: everything before `robot_init()` is charged too.

## Sensors and movement

The maze is a grid of `cell_mm` (200 mm) cells, and the robot sits in the middle
of one.

* **Distance sensors** measure to the nearest wall, or to the near side of
  another robot's cell. A wall right next to the robot reads half a cell; the
  next one along reads at least one and a half cells. Each reading is off by up
  to ±10 mm, so "below one cell" means "wall here". Beyond `sensor_range_mm`
  a sensor returns `SENSOR_NO_READING`.
* **Radar** gives the straight-line distance to the broadcast station, ±50 mm,
  ignoring walls.
* **Moving** one cell takes `move_rounds` rounds (4) and a quarter turn takes
  `turn_rounds` rounds (2). A move into a wall is refused with
  `RESULT_BUMPED`, and one into another robot with `RESULT_BLOCKED`. A request
  made while still moving gets `RESULT_BUSY`.
* The robot has finished when it reaches the station cell. It is not run again.

## Abilities

`robot_use_ability()` uses one of four sabotage abilities this round:
`ABILITY_SPEAKER` scrambles nearby robots' distance sensors,
`ABILITY_JAMMER` misleads their radar, `ABILITY_HAMMER` slows down a robot in
the cell in front, and `ABILITY_HACKER` asks the station where the nearest
other robot is. [abilities.md](abilities.md) has the rules, the verdicts and the defaults;
`MatchInfo.abilities[]` has the settings of the match being played.

* The verdict comes at the start of the next round, in
  `RobotStatus.ability_result`, like a move's. The last call in a round counts.
* A robot can move and use an ability in the same round, but not start a move
  while swinging the hammer: the move gets `RESULT_BUSY`.
* The hacker's answer comes with its verdict. `robot_get_hack_report()`
  returns it (its `round` is the round it arrived in) until the next one.
* The robot is not told when it is hit: its readings go wrong, or its motions
  take longer.

The saboteur example uses all four.

The full rules, including what happens when robots want the same cell, are
in [simulator.md](simulator.md).

## Rules for firmware

* UART1 (pins 4 and 5) belongs to the SDK. Use UART0, the normal console, for
  your own output. Each round keeps at most 16 KB of console output and drops
  the rest. Replays keep the first 2048 bytes of it per round
  ([replay.md](replay.md)), so in a tournament anyone who watches the match
  reads what your robot prints.
* Call the SDK from one task.
* Only the CPU, memory, timers, UARTs and flash are usable. Wi-Fi, Bluetooth and
  most other peripherals are not emulated; see [qemu-research.md](qemu-research.md).
* Each robot's hardware random number generator (`esp_random()`) has its own
  seed, fixed by the match seed and the robot's slot. Identical firmware in
  both slots therefore makes different random choices, which helps two copies
  of one robot avoid mirroring each other. The same match always repeats
  exactly.

## The examples

| Project | What it shows |
|---|---|
| `firmware/examples/wall_follower` | The smallest useful robot. Always arrives in a maze without loops; may circle forever in one with loops. |
| `firmware/examples/explorer` | Maps the maze and heads for the nearest unexplored cell; arrives in any maze. It is the C version of the simulator's native explorer and makes the same moves. Its map fits mazes up to about 60 × 60 cells; at 80 × 80 it runs out of memory and says so. The exploring is in the `maze_explorer` component (`firmware/examples/components`), which other robots can reuse. |
| `firmware/examples/saboteur` | The explorer, steered by the radar toward the station, using all four abilities: it hacks every 100 rounds, then uses the speaker or the jammer if the nearest robot is near, and the hammer when a robot blocks the way. Keeps a quarter of its battery for driving. |
| `firmware/tests/sdk_check` | Test firmware: exercises each SDK call and reboots itself. |
| `firmware/tests/ability_check` | Test firmware: uses every ability in a fixed order and prints what it reads, for two robots set face to face. |
| `firmware/tests/hog` | Test firmware: spins on three tasks forever, to run its battery down. |

## The protocol

The SDK hides this. It is described here for anyone writing their own link
code, or reading a `--trace`.

Plain ASCII lines ending in `\n` (a `\r` before it is ignored), numbers in
decimal.

From the firmware, at most 63 characters per line:

| Line | Meaning |
|---|---|
| `HELLO <version>` | The SDK started. The host answers with an `I` line and forgets earlier requests. |
| `MOVE <movement> <seq>` | Movement 0–4 (as `Movement`), seq 0–65535. The last `MOVE` in a round counts. |
| `SENSE` | Send readings at the start of the next round. |
| `ABILITY <ability> <seq>` | Ability 0–4 (as `Ability`). The last `ABILITY` in a round counts. |

A request counts in the round in which its newline arrives. The host ignores
anything else (unknown, malformed or too long), counts it, and carries on.
Requests written during the boot phase are ignored, except `HELLO` and `SENSE`.

From the host, at the start of a round:

```
I <version> <cell_mm> <width> <height> <move_rounds> <turn_rounds> <range_mm> <ticks> <battery> <per_instruction> <per_move> <per_turn> <per_reading>
A <ability> <enabled> <energy> <instructions> <cooldown> <effect_rounds> <range_mm> <percent> <self_percent>
H <found> <ahead> <right> <heading>
R <round> <motion> <at_station> <battery> <instructions> <move_seq> <move_result> <ability_seq> <ability_result> [<front> <right> <back> <left> <radar>]
```

* The `I` line comes only in the round after a `HELLO`. Its `<battery>` is the
  capacity, 0 for no limit.
* Four `A` lines follow the `I` line, one per ability (1 to 4), as in
  `AbilityInfo`; `<enabled>` is 0 or 1.
* An `H` line comes in the round after an accepted `ABILITY_HACKER`, as in
  `HackReport`; `<found>` is 0 or 1.
* The `R` line comes every round, and is the last line.
* The `R` line carries readings only in the round after a `SENSE`.
* `battery` is the charge left at the start of the round, after paying for
  those readings; −1 for no limit. `instructions` is how many the firmware
  executed in the previous round, 0 in round 1.
* `move_seq` and `move_result` are the last `MOVE` the host has judged since the
  `HELLO`, repeated every round until the next one: 0 0 if none.
* The same goes for abilities.
* Results use the `ActionResult` numbers. `RESULT_PENDING` (6) never appears
  on the wire.

The protocol version is 3; version 2 (Milestone 4) had no `A` or `H` lines,
and version 1 (Milestone 3) no energy fields either. The
SDK ignores an `I` line of another version, and `s2w-match` warns about a robot
whose `HELLO` gives another version: rebuild it against `firmware/sdk`. Numbers fit in 31 bits; `ahead` and `right` may be negative.
