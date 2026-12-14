# Writing robot firmware

A robot is an ordinary ESP-IDF application for the ESP32-C3. It runs,
unmodified, in the emulator and drives its robot through a small SDK,
`robot.h`, which talks to the match host over UART1. You never deal with the
emulator or the world simulator directly.

## A first robot

The wall follower, `firmware/examples/wall_follower`, is a complete robot in
about 50 lines. A project needs three things:

1. In its `CMakeLists.txt`, before `include(... project.cmake)`:
   `set(EXTRA_COMPONENT_DIRS "path/to/script2win/firmware/sdk")`.
2. In `main/CMakeLists.txt`: `PRIV_REQUIRES robot`.
3. An `sdkconfig.defaults` that keeps the console on UART0 only (copy the
   examples'), and ESP-IDF's default single-app partition table.

Build it and run a match:

```bash
scripts/build-firmware.sh path/to/your/project
```

```bash
./build/competition/s2w-match --elf path/to/your/project/build/robot.elf --seed 7 --trace --console
```

`--trace` prints every line sent to the robot and every request it made;
`--console` prints its `printf` output. Give `--elf` once per robot to race up
to eight in one maze, in slot order (the same file may be given twice).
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

`firmware/sdk/robot/include/robot.h` documents every type. The robot is never
told its position or heading: it knows the maze's size and works out the rest
from its own moves and readings.

## Rounds

A match is a boot phase followed by rounds. In round *k*:

1. The host sends the robot its status for round *k*, plus readings if it
   asked for them in round *k* − 1.
2. The firmware runs for exactly one budget: 100,000 instruction slots
   (*ticks*), 51.2 ms of the emulated chip's time.
3. The host reads what the firmware asked for, and the world applies every
   robot's movement and ability at once. Readings asked for in round *k* are
   taken after that, so they show the start of round *k* + 1.

So:

* `robot_read_sensors()` asks in one round and returns at the start of the
  next. A loop that reads once a round and decides at once always decides on
  current readings.
* `robot_move()` returns at once, and its result is `RESULT_PENDING` until the
  next status arrives. The last call in a round counts.
* A firmware that thinks for longer than a round misses rounds, in which its
  robot does nothing; its next read gets the newest status.
* While the firmware waits inside the SDK, the CPU sleeps: ticks pass, no
  instructions run, no energy is spent. Unused ticks are lost, and extra
  FreeRTOS tasks share the same budget. `RobotStatus.last_instructions` shows
  how much of the last round's budget the firmware used.
* An ability takes its `instructions` out of the next round's budget: 90,000
  ticks after a speaker. The hacker takes all 100,000, so the firmware skips
  the next round and carries on in the one after, where the verdict, the
  answer and the readings wait for it; `RobotStatus.round` goes up by two.

`robot_init()` returns in round 1, after a boot of 4,000,000 ticks of which
ESP-IDF uses about 2,000,000. Anything done before it also comes out of the
boot, and the maze is not known until it returns.

A loop that reads the sensors every round costs about 11,000 instructions a
round with nothing else to do, mostly ESP-IDF's UART driver and the FreeRTOS
tick; the explorer's mapping and route search add little to that.

A panic, a watchdog reset or `esp_restart()` reboots the chip while the world
goes on: the robot stands still for about 19 rounds while ESP-IDF boots, then
`robot_init()` reconnects and returns at the start of the next round. RAM is
lost; RTC memory (`RTC_NOINIT_ATTR`) and flash writes survive until the match
ends.

## Energy

The robot runs on a battery of 100,000,000 units. An instruction costs 1
(boot included), a set of readings 10,000 when it is delivered, a cell of
travel 50,000 and a quarter turn 25,000 when they start. An ability costs
205,000 to 1,100,000 when it is accepted; the jammer costs 10,000, then
1,000,000 for each round it broadcasts in ([abilities.md](abilities.md)).
Sleeping, `robot_get_status()` and refused requests are free. `RobotStatus.battery` is what is left at the start of the
round (−1: no limit), and `MatchInfo` gives the capacity and prices.

An empty battery shuts the robot down: its firmware stops, a move under way
finishes, and the robot stays where it is, in the others' way. The example
robots arrive with a third of the battery or more to spare; a firmware that
never sleeps runs out in round 981. To spend less, sleep in
`robot_read_sensors()` or `robot_wait_round()` instead of spinning, read only
when the answer can change a decision (not while a move is under way), avoid
moves that lead nowhere new, and keep the boot lean.
[energy.md](energy.md) has the full rules.

## Sensors, movement and abilities

* The maze is a grid of `cell_mm` (200 mm) cells, and the robot sits in the
  middle of one. A wall beside it reads half a cell, the next one along at
  least one and a half. Readings are off by up to ±10 mm, so below one cell
  means a wall here. Beyond `sensor_range_mm` a sensor returns
  `SENSOR_NO_READING`.
* The radar gives the straight-line distance to the station, ±50 mm,
  ignoring walls.
* A move takes `move_rounds` (4) rounds and a quarter turn `turn_rounds` (2).
  A move into a wall gets `RESULT_BUMPED`, into a robot `RESULT_BLOCKED`, and
  a request while still moving `RESULT_BUSY`. A robot that reaches the
  station has finished and is not run again.
* `robot_use_ability()` uses the speaker, jammer, hammer or hacker this round
  ([abilities.md](abilities.md)). Its verdict comes next round in
  `RobotStatus.ability_result`, and the last call in a round counts. A robot
  can move and use an ability in the same round, but not start a move while
  swinging the hammer. `robot_get_hack_report()` returns the hacker's latest
  answer until the next one. A robot is not told when it is hit.

The full rules are in [simulator.md](simulator.md).

## Rules for firmware

* UART1 (pins 4 and 5) belongs to the SDK; print on UART0, the normal
  console. A round keeps at most 16 KB of console output, and replays keep
  the first 2048 bytes of it ([replay.md](replay.md)), so in a tournament
  anyone who watches the match reads what your robot prints.
* Call the SDK from one task.
* Only the CPU, memory, timers, UARTs and flash are usable; Wi-Fi, Bluetooth
  and most other peripherals are not emulated
  ([qemu-research.md](qemu-research.md)).
* Each robot's `esp_random()` has its own seed, fixed by the match seed and
  its slot. Two copies of one firmware therefore choose differently, and the
  same match always repeats exactly.

## The examples

| Project | What it shows |
|---|---|
| `firmware/examples/wall_follower` | The smallest useful robot. Always arrives in a maze without loops; may circle forever in one with loops. |
| `firmware/examples/explorer` | Maps the maze and heads for the nearest unexplored cell; arrives in any maze. The C version of the simulator's native explorer, making the same moves. Its map fits mazes up to about 60 × 60 cells; at 80 × 80 it runs out of memory and says so. The exploring is in the reusable `maze_explorer` component (`firmware/examples/components`). |
| `firmware/examples/saboteur` | The explorer, steered by the radar toward the station, using all four abilities: it hacks every 100 rounds, then uses the speaker or the jammer if the nearest robot is near, and the hammer when a robot blocks the way. Keeps a quarter of its battery for driving. |
| `firmware/tests/sdk_check` | Test firmware: exercises each SDK call and reboots itself. |
| `firmware/tests/ability_check` | Test firmware: uses every ability in a fixed order and prints what it reads, for two robots set face to face. |
| `firmware/tests/hog` | Test firmware: spins on three tasks forever, to run its battery down. |

## The protocol

The SDK hides this; it is here for anyone writing their own link code or
reading a `--trace`. Lines are plain ASCII ending in `\n` (a `\r` before it is
ignored), with decimal numbers that fit in 31 bits (`ahead` and `right` may be
negative).

From the firmware, at most 63 characters a line:

| Line | Meaning |
|---|---|
| `HELLO <version>` | The SDK started. The host answers with an `I` line and forgets earlier requests. |
| `MOVE <movement> <seq>` | Movement 0–4 (as `Movement`), seq 0–65535. The last `MOVE` in a round counts. |
| `SENSE` | Send readings at the start of the next round. |
| `ABILITY <ability> <seq>` | Ability 0–4 (as `Ability`). The last `ABILITY` in a round counts. |

A request counts in the round in which its newline arrives. Anything else
(unknown, malformed or too long) is ignored and counted. During the boot phase
only `HELLO` and `SENSE` count.

From the host, at the start of a round:

```
I <version> <cell_mm> <width> <height> <move_rounds> <turn_rounds> <range_mm> <ticks> <battery> <per_instruction> <per_move> <per_turn> <per_reading>
A <ability> <enabled> <energy> <instructions> <cooldown> <effect_rounds> <range_mm> <percent> <self_percent>
H <found> <ahead> <right> <heading>
R <round> <motion> <at_station> <battery> <instructions> <move_seq> <move_result> <ability_seq> <ability_result> [<front> <right> <back> <left> <radar>]
```

* The `I` line comes only in the round after a `HELLO`; its `<battery>` is the
  capacity, 0 for no limit. Four `A` lines follow it, one per ability (1 to
  4), as in `AbilityInfo`.
* An `H` line comes in the round after an accepted `ABILITY_HACKER`, as in
  `HackReport`.
* The `R` line comes every round and is the last line. It carries readings
  only in the round after a `SENSE`. `battery` is the charge left after paying
  for them (−1: no limit); `instructions` is how many the firmware executed in
  the previous round: 0 in round 1, and after a round an ability took whole.
* `move_seq` and `move_result` are the last `MOVE` judged since the `HELLO`,
  repeated every round until the next (0 0 if none); the same goes for
  abilities. Results use the `ActionResult` numbers; `RESULT_PENDING` (6)
  never appears on the wire.

The protocol version is 3; version 2 (Milestone 4) had no `A` or `H` lines,
and version 1 (Milestone 3) no energy fields either. The SDK ignores an `I`
line of another version, and `s2w-match` warns about a robot whose `HELLO`
gives another version: rebuild it against `firmware/sdk`.
