# Finding an overused ability

`s2w-abilities` reads recorded matches and asks two questions of each
ability: how much was it used, and did robots win clearly more often when
they used it? An ability that wins matches for whoever uses it is too cheap,
too strong or recharges too fast; its settings
([configuration.md](configuration.md#keys)) are where to change that.

## In short

```bash
build/competition/s2w-tournament robots.txt --out results/ --seeds 10
build/competition/s2w-abilities results/
```

The first command plays every pair of robots on ten random mazes
([tournament.md](tournament.md)). The second reads every replay in the folder
and prints a report, 120 matches in about half a second.

A robot that always uses an ability has no matches without it to compare
with. A second tournament with the ability switched off settles that
([With and without](#with-and-without)).

## What it reads

```
s2w-abilities [--margin POINTS] REPLAY.jsonl|FOLDER ...
```

* **Replays** from `s2w-match --record` ([replay.md](replay.md)) or a
  tournament. Folders are searched for `.jsonl` files, subfolders included;
  links to folders are not followed.
* **Finished matches only.** A replay cut short, unreadable or contradicting
  itself is named and left out.
* **Each match once.** A match is known by its settings, firmware and result,
  so a copied folder, or a replay and its tournament, count it once.
* **Other files are skipped** in folders, such as a tournament's
  `results.jsonl`. A file named on the command line that is not a replay is
  reported as unreadable.

Robots are told apart by name, firmware (its SHA-256) and the number of
robots in the match. A robot whose firmware changed, or that played in
matches of three as well as two, counts as two robots.

| Option | Default | |
|---|---|---|
| `--margin POINTS` | 10 | how many points more a robot must win when using an ability for it to be called overused ([The margin](#the-margin)) |
| `--help` | | the usage |

The exit status is:

* 0 when everything was read;
* 1 when a replay was cut short or unreadable, or a path does not exist (the
  report leaves them out);
* 2 when no finished replay was read or the command line is wrong.

## Reading the report

The examples are from a tournament of the saboteur, the explorer and the
wall follower on seeds 1 to 10, at the default settings. The report starts
with what was read:

```
60 matches.
120 robots' matches, in matches of 2 robots.
```

A *robot's match* is one robot in one match, so 60 matches of two robots make
120. The tables count robots' matches.

### Use

```
           robots'   used   uses per   share    of the   asked while   landed
ability    matches     in      match  of uses     most       cooling  per use
speaker        120    28%       0.62      26%       5%            0%     0.99
jammer         120    28%       0.57      23%       6%            0%    30.00
hammer         120     8%       0.09       4%       0%            0%     0.91
hacker         120    33%       1.13      47%      11%            0%     0.89
```

| Column | |
|---|---|
| robots' matches | those with the ability switched on, whether the robot used it or not |
| used in | the share of them in which it was used at least once |
| uses per match | accepted uses per robot's match; refused requests do not count |
| share of uses | its share of the uses of all four abilities |
| of the most | its uses as a share of the most its cooldown allowed in the rounds the robots spent in the maze: near 100% means it was used whenever it was ready |
| asked while cooling | the share of requests refused because it was still cooling down: a high share means the firmware asks without checking |
| landed per use | how often a use took effect ([abilities.md](abilities.md#effects)): robots reached by the speaker or hit by the hammer, radar readings distorted by the jammer, robots found by the hacker |

Only the saboteur uses abilities here, so the speaker's 28% is 34 of its 40
matches, out of all 120. The jammer lands 30 times per use because it
distorts the opponent's radar in each of its 30 rounds. This table flags
nothing: an ability can be popular without being overused.

### Wins when used

```
                   not                      95%
ability    used   used   (off)  difference  interval         verdict
speaker      34      6     (0)        +6.9  -32.8 to +46.6   too few matches to tell
jammer       34      6     (0)        +6.9  -32.8 to +46.6   too few matches to tell
hammer       10     30     (0)       -16.7  -49.0 to +15.7   no clear difference
hacker        0      0     (0)           -  -                cannot tell: each robot used it always or never
```

For each robot, the tool takes its win rate when it used the ability, less
its rate when it did not. The `difference` is the mean over the robots that
did both, each weighted by used × unused ÷ (used + unused), so robots with
many matches both ways count most. A win scores 1, a loss 0, and a draw among
*k* robots 1/*k* each; when nobody arrives, all the robots draw. Differences
are in percentage points: +10.0 means 10 more wins in 100 matches.

| Column | |
|---|---|
| used | robots' matches in which the ability was used, of robots that also went without it |
| not used | those robots' matches in which it was not used |
| (off) | how many of those had it switched off |
| difference | as above |
| 95% interval | where the difference probably lies; it narrows as matches are added |
| verdict | below |

| Verdict | When |
|---|---|
| `OVERUSED: wins more when used` | the difference is at least the margin (10 points) and its interval lies above 0 |
| `wins less when used` | the same, below 0 |
| `no clear difference` | otherwise |
| `too few matches to tell` | fewer than 10 robots' matches with it, or without it, among the robots that did both |
| `cannot tell: each robot used it always or never` | no robot both used it and went without |
| `never used` | no robot used it |
| `switched off in every match` | |

The speaker and the jammer share a row because the saboteur used both in the
same 34 matches. It won 74% of those and 67% of the other 6. One tournament
cannot tell the two apart, and 6 matches are too few to tell anything. The
hacker was used in every match, so there is nothing to compare it with.

### By robot

```
robot    ability  used in               won using   won not  difference
saboteur speaker  34 of 40                    74%       67%        +6.9
saboteur jammer   34 of 40                    74%       67%        +6.9
saboteur hammer   10 of 40                    60%       77%       -16.7
saboteur hacker   40 of 40                    72%         -           -
```

This is the same comparison, one row for each robot and each ability it
used. `used in` adds `(N off)` when the ability was switched off in N
matches. A robot whose name is shared with other firmware is shown as its
name, `@` and the first 8 digits of its SHA-256. With matches of different
sizes, a `robots` column gives each row's size.

## With and without

A match with an ability switched off counts as one in which the robot did not
use it. The fair test therefore plays the same robots on the same mazes
twice, once with the ability switched off, and reads both tournaments
together:

1. Write a settings file that switches the ability off, `jammer-off.toml`:

   ```toml
   [jammer]
   enabled = false
   ```

   If the first tournament used a settings file, copy it and add only these
   lines.

2. Play the same robots on the same seeds twice, each into its own folder.
   `--first-seed` fixes the seeds, which are otherwise random:

   ```bash
   build/competition/s2w-tournament robots.txt --out on/ --seeds 10 \
       --first-seed 1
   build/competition/s2w-tournament robots.txt --out jammer-off/ --seeds 10 \
       --first-seed 1 --config jammer-off.toml
   ```

   With three robots each is 60 matches, about 2 minutes with `--jobs 6` on
   8 cores.

3. Read both folders:

   ```bash
   build/competition/s2w-abilities on/ jammer-off/
   ```

```
                   not                      95%
ability    used   used   (off)  difference  interval         verdict
speaker      68     12     (0)       +11.3  -15.1 to +37.6   no clear difference
jammer       34     46    (40)        -4.7  -23.8 to +14.3   no clear difference
hammer       22     58     (0)        -4.9  -26.0 to +16.3   no clear difference
hacker        0      0     (0)           -  -                cannot tell: each robot used it always or never

robot    ability  used in               won using   won not  difference
saboteur speaker  68 of 80                    78%       67%       +11.3
saboteur jammer   34 of 80 (40 off)           74%       78%        -4.7
saboteur hammer   22 of 80                    73%       78%        -4.9
saboteur hacker   80 of 80                    76%         -           -
```

The jammer now has 46 matches without it, 40 of them switched off, and the
saboteur won slightly more of those than of the matches it jammed in. The
speaker is now told apart from it, because in the second tournament the
saboteur used the speaker without the jammer. No ability is overused.

The standings show the rest. Without the jammer the saboteur won 32 of 40
matches instead of 29, and reached the station in all 40 instead of 35. It
also used 35 million units of energy a match instead of 80 million. The
jammer costs its user more than it gains.

Switch off one ability per tournament: two switched off together are missing
from the same matches, and cannot be told apart. To test all four, play a
tournament for each and read them all together:

```bash
build/competition/s2w-abilities on/ speaker-off/ jammer-off/ hammer-off/ \
    hacker-off/
```

## The margin

An ability is called overused only when the difference is at least the
margin and its whole interval lies above 0. The interval stops a large
difference over a few matches from counting, and the margin a small one over
thousands. For example, winning 55% of 1,000 matches with an ability and 50%
of 1,000 without shows +5.0, with an interval of +0.6 to +9.4. That is
`no clear difference` at the default margin, and `OVERUSED` with
`--margin 4`.

`--margin` takes points, more than 0 and at most 100, fractions allowed. The
same margin, below 0, decides `wins less when used`.

## When it cannot tell

| Verdict | Then |
|---|---|
| `too few matches to tell` | play more seeds (each adds *n*(*n* − 1) matches for *n* robots), or a tournament with the ability switched off |
| `cannot tell: each robot used it always or never` | play a tournament with the ability switched off |
| `never used` | nothing to judge: none of these robots asks for it |
| `switched off in every match` | read a tournament with it switched on |

| Message | Meaning |
|---|---|
| `FILE: cut short, with no end line` | the match was stopped before it ended; left out, exit status 1 |
| `FILE: not a replay` | a file named on the command line is not a replay; left out, exit status 1 |
| `FILE, line N: ...` | the replay is malformed or contradicts itself at that line; left out, exit status 1 |
| `no finished replay was read` | there is nothing to report; exit status 2 |

## What a result means

* **Each robot is compared only with itself.** Otherwise a strong robot that
  always uses an ability, against weak ones that never do, would make the
  ability look strong.
* **A difference is an association, not a cause.** Robots choose when to use
  an ability: one that falls behind plays more rounds, and so has more
  chances to use one. Switching the ability off comes closest to comparing
  like with like.
* **The interval is approximate.** It is a normal approximation that treats
  matches as independent, though matches on the same maze or against the
  same robot are not quite. Read it as a guide, above all with few matches.
* **The verdict is about these robots,** not about how well a better robot
  could use the ability. Tournaments play two robots a match, and a crowded
  match may favour other abilities.

The limits are also listed in [limitations.md](limitations.md#abilities).

## The code

* `competition/include/s2w/match/ability_stats.h` reads the replays and makes
  the report; the tool is `competition/tools/s2w_abilities.cpp`.
* `tests/replay/replay_test.cpp` checks the reading on a hand-written replay.
  It also checks the verdicts on made-up matches, among them a strong robot
  that always uses an ability against a weak one that never does.
* `tests/replay/tournament_test.sh` reads a tournament twice over and checks
  that each match counts once.
