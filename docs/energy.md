# Energy (Milestone 4)

Every robot has a battery. Thinking, sensing, moving and turning all draw on
it, and a robot whose battery is empty shuts down for the rest of the match.
The model is a consistent resource rule meant to reward efficient firmware. It
does not claim to be physically accurate.

## Units

Energy is counted in whole **units**, so every match leaves exactly the same
charge. At the defaults one unit is what one instruction costs. The defaults
are the brief's example values times 100,000:

| Setting (`[energy]` in the config) | Brief's example | Default | Charged |
|---|---|---|---|
| `initial_battery` | 1000 | 100,000,000 | full at power-on |
| `cpu_energy_per_instruction` | 0.00001 | 1 | per instruction executed, boot included |
| `motor_energy_per_move` | 0.5 | 50,000 | per cell, when the move starts |
| `motor_energy_per_turn` | 0.5 | 25,000 | per quarter turn, when it starts |
| `sensor_energy_per_read` | 0.1 | 10,000 | per set of readings (four distances and the radar) |

A turn costs half a move because it takes half as long (2 rounds against 4).
So a robot in motion always pays the same 12,500 units per round, whichever
way it moves.

`initial_battery = 0` means no battery: use is still counted and reported,
but nothing ever runs out. Each value must be between 0 and 2^31 − 1, so that
it fits the firmware link.

## Rules

* **CPU.** At the end of each round a robot is charged for the instructions
  its firmware executed in that round. A busy CPU executes one instruction
  per tick, so a firmware that never sleeps pays 100,000 units a round.
  Sleeping (waiting inside the SDK, or any `wfi`) executes nothing and costs
  nothing. Interrupt handlers and every FreeRTOS task count, because they all
  run on the one core.
* **Boot.** The instructions executed while booting are charged too: about
  2,000,000 for ESP-IDF, plus anything the firmware does before
  `robot_init()`. So work cannot be moved into the boot phase for free.
* **Readings** are charged when they are taken, at the start of the round
  after the `SENSE` request.
* **Moves and turns** are charged in the round the world accepts them. A
  move refused by a wall or a robot, a request ignored while the robot is
  still moving, and `STOP` cost nothing.
* **The battery never goes below zero.** A charge it cannot cover takes what
  is left. So a robot's last move or turn may cost less than the full price.
* **An empty battery shuts the robot down.** From then on:
  * its firmware is not run again;
  * the world refuses its requests (`S2W_RESULT_NO_ENERGY`), including those
    of the round in which the battery ran out;
  * a move already under way still finishes, so a robot can still arrive on
    its last move;
  * it stays in its cell as an obstacle, blocking other robots and showing up
    on their sensors.
* **The match ends** when no robot can still arrive: each one has reached
  the station or has no power and is standing still. Otherwise it ends at
  `maximum_rounds`.
* **A robot is told** its remaining battery at the start of every round
  (`RobotStatus.battery`), and the prices once, when it starts
  (`MatchInfo`). Reading the battery level costs nothing.

* **Abilities** (Milestone 5) are charged when they are accepted: their own
  energy, plus their instructions at the CPU price. The jammer instead costs
  its energy in every round it broadcasts in. All of it is booked as
  `abilities`, apart from CPU, motors and sensors.
  [abilities.md](abilities.md) has the prices.

Each robot's energy record (`S2wEnergy`) books every unit under one of these
uses, so `battery + cpu + motor + sensors + abilities` is always the full
charge; the tests check it after every match.

## Calibration

The brief's values are placeholders, so they were measured before being kept.
Each example robot ran alone, with no battery, in 24 default mazes (15 × 15,
seeds 1 to 24; 10% loops for the explorer, none for the wall follower). All
48 runs arrived.

| | Explorer | Wall follower |
|---|---|---|
| Rounds to arrive, mean / worst | 804 / 1,879 | 1,161 / 1,859 |
| Energy used, mean / worst | 29.8M / 67.7M | 41.5M / 65.2M |
| Share: CPU / motors / sensors | 39% / 34% / 27% | 37% / 35% / 28% |
| Per round: CPU / motors / sensors | 14,500 / 12,500 / 10,000 | 13,200 / 12,500 / 10,000 |

The CPU figures include the boot. In rounds, both robots execute about 11,000
to 12,000 instructions; most of that is ESP-IDF's UART driver and the FreeRTOS
tick, not their own logic.

What the defaults mean:

* **A careful robot never runs out.** At about 38,000 units a round, the
  example robots could keep going for about 2,600 rounds, longer than the
  2,000-round limit. In their worst mazes they had about a third of the
  battery left.
* **A robot that thinks hard does run out.** A firmware that never sleeps runs
  out in round 981, under half the round limit. One that uses half its budget
  on average, as well as reading and moving every round, lasts about 1,350
  rounds.
* **Every kind of use counts.** CPU, motors and sensors each take about a
  third of the energy, so cutting any one of them shows. For example, the
  examples take a reading every round, even while moving; reading only when a
  move has finished would save most of the sensor share.

Tighter batteries make energy matter for careful robots too. At 50,000,000,
the example robots would have run out in their slowest mazes, those taking
more than about 1,400 rounds: 3 of the explorer's 24 runs and 6 of the wall
follower's. Winning would then take economy as well as a good route. That is a
competition decision, made with `initial_battery` in the config.

The measurements can be repeated with `s2w-match --battery 0`, which reports
energy use without limiting it.

## Where the code is

* `simulator/src/energy.cpp`: the battery (`s2w_world_draw`,
  `s2w_world_spend_cpu`, `s2w_world_has_power`, `s2w_world_racing`,
  `s2w_world_over`).
* `simulator/src/world.cpp`: readings and motions charge as they happen, and a
  robot without power is refused.
* `simulator/src/abilities.cpp`: abilities charge when they are accepted, the
  jammer round by round.
* `competition/src/match.cpp`: charges the instructions from each emulator
  report and stops running a robot without power.

Native test agents (`s2w_run`) are charged for readings and motions, but
never for thinking: they have no instruction count.
