# Abilities (Milestone 5)

Besides moving, a robot can use one of four abilities per round to hinder
other robots or find them:

| Ability | What it does | Default energy | Instructions | Cooldown | Lasts |
|---|---|---|---|---|---|
| `SPEAKER` (1) | every other robot within 1,000 mm, in a straight line, reads random distances | 500,000 | 10,000 | 80 rounds | 20 rounds |
| `JAMMER` (2) | broadcasts a signal 4 times as strong as the station's: other robots' radar reads short, pulled toward the jammer | 1,000,000 per round | 10,000 | 100 rounds | 30 rounds |
| `HAMMER` (3) | hits a robot in, or entering, the cell in front: its moves and turns take 3 times as long (a setting can slow the user's too; not by default) | 200,000 | 5,000 | 40 rounds | 60 rounds |
| `HACKER` (4) | the station tells the user where the nearest other robot is, relative to itself, and which way it faces | 1,000,000 | 100,000, a whole round | 100 rounds | one answer |

`ABILITY_NONE` (0) does nothing. Every value is a setting
([configuration.md](configuration.md)), and any ability can be switched off
with `enabled = false`.

## Using one

Firmware calls `robot_use_ability()` ([firmware-sdk.md](firmware-sdk.md)).
Like a move, the request is judged at the end of its round, the verdict comes
at the start of the next in `RobotStatus.ability_result`, and the last
request of a round counts. A robot may move and use an ability in the same
round, but a robot swinging the hammer cannot start a move or a turn.

The world checks each request in this order, and the first rule that fails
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

A refused request (anything but `OK` and `MISSED`) costs nothing and does not
start the cooldown. An accepted one is paid in full when it is accepted; a
battery that cannot cover it gives what is left and shuts down
([energy.md](energy.md)).

## Costs

* **Energy**, from the battery, booked under `abilities`. The jammer instead
  costs `energy_per_round` in every round it broadcasts: 30,000,000 for 30
  rounds at the defaults, almost a third of a battery. It stops broadcasting,
  and costing, once its battery is empty or it has reached the station.
* **Instructions**, taken from the user's budget in the next round (90,000
  ticks instead of 100,000 after a speaker) and charged at the CPU price. They
  stand for a sensor or radio the emulated chip does not have, so the
  firmware does not run them; it simply has less time. If they take the whole
  round, as the hacker's do, the firmware does not run in it: the verdict, the
  hacker's answer and any readings wait for the round after, and
  `RobotStatus.round` goes up by two. A motion under way carries on. A match
  refuses settings in which an enabled ability's instructions exceed the
  round's budget.
* **Cooldown**: used in round *j*, usable again in round *j* +
  `cooldown_rounds`.

## Effects

A request made in round *j* is judged on the state at the start of round *j*,
like a move, and an effect lasting *n* rounds is in force in rounds *j* + 1 to
*j* + *n*.

* **Speaker.** Every other robot still in the maze whose cell centre is
  within `range_mm` of the user's, in a straight line through walls, is
  scrambled: in the readings it takes for *n* rounds, each distance sensor
  reads a random distance from 0 to `distance_range_mm`. The radar is not
  affected. A second speaker extends the effect rather than adding to it. The
  random distances come from a stream of their own, and the ordinary noise is
  drawn as usual, so later noise does not shift.
* **Jammer.** For *n* rounds every other robot's radar hears the jammer's
  signal added to the station's. Each falls with the square of the distance,
  so a robot *d_s* from the station and *d_j* from a jammer of
  `signal_percent` *p* reads *d* = 10 · *d_s* · *d_j* / √(100 · *d_j*² + *p* ·
  *d_s*²), the distance at which the station alone would be as loud. That is
  always shorter than *d_s*, and near the jammer about *d_j* · √(100 / *p*):
  half the distance to the jammer at the defaults. Two jammers apply one after
  the other. The jammer's own radar is not affected, and `radar_range_mm`
  applies to the result, so a jammed robot can hear a "station" it is out of
  range of.
* **Hammer.** The user must stand still. The target is a robot in, or moving
  into, the cell in front through an open passage, unless that cell is the
  station. For *n* rounds every move or turn the victim starts takes
  `victim_slowdown_percent` % longer, and the user's take
  `user_slowdown_percent` % longer (0 by default) even on a miss. The two add
  up for a robot that is both: at 25% for the user, a quarter turn takes 2 ×
  (100 + 200 + 25) / 100 = 6.5, rounded up to 7 rounds. A motion's length is
  fixed when it starts and is kept to the end.
