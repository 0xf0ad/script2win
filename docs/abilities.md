# Abilities (Milestone 5)

Besides moving, a robot can use one of four abilities per round to get in its
opponent's way or to find it:

| Ability | What it does | Default energy | Instructions | Cooldown | Lasts |
|---|---|---|---|---|---|
| `SPEAKER` (1) | every other robot within 1,000 mm, in a straight line, reads random distances | 500,000 | 10,000 | 80 rounds | 20 rounds |
| `JAMMER` (2) | broadcasts a signal 4 times as strong as the station's: other robots' radar reads short, pulled toward the jammer | 1,000,000 per round | 10,000 | 100 rounds | 30 rounds |
| `HAMMER` (3) | hits a robot in, or entering, the cell in front: its moves and turns take 3 times as long (a setting can slow the user's too; not by default) | 200,000 | 5,000 | 40 rounds | 60 rounds |
| `HACKER` (4) | the station tells the user where the nearest other robot is, relative to itself, and which way it faces | 1,000,000 | 100,000, a whole round | 100 rounds | one answer |

`ABILITY_NONE` (0) does nothing. Every value is a setting; see
[configuration.md](configuration.md) (`[speaker]`, `[jammer]`, `[hammer]`,
`[hacker]`). Any ability can be switched off with `enabled = false`.

## Using one

Firmware calls `robot_use_ability(ABILITY_...)` (see
[firmware-sdk.md](firmware-sdk.md)). Like a move, the request is judged at the
end of the round it was made in and the verdict comes at the start of the
next round, in `RobotStatus.ability_result`. If a round has more than one
request, the last one counts. A robot may move and use an ability in the same
round, except that a robot swinging the hammer cannot start a move or a turn.

The world checks every request, in this order, and the first rule that fails
gives the verdict:

| Verdict | When |
|---|---|
| `RESULT_NONE` (0) | `ABILITY_NONE`: nothing to judge |
| `RESULT_INVALID` (5) | not an ability number |
| `RESULT_UNAVAILABLE` (7) | the ability is switched off in this match |
| `RESULT_NO_ENERGY` (8) | the robot's battery is empty |
| `RESULT_COOLDOWN` (9) | it was used less than `cooldown_rounds` ago |
| `RESULT_BUSY` (2) | hammer only: the robot is moving or turning |
| `RESULT_OUT_OF_RANGE` (11) | hacker only: `radar_range_mm` is set and the robot is too far from the station to hear it |
| `RESULT_MISSED` (10) | speaker or hammer: nobody within reach. Used and paid for, the cooldown starts |
| `RESULT_OK` (1) | used |

A refused request (any verdict but `OK` and `MISSED`) costs nothing and does
not start the cooldown. An accepted one is paid in full when it is accepted:
its energy from the battery, and its instructions (below). A battery that
cannot cover the price gives what it has left and the robot shuts down, as
with any other charge ([energy.md](energy.md)).

## Costs

**Energy.** Charged from the battery and booked under `abilities` in the
robot's energy record. The jammer is the exception: it costs `energy_per_round`
in every round it broadcasts in, not once, so 30 rounds cost 30,000,000 at the
defaults, almost a third of a full battery. It stops broadcasting, and costs
nothing more, once its battery is empty or it has reached the station.

**Instructions.** An ability is work the robot's own processor does: the
match takes `instructions_per_use` from the user's instruction budget in the
next round, which gets 100,000 − 10,000 = 90,000 ticks after a speaker, for
example. Those instructions are charged at the CPU price
(`cpu_energy_per_instruction`) under `abilities`. The firmware does not run
them itself: they are the price of a sensor or radio peripheral the emulated
chip does not have, so the firmware simply has less time in that round.

They can take the whole round, as the hacker's do at the defaults. Then the
firmware does not run in that round at all, and what the round would have
brought it (the verdict, the hacker's answer, the readings it asked for)
waits for the next one, in which it carries on: `RobotStatus.round` goes up
by two. A motion already under way carries on. A match refuses settings in
which an enabled ability's instructions are more than the round's budget.

**Cooldown.** An ability used in round *j* can be used again in round
*j* + `cooldown_rounds`.

## Effects, round by round

Everything is judged on the state of the world at the start of the round in
which the request was made (round *j*), the same as a move, and the effects
start in round *j* + 1. An effect that lasts `effect_rounds` = *n* rounds is
in force in rounds *j* + 1 to *j* + *n*, inclusive.

* **Speaker.** Targets: every other robot still in the maze whose cell
  centre is at most `range_mm` from the user's, in a straight line, through
  walls. For the readings it takes in rounds *j* + 1 to *j* + *n*, each of a
  target's four distance sensors reads a random distance from 0 to
  `distance_range_mm`. The radar is not affected. A second speaker extends the
  effect; it does not add to it. The random distances come from a stream of
  their own, seeded the same for every robot, and the ordinary noise is still
  drawn as usual, so a scrambled reading does not shift the noise of later
  readings.
* **Jammer.** Broadcasts in rounds *j* + 1 to *j* + *n*. Every other robot's
  radar adds the jammer's signal to the station's. Each signal falls with the
  square of the distance, so a robot at distance *d_s* from the station and
  *d_j* from a jammer `signal_percent` = *p* % as strong reads
  *d* = 10 · *d_s* · *d_j* / √(100 · *d_j*² + *p* · *d_s*²), the distance at which
  the station alone would be as loud as the two together. That is always
  shorter than *d_s*, and close to the jammer it approaches
  *d_j* · √(100 / *p*): at the defaults, half the distance to the jammer. Two
  jammers are applied one after the other. The jammer's own radar is not
  affected. `radar_range_mm` applies to the result: a jammed robot can hear a
  "station" it would otherwise be out of range of.
* **Hammer.** The user must be standing still (else `BUSY`). Target: a robot
  in, or moving into, the cell in front, through an open passage, unless that
  cell is the station (robots there are out of play). For rounds *j* + 1 to
  *j* + *n*, every move or turn the victim starts takes
  `victim_slowdown_percent` % longer; the user is burdened for the same rounds
  even when it misses, and its own take `user_slowdown_percent` % longer. Both
  add up for a robot that is both: with `user_slowdown_percent` = 25, a
  quarter turn takes 2 × (100 + 200 + 25) / 100 = 6.5, rounded up to 7
  rounds. A motion's length is fixed when it starts: a motion already under
  way is not slowed, and one started under a slowdown keeps its length after
  the slowdown ends. The user cannot start a move or a turn in the round it
  swings (`BUSY`).
* **Hacker.** At the end of round *j*, after this round's motions, the station
  reports the nearest other robot still in the maze, by straight-line
  distance between cells (on a tie, the one with the lower robot number):
  the number of cells it is ahead of the user (negative: behind), to its
  right (negative: left), and its heading relative to the user's (0 the same
  way, 1 a quarter turn right, 2 facing the other way, 3 a quarter turn
  left). A robot in the middle of a
  move counts as in the cell it is leaving. If no other robot is in the maze,
  the answer says so (`found = false`), still with `RESULT_OK`. The answer
  comes with the verdict at the start of round *j* + 1, on its own `H` line,
  and stays readable through `robot_get_hack_report()` until the next one.
  When the hacker's instructions take the whole of round *j* + 1, as at the
  defaults, the robot does not run in it, and the answer (still about the
  end of round *j*) arrives at the start of round *j* + 2.

Every robot that is hit is told nothing about it: it has to notice its
readings or its motions going wrong. Each robot's `used` and `landed` counters
record how often it used each ability and how often one took effect (speaker:
targets; jammer: readings distorted; hammer: hits; hacker: robots found).

## Simultaneous actions

All robots' requests of a round are judged together, against the same
starting state, before anything changes (`s2w_world_play()`):

1. Each robot's ability is judged, then its move, on the state at the start
   of the round. A motion's length is fixed here, by the slowdowns already in
   force. A robot whose hammer is accepted gets `BUSY` for its move.
2. Contested cells are settled as before ([simulator.md](simulator.md)).
3. Robot by robot, in slot order: the jammer's charge for this round if it is
   broadcasting, the accepted ability (charge, cooldown, effects on the
   targets' timers), then the accepted motion.
4. Motions advance; robots that reach the station are finished.
5. Hackers' answers are written, from the positions after step 4.

Abilities change only effect timers that nothing reads until the next round,
so the slot order in step 3 does not change any result. That makes these
cases well defined:

* Two robots that use the same ability on each other in the same round both
  succeed: both hammers hit, both speakers scramble.
* A robot hit by a hammer in the round it starts a move moves at its normal
  speed this time; its next motion is slowed.
* A robot that moves out of speaker range in the round the speaker is used
  is still hit: it was in range at the start of the round.
* A hacker reports where the nearest other robot is after this round's
  motions, including a move that just ended.
* A robot that reaches the station is out of play for every ability from the
  next round on: it cannot be targeted, it is not reported, and its jammer
  stops.

The simulator tests (`tests/simulator/sim_test.cpp`) check each ability, each
verdict, these cases, and 5,000 rounds of random commands, run twice, for the
same result and for the rules above. The match tests run the abilities in
real firmware: two robots face to face hit each other with every ability in
the same rounds, and a control match with harmless settings shows that each
effect starts and ends in exactly the configured rounds (see
`two_robots_sabotage_each_other_in_the_same_rounds`, which sets the abilities
its timeline is written for). `a_hack_that_takes_a_whole_round_skips_the_next_one`
checks that a robot whose hack takes a whole round skips the next one and gets
the verdict and the answer in the round after, run at once or in turn.

## The defaults

The defaults are a starting point for play-testing, not a balance that has
been tested in many matches. What they amount to:

* **Prices against racing.** The example robots spend about 38,000 units a
  round on thinking, reading and moving ([energy.md](energy.md)). One use
  costs what they spend in 5 rounds (the hammer, 205,000) to 29 rounds (the
  hacker, 1,100,000). The jammer is in a class of its own: 30,010,000 for a
  full 30 rounds of broadcasting, what they spend in about 790 rounds.
* **The hacker** takes a whole round of instructions, so its user skips the
  next round, and recharges in 100 rounds. Knowing where the nearest robot
  is makes the other three much more useful.
* **The hammer** needs the robots to be next to each other, so it is cheap
  and recharges fastest, and hurts most: a victim needs 12 rounds per cell
  instead of 4 for 60 rounds. The user is not slowed.
* **The speaker** reaches 5 cells in any direction and blinds the distance
  sensors for 20 rounds, long enough to wreck an explorer's map if it trusts
  every reading.
* **The jammer** misleads the radar only, and costs the most by far: two full
  uses take 60% of a battery.

## Measured: the saboteur against the explorer

The saboteur example against the explorer, default settings (15 × 15, 10%
loops), with the abilities on and then switched off (`--no-abilities`):

| Seed | Explorer arrives (on / off) | Explorer's bumps (on / off) | Saboteur arrives (on / off) | Saboteur's uses | Saboteur's battery left (on) |
|---|---|---|---|---|---|
| 1 | 298 / 259 | 21 / 0 | 439 / 215 | 7 | 17,065,639 |
| 2 | 1,106 / 1,106 | 17 / 0 | 809 / 693 | 7 | 652,687 |
| 3 | 1,348 / 1,202 | 23 / 0 | 641 / 711 | 7 | 8,232,495 |
| 4 | 526 / 477 | 4 / 0 | 479 / 420 | 7 | 15,958,415 |
| 5 | 1,791 / 843 | 30 / 0 | 703 / 657 | 8 | 5,668,933 |

The saboteur wins nine of the ten, because it steers by the radar; with its
abilities on, it loses seed 1. The abilities always cost the explorer bumps,
mostly through the speaker: scrambled readings send it into walls it never
hits otherwise. They cost the saboteur too: each hack takes a round from it,
its route changes with the explorer's, and its two jammer uses take
60,000,000 of its battery, so it arrives with little left (under 1% on
seed 2). Two saboteurs against each other, on seeds 1 to 5, use all four
abilities, and in three of the ten robots the battery ran out before the
station. `the_saboteur_slows_the_explorer_down` checks seed 1.

## Limitations

* The effects are simple rules, not physics. Sound and radio pass through
  walls; signal strength is an inverse square with no walls or reflections;
  the hammer does no lasting damage.
* Robots are not told when they are hit; there is no "health".
* An ability's instructions are taken from the next round's budget rather
  than run as real code, as explained above.
* The hacker reports one robot, the nearest, never all of them.
