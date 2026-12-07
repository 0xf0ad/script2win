# World simulator (Milestone 2)

The simulator owns the maze, the robots and the rules. It knows nothing about
QEMU: a controller sees one `S2wObservation` per round and answers with one
`S2wAction`, and the simulator checks and applies every action. The
controllers are either native test agents or, through `competition/`, real
firmware in the emulator ([firmware-sdk.md](firmware-sdk.md)). Firmware asks
for readings explicitly instead of getting an observation every round.

Code: `simulator/` (headers in `simulator/include/s2w/sim/`), tests in
`tests/simulator/`, and the `s2w-sim` tool.

## The API

| Header | What it has |
|---|---|
| `world.h` | the world, one round at a time: `s2w_world_init`, `s2w_world_observe`, `s2w_world_step` (movements), `s2w_world_play` (movements and abilities); the battery (`energy.cpp`); the abilities (`abilities.cpp`) |
| `maze.h` | generation, walls, shortest paths, text rendering |
| `agents.h` | the native agents and `s2w_run` |
| `rng.h` | the seeded random numbers everything uses |

A complete controller loop:

```c
S2wWorldConfig config;
S2wWorld world;
char error[256];

s2w_world_config_init(&config);   /* the defaults below */
config.robot_count = 1;
config.maze.seed = 7;
if (s2w_world_init(&world, &config, error, sizeof(error)) != 0)
    die(error);

while (!s2w_world_over(&world) && world.round < 2000) {
    S2wObservation seen;
    S2wAction action;

    s2w_world_observe(&world, 0, &seen);   /* sensors and status */
    action = decide(&seen);                /* your controller */
    s2w_world_step(&world, &action, NULL); /* one round */
}
```

With more robots, observe each, then pass every action to one
`s2w_world_step` call, in robot order. `s2w_world_play` does the same with an `S2wCommand`
per robot, a movement and an ability, and returns an `S2wVerdict` for each;
`s2w_world_step` is `s2w_world_play` without abilities.

What a controller gets (`S2wObservation`):

| Field | Meaning |
|---|---|
| `sensors.front_mm`, `right_mm`, `back_mm`, `left_mm` | distance to the nearest obstacle, relative to the heading; `-1` if nothing in range |
| `sensors.radar_mm` | straight-line distance to the station; `-1` if out of range |
| `motion` | `S2W_IDLE`, `S2W_MOVING` or `S2W_TURNING` |
| `last_result` | what happened to the last real action: `OK`, `BUMPED` (wall) or `BLOCKED` (robot) |
| `at_station` | it has arrived |
| `round` | rounds completed so far |
| `battery` | energy left; `-1` if the world has no battery |
| `hack` | the station's last answer to its hacker ([abilities.md](abilities.md)) |

It is never told its position or the maze. The actions are `S2W_FORWARD`,
`S2W_BACKWARD`, `S2W_TURN_LEFT`, `S2W_TURN_RIGHT` and `S2W_STOP`, in the
same order as the firmware SDK's `Movement`.

## Rules

### The maze

* A grid of 3 to 255 cells on each side, generated from the seed as a random
  perfect maze: exactly one path between any two cells. `loop_percent` then
  knocks down that share of the remaining walls to make loops.
* **The station** is in a random cell.
* **The starts** are one different random cell per robot (two for a
  single robot, so its maze is a two-robot maze), all at the same
  shortest-path distance from the station, each facing a random open passage.
  A world has 1 to 8 robots (`S2W_MAX_ROBOTS`).
* **Which distance:** the largest distance that at least as many cells as
  there are starts share, scaled by `start_percent` (default 100%: as far
  apart from the station as possible). It is the largest such distance at or
  below that value, or the smallest if none is. A maze too small to hold that
  many equally far cells is refused, with a message saying so.
* With two robots the maze is the same as before there could be more: the
  same draws in the same order, and the same digest. More starts are drawn
  after the first two.

What is equal for every robot is the length of the shortest path. The rest is
not: the maze around each start, the number of turns on each path, the
initial heading, and therefore the radar reading at the start.

