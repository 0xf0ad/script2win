# Writing a robot

A robot is an ordinary ESP-IDF application for the ESP32-C3. It runs
unchanged in the emulator and drives its robot through `robot.h`, a small
SDK. This guide covers everything your firmware sees: the SDK, the rounds,
the maze, energy and the abilities.

## Your first robot

Start from the wall follower, `firmware/examples/wall_follower`: a complete
robot in about 50 lines. A project needs:

1. in its `CMakeLists.txt`, before `include(... project.cmake)`:
   `set(EXTRA_COMPONENT_DIRS "path/to/script2win/firmware/sdk")`;
2. in `main/CMakeLists.txt`: `PRIV_REQUIRES robot`;
3. an `sdkconfig.defaults` that keeps the console on UART0 only (copy the
   examples'), and ESP-IDF's default single-app partition table.

Build it, then run a match:

```bash
scripts/build-firmware.sh path/to/your/project
```

```bash
./build/competition/s2w --match --elf path/to/your/project/build/robot.elf --seed 7 --trace --html robot.html
```

`--trace` prints every line your robot sends and receives. The page that
`--html` writes replays the match, with what your robot printed in its
Console panel. Add a second `--elf` for a race; the same file may appear
twice.

## The SDK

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
| `MatchInfo` | the maze's size, `cell_mm`, `move_rounds`, `turn_rounds`, `sensor_range_mm`, `ticks_per_round`, the battery and prices, and `abilities[]` |
| `HackReport` | `round` (0: none yet), `found`, `ahead`, `right`, `heading` |

`firmware/sdk/robot/include/robot.h` documents every type. Your robot is
never told where it is or which way it faces. It knows the maze's size, and
works out the rest from its moves and readings.

## A round

A match is a boot, then rounds. In each round:

1. The host sends your robot its status, with the readings it asked for in
   the round before.
2. Your firmware runs for exactly 100,000 instruction slots (*ticks*),
   51.2 ms of the chip's time.
3. The world applies every robot's movement and ability at once. Readings
   asked for now are taken after that, so they show the start of the next
   round.

What this means for your code:

* **Readings are fresh.** `robot_read_sensors()` asks in one round and
  returns at the start of the next, so if you read and then decide, you
  decide on current readings.
* **Results come a round later.** `robot_move()` returns at once, and its
  result is `RESULT_PENDING` until the next status. If you call it twice in a
  round, the last call counts.
* **Rounds are missed, not stretched.** Firmware that thinks for longer than
  a round misses rounds, and its robot does nothing in them.
* **Waiting is free.** While your firmware waits in the SDK the CPU sleeps:
  no instructions run and no energy is spent. Unused ticks are lost, and
  extra FreeRTOS tasks share the same budget.
  `RobotStatus.last_instructions` shows how much of the last round you used.
* **The boot counts too.** `robot_init()` returns in round 1, after a boot
  of 4,000,000 ticks, of which ESP-IDF uses about 2,000,000. Work done
  before it comes out of the boot and is charged to your battery.
* **The SDK costs a little.** A loop that only reads its sensors executes
  about 11,000 instructions a round, mostly ESP-IDF's UART driver and the
  FreeRTOS tick. Every robot pays this.
* **A reboot is not the end.** After a panic, a watchdog reset or
  `esp_restart()`, the robot stands still for about 19 rounds while the
  world goes on, then `robot_init()` reconnects. RAM is lost; RTC memory
  (`RTC_NOINIT_ATTR`) and flash survive until the match ends.

## The maze

* A grid of cells 200 mm square, 15 × 15 by default, made from the match's
  seed: a maze with exactly one path between any two cells, then 10% of the
  remaining walls knocked down to make loops.
* **The station** is in a random cell. Any number of robots fit in it, and a
  robot there blocks nothing.
* **The starts**, one per robot, are different cells at the same
  shortest-path distance from the station, each facing an open passage. Only
  that distance is equal: the turns, the maze around each start and the
  first radar reading differ. That is why a tournament plays every pair
  from both starts.

## Moving

* `MOVE_FORWARD` and `MOVE_BACKWARD` go one cell (backward keeps the
  heading), turns are a quarter turn, and `STOP` does nothing. A cell takes
  4 rounds and a quarter turn 2. Your cell changes when the move ends.
* A request while you are still moving is refused with `RESULT_BUSY`. A move
  into a wall gets `RESULT_BUMPED`. A move into a cell another robot is in,
  or entering, gets `RESULT_BLOCKED`: robots never share or swap cells, and a
  moving robot holds both the cell it leaves and the one it enters.
* **Contested cells take turns.** When robots ask for the same free cell in
  the same round, one gets it. Priority passes on after each such round, so
  with two robots the winner alternates; the seed picks who goes first.
* A robot that reaches the station has finished, and is not run again.

## Sensors

* **Four distance sensors** (front, right, back, left) measure from the
  middle of your cell to the first wall, or to the near edge of a cell
  holding a robot. A wall of your own cell reads half a cell (100 mm), the
  next one along at least one and a half (300 mm). Readings are off by up to
  ±10 mm, so anything under one cell (200 mm) is a wall right here. Beyond
  2,000 mm a sensor reads `SENSOR_NO_READING`.
* **The radar** gives the straight-line distance to the station, through
  walls, off by up to ±50 mm.
* Another robot's speaker or jammer can falsify your readings, and you are
  not told.

## Energy

Your battery holds 100,000,000 units:

| What | Costs | Charged |
|---|---|---|
| an instruction | 1 | as it runs, boot included |
| a set of readings | 10,000 | when they are delivered |
| a cell of travel | 50,000 | when the move starts |
| a quarter turn | 25,000 | when it starts |
| an ability | see [Abilities](#abilities) | when it is accepted |

Sleeping, `robot_get_status()`, refused requests and `STOP` are free.
`RobotStatus.battery` is what is left, and `MatchInfo` gives the capacity
and the prices. A charge the battery cannot cover takes what is left.

An empty battery shuts your robot down where it stands, in the others' way.
A move under way finishes first, so it can still arrive; every later request
gets `RESULT_NO_ENERGY`. The example robots spend about 38,000 units a round
and finish with a third of their battery or more, while firmware that never
sleeps runs out around round 981. To spend less:

* sleep in `robot_read_sensors()` or `robot_wait_round()` instead of
  spinning;
* read only when the answer can change a decision, not during a move;
* avoid moves that lead nowhere new;
* keep the boot lean.

## Abilities

Besides moving, your robot can use one ability a round:

| Ability | What it does | Costs | Cooldown | Lasts |
|---|---|---|---|---|
| `ABILITY_SPEAKER` | every other robot within 1,000 mm reads random distances | 500,000, and 10,000 instructions | 80 rounds | 20 rounds |
| `ABILITY_JAMMER` | every other robot's radar reads short, pulled towards you | 1,000,000 a round while it lasts, and 10,000 instructions | 100 rounds | 30 rounds |
| `ABILITY_HAMMER` | the robot in front of you moves 3 times slower | 200,000, and 5,000 instructions | 40 rounds | 60 rounds |
| `ABILITY_HACKER` | the station tells you where the nearest other robot is | 1,000,000, and 100,000 instructions: a whole round | 100 rounds | one answer |

These are the defaults. The organiser can change them or switch an ability
off; `MatchInfo.abilities[]` gives the values in force.

### Using one

Call `robot_use_ability()`. Like a move, it is judged at the end of the
round, its verdict arrives next round in `RobotStatus.ability_result`, and
the last call in a round counts. You can move and use an ability in the same
round, but you cannot start a move while swinging the hammer.

The first rule that fails gives the verdict:

| Verdict | When |
|---|---|
| `RESULT_INVALID` | not an ability |
| `RESULT_UNAVAILABLE` | switched off in this match |
| `RESULT_NO_ENERGY` | your battery is empty |
| `RESULT_COOLDOWN` | used less than its cooldown ago |
| `RESULT_BUSY` | hammer only: you are moving or turning |
| `RESULT_OUT_OF_RANGE` | hacker only: the station has a range and you are beyond it |
| `RESULT_MISSED` | speaker or hammer: nobody within reach; still paid for, and the cooldown starts |
| `RESULT_OK` | used |

A refused request costs nothing and does not start the cooldown. Used in
round *j*, an ability can be used again in round *j* + its cooldown.

**Instructions.** An ability's instructions come out of your next round:
after a speaker you get 90,000 ticks instead of 100,000. They stand for
hardware the chip does not have, so nothing runs; you just have less time.
The hacker takes the whole round, so your firmware skips it: the verdict and
the answer arrive a round later, and `RobotStatus.round` goes up by two. A
move under way carries on.

### What each one does

An effect lasting *n* rounds starts in the round after you use it.

* **Speaker.** Every other robot still in the maze within 1,000 mm of you,
  in a straight line through walls, reads random distances (0 to 2,000 mm)
  on all four sensors for 20 rounds. The radar is not affected. A second
  speaker extends the effect; it does not add to it.
* **Jammer.** For 30 rounds every other robot's radar hears your signal,
  4 times as strong as the station's, along with the station. A robot *d_s*
  from the station and *d_j* from you reads
  *d* = 10 · *d_s* · *d_j* / √(100 · *d_j*² + 400 · *d_s*²): always less
  than *d_s*, and about half the distance to you when it is near you. The
  full 30 rounds cost 30,000,000, almost a third of a battery; it stops early
  if your battery runs out or you reach the station. Your own radar is not
  affected.
* **Hammer.** You must stand still. The target is a robot in, or moving
  into, the cell in front of you through an open passage, unless that cell
  is the station. For 60 rounds every move or turn it starts takes 3 times
  as long: 12 rounds a cell. A move keeps the length it had when it started.
* **Hacker.** After the round's moves, the station reports the nearest other
  robot still in the maze (on a tie, the lower slot): how many cells ahead
  of you it is (negative: behind), how many to your right (negative: left),
  and its heading relative to yours (0 the same way, 1 a quarter turn right,
  2 opposite, 3 a quarter turn left). A robot mid-move counts in the cell it
  is leaving. With nobody else in the maze, `found` is false and the verdict
  is still `OK`. `robot_get_hack_report()` returns the latest answer.

Nobody is told when they are hit: you notice your readings or moves going
wrong.

### In the same round

Every request of a round is judged on the state at the start of the round.
So two robots using the same ability on each other both succeed; a robot
hammered as it starts a move moves at normal speed this time; a robot that
leaves speaker range in that round is still hit; a hacker sees the moves
that ended that round; and a robot that reaches the station is out of reach
of every ability from the next round on.

## Who wins

The first robot to reach the station wins. Robots that arrive in the same
round draw. If nobody arrives, because time ran out (after 2,000 rounds by
default) or every robot ran out of energy, it is a draw, however near some
came. In a tournament a win scores 3 points and a draw 1.

## Rules for firmware

* **UART1 belongs to the SDK** (pins 4 and 5). Print on UART0, the normal
  console.
* **Your console output is public.** Each round keeps up to 16 KB of it, and
  replays keep the first 2,048 bytes; anyone watching can read it.
* **Call the SDK from one task.**
* **Only the CPU, memory, timers, UARTs and flash are emulated.** Wi-Fi,
  Bluetooth and most other peripherals are not. A register that is not
  emulated reads 0, so polling one for a "done" bit spins until your budget
  runs out.
* **If you use mbedTLS, switch off its hardware support:** set
  `CONFIG_MBEDTLS_HARDWARE_AES`, `CONFIG_MBEDTLS_HARDWARE_MPI` and
  `CONFIG_MBEDTLS_HARDWARE_SHA` to `n`. Matches have no DMA, AES or RSA
  hardware: a long hash would wait for ever, and AES would restart the chip.
* **Do not bring down the emulator.** After a crash of your own code the chip
  boots again, on your budget. If the emulator itself dies or hangs, your
  robot is out: it stands still, and the match goes on without it.
* **Instructions are counted, not cycles.** Every instruction takes the same
  time and energy: no cache misses or stalls. The emulated chip runs about 2
  million instructions a second, far below the real one: a rule of the game,
  not a model of the hardware.
* **`esp_random()` is seeded per robot,** from the match's seed and your
  slot. Two copies of one firmware choose differently, and a match always
  repeats exactly.
* **Build with ESP-IDF's default single-app partition table.** The app may
  be up to 1 MB. ESP-IDF 6.1.1 is the version tested.
* **Rebuild against `firmware/sdk` when it changes.** Firmware built with an
  older SDK does not work, and `s2w --match` says so.

## The example robots

| Project | What it does |
|---|---|
| `firmware/examples/wall_follower` | the smallest useful robot: keeps one hand on the wall. It always arrives in a maze without loops, but may circle forever in one with loops. |
| `firmware/examples/explorer` | maps the maze and heads for the nearest cell it has not visited; it arrives in any maze up to about 60 × 60 cells. Its mapping is in `firmware/examples/components/maze_explorer`. |
| `firmware/examples/saboteur` | the explorer steered by the radar, using all four abilities: it hacks every 100 rounds, uses the speaker or jammer when the nearest robot is near, and the hammer when a robot blocks its way. It keeps a quarter of its battery for driving. |

The lines the SDK exchanges on UART1 are described in
[How it works](internals.md#the-uart1-protocol), if you want to read a
`--trace` or write your own link code.
