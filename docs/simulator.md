# World simulator (Milestone 2)

The simulator owns the maze, the robots and the rules, and knows nothing about
QEMU. Each round a controller sees an `S2wObservation` and answers with an
`S2wAction`, and the simulator checks and applies every action. Controllers
are native test agents or, through `competition/`, real firmware
([firmware-sdk.md](firmware-sdk.md)), which asks for readings explicitly
instead of getting them every round.

Code: `simulator/` (headers in `simulator/include/s2w/sim/`), tests in
`tests/simulator/`, and the `s2w-sim` tool.

## The API

| Header | What it has |
|---|---|
| `world.h` | the world, one round at a time: `s2w_world_init`, `s2w_world_observe`, `s2w_world_step` (movements), `s2w_world_play` (movements and abilities); the battery (`energy.cpp`); the abilities (`abilities.cpp`) |
| `maze.h` | generation, walls, shortest paths, text rendering |
| `agents.h` | the native agents and `s2w_run` |
| `rng.h` | the seeded random numbers everything uses |

```c
S2wWorldConfig config;
S2wWorld world;
char error[256];

s2w_world_config_init(&config);   /* the defaults */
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

With more robots, observe each, then pass all the actions, in robot order, to
one `s2w_world_step` call. `s2w_world_play` takes an `S2wCommand` per robot, a
movement and an ability, and returns an `S2wVerdict` for each.

An observation holds the four distances (front, right, back, left, relative
to the heading), the radar's distance to the station, the `motion` (idle,
moving, turning), the `last_result` (`OK`, `BUMPED` into a wall, `BLOCKED` by
a robot), `at_station`, the `round`, the `battery` and the hacker's last
answer ([abilities.md](abilities.md)). A reading out of range, or a battery in
a world without one, is `-1`. A controller is never told its position or the
maze. The actions are `S2W_FORWARD`, `S2W_BACKWARD`, `S2W_TURN_LEFT`,
`S2W_TURN_RIGHT` and `S2W_STOP`, in the order of the SDK's `Movement`.

## Rules

Every setting named here, with its default and range, is in
[configuration.md](configuration.md#keys).

### The maze

* A grid of 3 to 255 cells a side, generated from the seed as a random
  perfect maze (exactly one path between any two cells). `loop_percent` (10)
  then knocks down that share of the remaining walls to make loops.
* **The station** is in a random cell.
* **The starts**, one per robot (1 to 8, `S2W_MAX_ROBOTS`), are different
  random cells at the same shortest-path distance from the station, each
  facing an open passage. That distance is the largest one enough cells
  share, scaled by `start_percent` (100: as far as possible). A maze too small
  for that many starts is refused, with a message. A single robot gets a
  two-robot maze.
* Only the shortest path's length is equal. The maze around each start, the
  turns on each path, the initial heading and so the first radar reading are
  not.

### Movement

* Each round every controller observes and acts, then one `s2w_world_play` (or
  `s2w_world_step`) judges every action and ability on the state at the start
  of the round, so robot numbers do not change the result.
  [abilities.md](abilities.md#simultaneous-actions) gives the order within a
  round.
* `FORWARD` and `BACKWARD` move one cell (backward keeps the heading), turns
  are 90 degrees, and `STOP` does nothing. A move takes `move_rounds` (4) and
  a turn `turn_rounds` (2), longer under a hammer. The cell changes when the
  move ends.
* An action sent while still moving or turning is ignored (`BUSY`). A move
  into a wall is refused (`BUMPED`) and counted as a bump.

### Robots meeting

* A moving robot occupies both the cell it leaves and the one it enters. A
  move into a cell another robot is in or entering is refused (`BLOCKED`), so
  robots never share or swap cells.
* **Contested cells take turns.** When several robots ask for the same free
  cell in one round, one gets it. The robots sit in a ring in slot order and
  one has priority: the first contender counting from it, itself included,
  wins. After any contested round priority moves one place on, so with two
  robots the winner alternates. The match seed picks who has priority first.
  ("All refused" would let identical controllers block each other forever.)
* **The station is a docking bay.** Any number of robots fit, and a robot in
  it blocks neither movement nor sensors, so robots arriving together tie.

### Sensors

* **Distance sensors** measure from the cell centre to the first wall, or to
  the near side of a cell holding a robot, in each of the four directions. A
  wall of the robot's own cell reads half a cell. A reading at exactly
  `distance_range_mm` (2,000) counts; beyond it reads `-1`.
* **Radar** is the straight-line distance to the station's cell centre,
  rounded down, through walls like a radio signal. With `radar_range_mm` set
  it reads `-1` beyond it; by default the station is heard everywhere.
* **Noise** is added to each reading, uniform within ±10 mm for distances and
  ±50 mm for the radar. Keep distance noise under half a cell, or a near wall
  and a far one can read the same. Every robot draws noise from an identical
  stream, so no slot gets luckier noise.
* Another robot's speaker or jammer can falsify readings
  ([abilities.md](abilities.md)).

### Energy, abilities and winning

* Readings, moves and turns are charged to the battery as they happen, and
  `s2w_world_spend_cpu()` charges a firmware's instructions. A robot with an
  empty battery gets `NO_ENERGY` for every action and reads nothing, but
  finishes a move under way and stays in the maze as an obstacle.
  `s2w_world_racing()` tells whether a robot can still arrive,
  `s2w_world_over()` whether any can ([energy.md](energy.md)).
* Each round a robot may also use one of four abilities
  ([abilities.md](abilities.md)).
* `robot[i].finished_round` is the round a robot first entered the station.
  Who wins a match, the round limit and tournament scoring are decided outside
  the simulator ([replay.md](replay.md#who-wins),
  [tournament.md](tournament.md)); `s2w-sim` just compares arrival rounds.

## Determinism

Everything is integer arithmetic driven by the seed: no floating point, host
clock or `rand()`. The same seed, settings and actions give the same world, as
`s2w_world_digest()` fingerprints. The tests pin the first random numbers for
a seed and the default maze's fingerprint; changing either changes every maze
and every recorded match, so it has to be deliberate.

## Native test agents

Both use only the observation, as firmware does.

* **The wall follower** keeps one hand on the wall. It solves every perfect
  maze, but can circle an island forever in a maze with loops.
* **The explorer** maps the maze from its distance sensors, tracks its
  position by counting its own moves, and always heads for the nearest cell
  it has not visited, so it reaches every reachable cell. It ignores the
  radar.

A robot right beside the explorer reads like a wall, so it has rules for
that. It routes around a robot in the way for a while, waits if there is no
other route, and after two refusals in a row steps aside and holds there. A
passage once seen open stays open in its map. If the map looks finished too
early, because a robot hid a passage, it forgets its walls and explores again.
These are heuristics, not guarantees: two explorers in one race need
different `patience` values, so that one gives way first.

Over seeds 1 to 200, alone, with 2,000 rounds: the wall follower solved 190
of 200 perfect mazes and the explorer 193 of 200 mazes with 10% loops; the
misses ran out of rounds. Two explorers racing (patience 8 and 24) with a
generous limit arrived in 2,798 of 2,800 runs over four kinds of maze; the two
misses got in each other's way in a long corridor. In the 500 default races
robot 0 won 269, within chance. These runs predate the battery, and the races
are run without one.

## s2w-sim

```bash
./build/simulator/s2w-sim --seed 7 --size 11x9 --robots 2
```

It prints the maze (`*` is the station, `^ > v <` the robots by heading), the
shortest path's length from the starts, and how each robot did, energy
included. `--agent wall`, `--loops`, `--noise`, `--move-rounds`, `--battery`
and `--rounds` change the run; with `--robots 2` up to `--robots 8`, every
robot runs the same agent and they race. It takes options only, not the
settings file.

## Not modelled

Health: abilities slow a robot down or mislead it, but do no lasting damage.
Doors, obstacles, traps and energy cells, optional in the brief, are not
planned. With grid movement each concern is a few hundred lines, so the
simulator is one file per concern under `simulator/src/` rather than a
directory per concern.