### Rounds

Each round: every controller observes, every controller acts, then one
`s2w_world_play` (or `s2w_world_step`). Every action and ability is judged on
the state at the start of the round, so the result does not depend on which
robot is numbered first. [abilities.md](abilities.md) gives the order within
a round.

### Movement

* `FORWARD` and `BACKWARD` move one cell (backward keeps the heading); turns
  are 90 degrees; `STOP` does nothing.
* A move takes `move_rounds` rounds and a turn `turn_rounds`, longer for a
  robot slowed by a hammer. The robot's cell changes when the move ends.
* An action sent while the robot is still moving or turning is ignored
  (`BUSY`).
* Moving into a wall is refused (`BUMPED`): the robot stays where it is and the
  bump is counted.

### Robots meeting

* A moving robot occupies both the cell it is leaving and the one it is
  entering.
* A move into a cell another robot is in, or entering, is refused (`BLOCKED`).
  So robots never share or swap cells.
* **Contested cells take turns.** If several robots ask for the same free
  cell in the same round, one gets it and the others are refused. The robots
  sit in a ring in slot order, and one has priority: the contender nearest
  after it in the ring, counting itself first, wins. After any round with a
  contest, priority moves one place round the ring, so with two robots the
  winner alternates. A die seeded by the match seed picks the first robot
  with priority (a coin with two robots, so two-robot matches are as before).
  An "all refused" rule would let identical controllers block each other
  forever. Apart from this, robot numbers do not affect any outcome.
* **The station is a docking bay.** Any number of robots may enter it, and a
  robot in it blocks neither movement nor sensors. Without this, robots
  arriving in the same round would block each other forever; with it, they
  tie.

### Sensors

* **Distance sensors** measure from the centre of the robot's cell to the first
  wall, or to the near side of a cell holding another robot, along each of the
  four directions. A wall around its own cell reads half a cell. A reading
  exactly at `distance_range_mm` still counts; beyond it reads `-1`.
* **Radar** is the straight-line distance from the robot's cell centre to the
  station's, rounded down. Walls do not affect it, as with a radio signal. With
  `radar_range_mm` set, it reads `-1` beyond that range.
* **Noise** is added to each reading, uniform within ±`distance_noise_mm` or
  ±`radar_noise_mm`. Keep distance noise below half a cell, or a wall next to
  the robot and one a cell further away can read the same.
* Every robot draws its noise from an identical stream, in a fixed order:
  no robot's number gives it luckier noise.
* **Abilities** can falsify readings: another robot's speaker replaces the
  four distances with random ones, and its jammer shortens the radar. The
  noise is drawn as usual either way.

### Energy

Each robot has a battery: readings, moves and turns are charged as they
happen, and `s2w_world_spend_cpu()` charges a firmware's instructions. A
robot whose battery is empty gets `S2W_RESULT_NO_ENERGY` for every action and
reads nothing, but finishes a move already under way and stays in the maze as
an obstacle. `s2w_world_racing()` tells whether a robot can still arrive, and
`s2w_world_over()` whether any can. The rules, the prices and how they were
chosen are in [energy.md](energy.md).

### Abilities

Each round a robot may also use one of four abilities: the speaker, the
jammer, the hammer and the hacker. The world checks every request and
resolves all robots' requests of a round together. The rules are in
[abilities.md](abilities.md).

### Winning

`robot[i].finished_round` is the round a robot first entered the station. Match
rules (who wins, time limits, scoring) belong to the orchestrator in later
milestones; `s2w-sim` just compares arrival rounds.

## Defaults

