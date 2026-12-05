# Tournaments and the leaderboard

`s2w-tournament` plays every pair of robots against each other, records and
checks every match, ranks the robots, and writes a standings page that links
to every match's replay.

## Running one

List the robots in a text file, one per line: a name, then the path to its
firmware. A relative path is relative to the file; `#` starts a comment.

```
# robots.txt
saboteur       firmware/examples/saboteur/build/saboteur.elf
explorer       firmware/examples/explorer/build/explorer.elf
wall-follower  firmware/examples/wall_follower/build/wall_follower.elf
```

Names are 1 to 32 letters, digits, `-`, `_` or `.`. Then:

```bash
build/competition/s2w-tournament robots.txt --out results/
```

| Option | Default | |
|---|---|---|
| `--out DIR` | | where everything goes (required) |
| `--config FILE` | the built-in defaults | the match settings ([configuration.md](configuration.md)); the seed is set per match |
| `--seeds N` | 5 | mazes each pair plays on |
| `--first-seed S` | 1 | the first maze's seed; the others are S+1, S+2, ... |
| `--jobs N` | half the processors | matches played at once |
| `--console N` | 2048 | bytes of each robot's console kept per round in replays |
| `--no-verify` | | do not play each match a second time to check it |
| `--no-sandbox` | | run QEMU without bubblewrap |

It prints each match as it ends and the standings at the end:

```
place  robot          played   won  drawn  lost  points  arrivals  mean arrival  mean energy used
    1  saboteur            4     4      0     0      12         4         338.8        24,948,559
    2  explorer            4     2      0     2       6         4         337.5        13,508,787
    3  wall-follower       4     0      0     4       0         0             -        70,496,778
```

Open `results/index.html` in a browser for the leaderboard: the standings,
a head-to-head table of the points each robot took from each other one, and
every match with its result and a link to watch it ([replay.md](replay.md)).

## The schedule

Every pair meets on every seed twice, once in each starting slot. On a seed
the two starts are equally far from the station, but they are not the same
place, so each robot gets each start once. With *n* robots and *s* seeds that
is *n*(*n* − 1)·*s* matches: 60 for 4 robots on 5 seeds. Matches are numbered
seed by seed: on the first seed, robots 1 and 2 in both orders, then 1 and 3,
and so on, in the entrants file's order.

## The ranking

| | |
|---|---|
| a win | 3 points |
| a draw | 1 point |
| a loss | 0 points |

Who wins a match is decided by the rule in [replay.md](replay.md#who-wins):
the first to reach the station, or else the one with the shorter path left.
Robots level on points are ordered by:

1. more arrivals at the station;
2. the earlier mean round of arrival, over the matches in which they arrived;
3. the lower mean energy used per match (with the same battery for everyone,
   the same as more energy left);
4. the name, so the order is never left to chance.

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

Replays name the firmware as `../firmware/NAME.elf`, so the folder can be
moved or archived as a whole and every replay still checks with
`s2w-replay --verify`.

A line of `results.jsonl`:

```json
{"match":1,"seed":1,"robots":["saboteur","explorer"],"rounds":297,"winner":0,
 "reason":"arrived first","finished":[215,297],"path_left":[0,0],
 "energy_used":[18109065,12091962],"world":"4627df35db321449",
 "replay":"matches/0001-saboteur-explorer-s1.jsonl"}
```

(one line in the file). `winner` is a slot, or -1 for a draw.

## Checking, void matches and resuming

Unless `--no-verify` is given, every match is played a second time from its
replay, as `s2w-replay --verify` does, before it counts. That doubles the time
a tournament takes. A match that comes out differently is reported, with the
first line that differs, and does not count. Its replay is kept for diagnosis
as `matches/NNNN-ROBOT0-ROBOT1-sSEED-diverged.jsonl`, which
`s2w-replay --verify` and the viewer read like any other replay. If the same
match diverges again later, the newer replay replaces it.

A match is **void** when it could not be played to the end (an emulator
failed) or when its check failed. A void match is not written to
`results.jsonl`, the command exits with status 1, and the leaderboard lists it.

Running the same command again finishes the tournament: it checks that
`results/` holds the same tournament (the same robots in the same order, the
same firmware, seeds, settings and console limit; anything else is refused)
and plays only the matches not yet in `results.jsonl`, void ones included. A
tournament stopped part way through, by Ctrl-C or a crash, is resumed the same
way: a results line cut short is dropped and its match played again. Because
every match is reproducible, the finished folder is the same, file for file,
as one played in one go; only a kept `-diverged.jsonl` replay is extra.

`--standings results/` ranks the robots again from `results.jsonl` and
rewrites `standings.txt` and `index.html`, without playing anything.

## Reproducibility

A tournament is a list of independent matches, each reproducible
([determinism.md](determinism.md)), and its results are written in schedule
order whatever order the matches finish in. `tests/replay/tournament_test.sh`
plays a 12-match tournament with 1 and with 4 matches at once and compares the
two folders byte for byte (replays, pages, results and standings). It also
stops one after five matches, resumes it, and compares again.

## The code

* `competition/include/s2w/match/tournament.h`: the schedule, the entrants
  file, results lines, the standings and the leaderboard's data.
* `competition/tools/s2w_tournament.cpp`: the runner. Worker threads each
  play one match at a time; a lock guards the queue and the results file.