* **Hacker.** After round *j*'s motions, the station reports the nearest
  other robot still in the maze, by straight-line distance between cells (on
  a tie, the lower robot number): how many cells ahead of the user it is
  (negative: behind), how many to its right (negative: left), and its heading
  relative to the user's (0 the same way, 1 a quarter turn right, 2 opposite,
  3 a quarter turn left). A robot mid-move counts in the cell it is leaving.
  With nobody else in the maze the answer is `found = false`, still `OK`. It
  arrives with the verdict on an `H` line and stays readable through
  `robot_get_hack_report()` until the next one.

A robot is never told it was hit; it has to notice its readings or motions
going wrong. Each robot's `used` and `landed` counters record how often it
used each ability and how often one took effect (speaker: targets; jammer:
readings distorted; hammer: hits; hacker: robots found).

## Simultaneous actions

`s2w_world_play()` judges every request of a round against the same starting
state, before anything changes:

1. Each robot's ability is judged, then its move. A motion's length is fixed
   here, by the slowdowns already in force. A robot whose hammer is accepted
   gets `BUSY` for its move.
2. Contested cells are settled ([simulator.md](simulator.md#robots-meeting)).
3. Robot by robot, in slot order: the jammer's charge if it is broadcasting,
   the accepted ability, then the accepted motion.
4. Motions advance; robots that reach the station finish.
5. Hackers' answers are written from the positions after step 4.

Abilities change only effect timers that nothing reads until the next round,
so the order in step 3 changes no result. So two robots using the same
ability on each other both succeed; a robot hammered as it starts a move
moves at normal speed this time; a robot that leaves speaker range that round
is still hit; a hacker sees a move that just ended; and a robot that reaches
the station is out of play for every ability from the next round on.

The simulator tests check each ability, each verdict, these cases, and 5,000
rounds of random commands run twice. The match tests run the abilities in real
firmware: two robots face to face hit each other with every ability in the
same rounds, and each effect starts and ends in exactly the configured rounds
(`two_robots_sabotage_each_other_in_the_same_rounds`).
`a_hack_that_takes_a_whole_round_skips_the_next_one` checks the skipped round.

## The defaults

A starting point for play-testing, not a balance tested over many matches;
`s2w-abilities` can test it ([ability-analysis.md](ability-analysis.md)).
The example robots spend about 38,000 units a round ([energy.md](energy.md)),
so one use costs what they spend in 5 rounds (the hammer, 205,000) to 29 (the
hacker, 1,100,000). The jammer is in a class of its own: a full 30 rounds cost
about 790 rounds' worth, and two uses take 60% of a battery.

* **The hacker** takes a whole round and recharges in 100, but knowing where
  the nearest robot is makes the other three far more useful.
* **The hammer** needs the robots side by side, so it is cheap and recharges
  fastest, and it hurts most: a victim needs 12 rounds a cell instead of 4,
  for 60 rounds.
* **The speaker** reaches 5 cells in any direction and blinds the distance
  sensors for 20 rounds, long enough to wreck an explorer's map if it trusts
  every reading.

## Measured: the saboteur against the explorer

Default settings (15 × 15, 10% loops), with the abilities on, then off
(`--no-abilities`):

| Seed | Explorer arrives (on / off) | Explorer's bumps (on / off) | Saboteur arrives (on / off) | Saboteur's uses | Saboteur's battery left (on) |
|---|---|---|---|---|---|
| 1 | 298 / 259 | 21 / 0 | 439 / 215 | 7 | 17,065,639 |
| 2 | 1,106 / 1,106 | 17 / 0 | 809 / 693 | 7 | 652,687 |
| 3 | 1,348 / 1,202 | 23 / 0 | 641 / 711 | 7 | 8,232,495 |
| 4 | 526 / 477 | 4 / 0 | 479 / 420 | 7 | 15,958,415 |
| 5 | 1,791 / 843 | 30 / 0 | 703 / 657 | 8 | 5,668,933 |

The saboteur steers by the radar and wins nine of the ten; with its abilities
on, it loses seed 1. The abilities always cost the explorer bumps, mostly
through the speaker, but they cost the saboteur too: each hack takes a round,
and its two jammer uses take 60,000,000 of its battery. Two saboteurs against
each other on seeds 1 to 5 ran out of battery in three of the ten robot runs.
`the_saboteur_slows_the_explorer_down` checks seed 1.

## Is an ability overused?

`s2w-abilities` reads many replays and reports how robots used each ability
and whether they win clearly more often in the matches in which they use it,
each robot compared with itself. [ability-analysis.md](ability-analysis.md)
explains how to run it, read its report and switch an ability off for a fair
comparison. Over 120 matches of the example robots, no ability is overused,
and the jammer costs the saboteur more than it gains.

The limits of these rules are listed in
[limitations.md](limitations.md#abilities).