| Setting | Default | Note |
|---|---|---|
| `maze.width` x `maze.height` | 15 x 15 | |
| `maze.loop_percent` | 10 | |
| `maze.start_percent` | 100 | |
| `robot_count` | 2 | |
| `cell_mm` | 200 | |
| `move_rounds` | 4 | about 0.2 s per cell at 51.2 ms per round |
| `turn_rounds` | 2 | |
| `distance_range_mm` | 2000 | |
| `distance_noise_mm` | 10 | |
| `radar_range_mm` | 0 | the station is heard everywhere |
| `radar_noise_mm` | 50 | |
| `energy.battery` | 100,000,000 | 0 for no battery |
| `energy.per_instruction` | 1 | |
| `energy.per_move` | 50,000 | |
| `energy.per_turn` | 25,000 | |
| `energy.per_reading` | 10,000 | |
| `ability[...]` | see [abilities.md](abilities.md) | all four enabled |

## Determinism

Everything is integer arithmetic driven by the seed: no floating point, host
clock or `rand()`. The same seed, settings and actions give the same world,
which `s2w_world_digest()` fingerprints.

The tests pin the first random numbers for a seed and the fingerprint of the
default maze. A change to either changes every maze and every recorded match,
so it has to be deliberate.

## Native test agents

Both use only `S2wObservation`, exactly as firmware will.

* **Wall follower** keeps one hand on the wall. It solves every perfect maze,
  but with loops it can circle an island forever.
* **Explorer** builds its own map from the distance sensors and tracks its
  position by counting its own moves. It always heads for the nearest cell it
  has not visited, so it reaches every reachable cell, loops or not. It does
  not use the radar.

A robot right beside another reads exactly like a wall, and the explorer has
rules for that:

* **Robot in the way:** it routes around the cell for a while, waits if there
  is no other route, and after a second refusal in a row steps aside and
  holds there.
* **Mapping:** a passage once seen open stays open in its map; nothing can
  make a real wall read open.
* **Starting over:** if a robot hid a passage the first time, the map looks
  finished too early, so it forgets its walls and explores again.

These are heuristics, not guarantees. Two explorers in one race need different
`patience` values, so that one gives way first.

Over seeds 1 to 200 with default settings, alone, and a 2,000-round limit:

* The wall follower solved 190 of 200 perfect mazes in time (mean 1,189 rounds).
* The explorer solved 193 of 200 mazes with 10% loops in time (mean 948 rounds).

The misses were not stuck; they ran out of rounds. A firmware that also uses
the radar should do much better.

Two explorers racing (patience 8 and 24), with a generous round limit:

| Mazes | Robot runs that arrived |
|---|---|
| default, seeds 1 to 500 | 1,000 of 1,000 |
| 25 x 25, 30% loops, seeds 1 to 300 | 600 of 600 |
| 9 x 41, no loops, seeds 1 to 300 | 600 of 600 |
| 31 x 13, no loops, noise 90 mm, seeds 1 to 300 | 598 of 600 |

In the 500 default races, robot 0 won 269 and robot 1 won 231, a difference
within chance. The two misses were the explorers getting in each other's way
in a long corridor until time ran out.

These figures date from before the battery. They would not change with it in
the 2,000-round runs: a native agent pays only for readings and motions, at
most 22,500 units a round, so about 45 million in 2,000 rounds. The races with
a generous round limit would have run out of energy; the tests run them
without a battery.

## s2w-sim

```bash
./build/simulator/s2w-sim --seed 7 --size 11x9 --robots 2
```

It prints the maze (`*` is the station; `^ > v <` are robots by heading), the
length of the shortest path from the starts, and how each robot did, energy
included. `--agent wall`, `--loops`, `--noise`, `--move-rounds`, `--battery`
and `--rounds` change the run. With `--robots 2` up to `--robots 8`, all run
the same agent and race.

## Not yet

* Health is not modelled: abilities slow a robot down or mislead it, but do no
  lasting damage.
* `s2w-sim` takes options only; the settings file ([configuration.md](configuration.md))
  is read by `s2w-match`.

## Layout

The brief suggested a directory per concern (`maze/`, `robot/`, `sensors/`,
`physics/` ...). With grid movement those are a few hundred lines each, so the
simulator has one file per concern under `simulator/src/` instead, energy
among them, and the abilities in `abilities.cpp`.

Doors, obstacles, traps and energy cells, optional in the brief, are not
planned.
