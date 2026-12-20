# Tournaments and the leaderboard

`s2w-tournament` plays every pair of robots against each other, records and
checks every match, ranks the robots and writes a leaderboard page linking to
every replay.

## Running one

List the robots in a text file, one per line: a name (1 to 32 letters,
digits, `-`, `_` or `.`), then its firmware's path, relative to the file.
`#` starts a comment.

```
# robots.txt
saboteur       firmware/examples/saboteur/build/saboteur.elf
explorer       firmware/examples/explorer/build/explorer.elf
wall-follower  firmware/examples/wall_follower/build/wall_follower.elf
```

```bash
build/competition/s2w-tournament robots.txt --out results/
```

| Option | Default | |
|---|---|---|
| `--out DIR` | | where everything goes (required) |
| `--config FILE` | the built-in defaults | the match settings ([configuration.md](configuration.md)); the seed is set per match |
| `--seeds N` | 5 | mazes each pair plays on, 1 to 1000, with random seeds |
| `--first-seed S` | | play on seeds S, S+1, S+2, ... instead of random ones, the last at most 2^63 − 1 |
| `--jobs N` | half the processors | matches played at once |
| `--console N` | 2048 | bytes of each robot's console kept per round in replays |
| `--no-verify` | | do not play each match a second time to check it |
| `--no-sandbox` | | run QEMU without bubblewrap |

It prints each match as it ends, then the standings:

```
place  robot          played   won  drawn  lost  points  arrivals  mean arrival  mean energy used
    1  saboteur            4     4      0     0      12         4         338.8        24,948,559
    2  explorer            4     2      0     2       6         4         337.5        13,508,787
    3  wall-follower       4     0      0     4       0         0             -        70,496,778
```

`results/index.html` is the leaderboard: the standings, a head-to-head table
of points, and every match with a link to watch it ([replay.md](replay.md)).

## The schedule

Every pair meets on every seed twice, once in each starting slot, so each
robot gets each start once. *n* robots on *s* seeds play *n*(*n* − 1)·*s*
matches (60 for 4 robots on 5 seeds), numbered seed by seed in the order of
the robots file.

The seeds are drawn at random when a tournament starts, all different and
below 2^32, and kept in its `tournament.txt`. Each new folder therefore has
new mazes, and nobody can tune a robot to them beforehand. To play the same
mazes in two folders, give both the same `--first-seed` and `--seeds`.

## The ranking

A win is worth 3 points, a draw 1 and a loss 0
([who wins](replay.md#who-wins)). Robots level on points are ordered by:

1. more arrivals;
2. the earlier mean arrival round;
3. the lower mean energy used per match;
4. the name.

## What it writes

```
results/
  tournament.txt   the seeds, the console limit, each robot's name and SHA-256
  settings.toml    the match settings
  firmware/        a copy of each robot's firmware, as NAME.elf
  matches/         NNNN-ROBOT0-ROBOT1-sSEED.jsonl, the replays, and .html pages
  results.jsonl    one line per match, in schedule order
  standings.txt    the standings, as printed
  index.html       the leaderboard
```

Replays name their firmware as `../firmware/NAME.elf`. The folder can
therefore be moved as a whole, and every replay still checks with
`s2w-replay --verify`. `s2w-abilities results/` reads them all
([ability-analysis.md](ability-analysis.md)). A line of `results.jsonl`:

```json
{"match":1,"seed":1,"robots":["saboteur","explorer"],"rounds":297,"winner":0,
 "reason":"arrived first","finished":[215,297],"path_left":[0,0],
 "energy_used":[18109065,12091962],"world":"4627df35db321449",
 "replay":"matches/0001-saboteur-explorer-s1.jsonl"}
```

## Checking, void matches and resuming

Unless `--no-verify` is given, every match is played a second time from its
replay before it counts, which doubles the time. A match that comes out
differently does not count; its replay is kept as `...-diverged.jsonl`.

A match is **void** when an emulator failed or its check failed. It is left
out of `results.jsonl` and listed on the leaderboard, and the command exits
with status 1.

Running the same command again finishes the tournament. It first checks that
the folder holds the same tournament: the same robots in the same order,
firmware, seeds, settings and console limit. It then plays only the matches
not yet recorded, void ones included. A tournament stopped by Ctrl-C or a
crash resumes the same way, on the random seeds it drew at first. The finished
folder is the same, file for file, as one played in one go, apart from any
kept `-diverged.jsonl` replay.

`--standings results/` ranks again from `results.jsonl` and rewrites
`standings.txt` and `index.html`, without playing anything.

## Reproducibility

Results are written in schedule order, whatever order matches finish in.
`tests/replay/tournament_test.sh` plays a 12-match tournament with 1 and then
4 matches at once, and compares the two folders byte for byte. It then stops
one after five matches, resumes it and compares again. Two more tournaments,
on random seeds, must draw different ones and keep them when resumed
([determinism.md](determinism.md)).

## The code

* `competition/include/s2w/match/tournament.h` has the schedule, the robots
  file, results lines, the standings and the leaderboard's data.
* `competition/tools/s2w_tournament.cpp` runs it. Worker threads each play one
  match at a time, and a lock guards the queue, each match's state and the
  results file.
