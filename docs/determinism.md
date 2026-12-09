# Determinism: what was tested

## Claim

With the same QEMU build, flash image, seed, shift, sequence of budgets and
sequence of UART1 inputs, every report is identical: virtual time,
instructions executed, reset count, UART1 output and console output.

The same holds for whole matches: with the same firmware, settings and seed,
every round's report from every robot, every battery level and the final world
are identical, whether the robots of a round run at once or one after another.

This is an **observation from testing on one machine** (x86-64, 8 threads,
NixOS), not a proof.

## Tests (`ctest`)

| Test | What must be identical |
|---|---|
| `preemptive_workload_is_reproducible_under_host_noise` | three tasks racing on unlocked state, with a periodic timer and RNG; run quietly, repeated, with random host delays, and with every core busy |
| `guest_reboot_is_reproducible` | two software reboots, 9 runs, some under load |
| `power_cycle_gives_an_identical_fresh_chip` | boot before and after a power cycle |
| `flash_writes_last_a_match_but_never_leak_into_the_next` | NVS writes across reboot and power cycle |
| `output_flood_is_bounded_and_reproducible` | truncated output |
| `hardware_rng_follows_the_seed` | `esp_random()` values |
| `instruction_count_matches_independent_plugin` | reported count equals a TCG plugin's count exactly |
| `emulators_running_at_once_do_not_affect_each_other` | two guests running together, waited for in alternating order, against one alone |
| `firmware_match_is_reproducible` | a one-robot match, twice |
| `two_robot_matches_are_the_same_run_at_once_or_in_turn` | a two-robot race run in turn, then twice at once: both robots' reports, batteries and the world |
| `an_opponent_affects_a_robot_only_through_the_world` | a robot's rounds against an opponent that burns its whole budget and against one that idles |
| `each_robot_gets_its_own_random_numbers` | each robot's `esp_random()` across repeats, slots and seeds |
| `two_robots_sabotage_each_other_in_the_same_rounds` | two robots using every ability on each other, run at once and in turn |
| `eight_robot_matches_are_the_same_run_at_once_or_in_turn` | eight robots of three kinds in one maze, using abilities, run in turn and at once: every robot's reports, batteries and the world |
| `the_saboteur_slows_the_explorer_down` | the saboteur against the explorer, run at once and in turn |
| `a_recorded_match_plays_again_the_same` (replay) | a recorded match played again from its replay: every line, byte for byte |
| `a_match_of_four_robots_records_and_plays_again_the_same` (replay) | the same with four robots |
| `tournament_from_end_to_end` (replay) | a 12-match tournament played with 1 and with 4 matches at once, and one stopped and resumed: every file |
| `random_commands_keep_the_rules_and_repeat_exactly` (simulator) | 5,000 rounds of random moves and abilities, twice: every verdict and the world |

## The race that single test runs missed

The suite passed when run once, but failed when repeated in parallel. The
cause was problem 3 in [qemu-research.md](qemu-research.md): idle time skipped
from a stale instruction count. `tests/stress/determinism_stress.cpp`
measures the rate by running two workloads many times at once and comparing
each run with a first one. A race like this is likelier on a loaded machine,
hence the many emulators.

| QEMU build | Parallel | Rounds per run | Runs that diverged |
|---|---|---|---|
| before the fix | 16 | 130 | 1 of 400 |
| before the fix | 24 | 600 | 25 of 800 |
| with the fix | 24 | 600 | 0 of 1200 |
| with the fix | 12 | 2000 | 0 of 96 |

## Robots at once

`tests/stress/match_stress.cpp` plays one match many times, several at once,
and compares each with a reference played with the robots in turn. The match
is the explorer against the wall follower (`race`, 9 × 9, no loops), two
saboteurs using all four abilities (`sabotage`, 9 × 9 with loops), or eight
robots, three saboteurs among explorers and wall followers (`crowd`, 11 × 11
with loops). Each match runs one QEMU per robot at once, so 8 two-robot
matches keep 16 busy on the 8-thread machine, and 3 crowds 24.

| Match | Seed | Matches at once | Rounds per match | Matches that differed |
|---|---|---|---|---|
| race | 2 | 8 | 353 | 0 of 400 |
| race | 7 | 12 | 580 | 0 of 200 |
| race (Milestone 5 build) | 2 | 8 | 353 | 0 of 160 |
| sabotage | 2 | 8 | 385 | 0 of 160 |
| sabotage | 7 | 12 | 696 | 0 of 120 |
| sabotage, a hack takes a whole round | 2 | 8 | 429 | 0 of 160 |
| sabotage, after the change to any number of robots | 2 | 8 | 429 | 0 of 160 |
| crowd | 2 | 2 | 1,226 | 0 of 24 |
| crowd | 2 | 3 | 1,226 | 0 of 80 |
| crowd | 7 | 2 | 2,000 (the limit) | 0 of 40 |

Abilities change the next round's budget, so the sabotage runs also cover
rounds of different lengths, and with a whole-round hack, skipped rounds. The
crowds add contested cells among many robots, and the hacker choosing the
nearest of them.

## What this does not establish

* Zero failures in 1200 runs still allows a failure rate of up to about 0.25%
  at 95% confidence for this kind of workload.
* Little comparison across machines. QEMU built on four distributions with
  different compilers (NixOS, Fedora 45, Ubuntu 22.04, Alpine) gave identical
  instruction counts for the boot, the plugin test and the same `s2w-emu`
  input, but their full traces were not compared, and all ran on one CPU.
* DMA, the crypto accelerators and TWAI were never exercised.
* The wait added before flash cache refills is a precaution; no failure was
  provoked without it.
* Matches were stressed in three set-ups only: the explorer against the wall
  follower, two saboteurs, and crowds of eight. A firmware that does more in
  each round, or reboots, has only been repeated in the ordinary tests.

## If a divergence appears later

A ranked result does not rest on a single run. A replay records, for every
round, each robot's budget, the digest of its emulator's report
(`s2w_round_digest()`: UART output, instruction count and random numbers),
what it asked for, what the world did, and the world's digest
([replay.md](replay.md)). `s2w-tournament` plays every match again from its
replay and compares every line; a match that differs is void, reported with
the first line and value that differ, and its replay is kept
([tournament.md](tournament.md)). This detects a divergence but does not
repair one; running the tournament again replays the void match.

If divergences persist, the next suspect is the remaining host-clock
dependence: QEMU still splits execution slices at host-timer deadlines, which
strict mode could stop. With exact accounting the split should not be visible
to the guest, and no test has shown otherwise.
