# Energy (Milestone 4)

Every robot has a battery that pays for its thinking, sensing, moving and
turning, and a robot whose battery is empty shuts down for the rest of the
match. The model is a consistent rule meant to reward efficient firmware, not
a physical model.

## Units

Energy is counted in whole **units**, so every match leaves exactly the same
charge. The defaults are the brief's example values times 100,000, which makes
an instruction cost one unit:

| Setting (`[energy]` in the config) | Brief's example | Default | Charged |
|---|---|---|---|
| `initial_battery` | 1000 | 100,000,000 | full at power-on |
| `cpu_energy_per_instruction` | 0.00001 | 1 | per instruction executed, boot included |
| `motor_energy_per_move` | 0.5 | 50,000 | per cell, when the move starts |
| `motor_energy_per_turn` | 0.5 | 25,000 | per quarter turn, when it starts |
| `sensor_energy_per_read` | 0.1 | 10,000 | per set of readings (four distances and the radar) |

A turn costs half a move because it takes half as long, so a robot in motion
always pays 12,500 units a round. `initial_battery = 0` means no battery: use
is counted and reported, but nothing runs out. Each value fits in 31 bits, for
the firmware link.

## Rules

* **CPU:** at the end of each round, the instructions the firmware executed.
  A firmware that never sleeps pays 100,000 a round; sleeping (any `wfi`) is
  free. Interrupt handlers and every task count, as they share the one core.
* **Boot:** about 2,000,000 for ESP-IDF, plus anything done before
  `robot_init()`, so work cannot move into the boot phase for free.
* **Readings:** when taken, at the start of the round after the `SENSE`.
* **Moves and turns:** in the round the world accepts them. A move refused by
  a wall or a robot, one sent while still moving, and `STOP` are free.
* **Abilities:** their energy plus their instructions at the CPU price, when
  accepted; the jammer its energy in every round it broadcasts. All of it is
  booked as `abilities` ([abilities.md](abilities.md)).
* **The battery never goes below zero.** A charge it cannot cover takes what
  is left, so a robot's last move or turn may cost less than the price.
* **An empty battery shuts the robot down.** Its firmware is not run again,
  the world refuses its requests (`NO_ENERGY`), including those of the round
  it ran out in, a move under way still finishes (so it can still arrive), and
  it stays in its cell as an obstacle that other robots' sensors see.
* **The match ends** when no robot can still arrive, or at `maximum_rounds`.
* **A robot is told** its battery at the start of every round
  (`RobotStatus.battery`) and the prices once (`MatchInfo`), both free.

Each robot's `S2wEnergy` books every unit as CPU, motor, sensors or
abilities, so `battery + cpu + motor + sensors + abilities` is always the full
charge; the tests check this after every match.

## Calibration

The brief's values are placeholders, so they were measured before being kept.
Each example robot ran alone, without a battery, in 24 default mazes (15 × 15,
seeds 1 to 24; 10% loops for the explorer, none for the wall follower). All 48
runs arrived.

| | Explorer | Wall follower |
|---|---|---|
| Rounds to arrive, mean / worst | 804 / 1,879 | 1,161 / 1,859 |
| Energy used, mean / worst | 29.8M / 67.7M | 41.5M / 65.2M |
| Per round: CPU / motors / sensors | 14,500 / 12,500 / 10,000 | 13,200 / 12,500 / 10,000 |

The CPU figures include the boot; in rounds both robots execute 11,000 to
12,000 instructions, mostly ESP-IDF's UART driver and the FreeRTOS tick. So,
at the defaults:

* **A careful robot never runs out.** At about 38,000 units a round the
  examples last about 2,600 rounds, more than the 2,000-round limit, and kept
  a third of the battery in their worst mazes.
* **A robot that thinks hard does run out.** One that never sleeps runs out in
  round 981; one that uses half its budget, and reads and moves every round,
  in about 1,350.
* **Every kind of use counts.** CPU, motors and sensors each take about a
  third. The examples read every round, even while moving; reading only when
  a move has finished would save most of the sensor share.

A tighter battery would make energy matter for careful robots too: at
50,000,000 the examples would have run out in their slowest mazes, 3 of the
explorer's 24 and 6 of the wall follower's. `s2w-match --battery 0` repeats
the measurements, reporting energy use without limiting it.

## Where the code is

`simulator/src/energy.cpp` (the battery: `s2w_world_draw`,
`s2w_world_spend_cpu`, `s2w_world_has_power`, `s2w_world_racing`,
`s2w_world_over`), `simulator/src/world.cpp` (readings and motions),
`simulator/src/abilities.cpp` (abilities) and `competition/src/match.cpp`
(instructions from each emulator report). Native test agents pay for readings
and motions but not for thinking: they have no instruction count.
