# Running a competition

Everything is done with one tool, `build/competition/s2w`:

| Command | What it does |
|---|---|
| `s2w --match --elf A.elf [--elf B.elf]` | plays one match |
| `s2w robots.txt --out DIR` | plays a tournament, or finishes one |
| `s2w --out DIR [--out DIR ...]` | finishes the tournaments already in those folders, or ranks them again |
| `s2w --viewer FILE` | writes the viewer alone, to drop replays on |

`s2w --help` lists every option. Showing matches in 3D has its own tool,
`s2w-webots` ([Watching in 3D](#watching-in-3d-with-webots)).

## One match

```bash
./build/competition/s2w --match --elf a.elf --elf b.elf --seed 1 --record match.jsonl --html match.html
```

| Option | |
|---|---|
| `--elf FILE` | a robot's firmware, once per robot, in slot order: one or two (up to eight) |
| `--seed N` | which maze; without it, one from the time |
| `--config FILE` | the settings ([Settings](#settings)) |
| `--record FILE` | write the replay, a JSON Lines file, as the match is played |
| `--html FILE` | write a page that replays the match in a browser |
| `--trace` | print every line each robot sends and receives |

It prints the maze, what each robot did and who won. The replay is written a
round at a time, so a stopped match leaves it cut short, and Webots can
follow it as it grows.

## A tournament

List the robots in a text file, one per line: a name (up to 32 letters,
digits, `-`, `_` or `.`), then the path to its firmware, relative to the
file. `#` starts a comment.

```
# robots.txt
saboteur       firmware/examples/saboteur/build/saboteur.elf
explorer       firmware/examples/explorer/build/explorer.elf
wall-follower  firmware/examples/wall_follower/build/wall_follower.elf
```

```bash
./build/competition/s2w robots.txt --out results/
```

| Option | Default | |
|---|---|---|
| `--out DIR` | | where everything goes |
| `--allerretour N` | 5 | how many mazes each pair plays on, 1 to 1,000 |
| `--seed N` | the time | what the mazes are drawn from |
| `--config FILE` | `configs/default.toml` | the settings |
| `--balence` | | then report on the abilities ([Is an ability too strong?](#is-an-ability-too-strong)) |
| `--jobs N` | half the processors | matches played at once |

It prints each match as it ends, then the standings. `results/index.html` is
the leaderboard: the standings, a table of who beat whom, and every match,
to watch.

**The schedule.** Every pair meets on every maze twice, there and back
(*aller-retour*): once from each start, so neither gets the better one. With
*n* robots and `--allerretour N`, that is *n*(*n* − 1) × *N* matches: 60 for
4 robots on 5 mazes, and at most 1,000,000.

**The mazes** are drawn when the tournament starts, from `--seed`, or from
the time without it. The same `--seed` and `--allerretour` give the same
mazes. Without `--seed`, each tournament gets new ones, so nobody can tune a
robot to them beforehand.

**The ranking.** A win scores 3 points and a draw 1. Robots level on points
are ordered by more arrivals, then the earlier mean arrival, then the lower
mean energy used, then the name.

**Checking.** Every match is played a second time from its replay before it
counts, so a tournament takes twice as long as its matches. A match that
comes out differently is *void*: it is listed on the leaderboard, its replay
is kept as `...-diverged.jsonl`, and `s2w` exits with status 1.

**When an emulator fails.** A robot whose emulator dies or hangs is out: it
stands still, and the match goes on. If it fails in the same round both
times, its firmware is to blame and the match counts; if not, the match is
void. A match is also void if every robot's emulator fails at once, since
that is more likely the computer's fault.

**Stopping and resuming.** Ctrl-C stops `s2w` after the round under way and
leaves no temporary files; a second one ends it at once. Run the same
command again after that, a crash or a void match. `s2w` checks that the
folder holds the same tournament (robots, firmware, mazes and settings),
then plays only what is missing; the result is the same, file for file, as a
tournament played in one go. `--out DIR` alone, without the robots file,
does the same with the folder's own robots and settings, and with nothing
left to play, ranks the robots again. Give `--out` several times to finish
several tournaments.

**What it writes:**

```
results/
  index.html       the leaderboard
  standings.txt    the standings, as printed
  results.jsonl    one line per match
  matches/         each match's replay (.jsonl) and page (.html)
  firmware/        a copy of each robot's firmware
  settings.toml    the settings
  tournament.txt   the mazes and robots, to check a resumed tournament against
```

The folder can be moved as a whole. A 2,000-round replay is about 700 KB and
its page 75 KB more, so 60 long matches take about 90 MB.

## Watching

A replay page, from `--html` or a tournament's `matches/`, opens from disk
in any browser, without the network. It shows the maze and the robots
moving, what the abilities did, each robot's battery and requests (more
under Details), the match's events, charts of battery and instructions, and
each robot's console.

* Space plays and pauses, the arrow keys step a round (with Shift, ten), and
  Home and End jump to the start or the end.
* Each robot keeps its colour and its slot number everywhere.
* The page follows the browser's light or dark setting; the button at the
  top right switches it.
* `s2w --viewer viewer.html` writes the viewer alone: drop a replay on it.

**Background pictures.** Put JPEG, PNG or WebP pictures in `tsawer/` at the
top of the repository and build again: each page then shows one at random.
A page looks for `tsawer/` beside itself and in the five folders above it,
so pages written inside the repository find it; elsewhere the background is
a blue sky. `viewer/viewer.html`, opened as it is, keeps its own list of the
pictures, to update by hand.

## Watching in 3D with Webots

[Webots](https://cyberbotics.com/) can show a replay in 3D, follow a match
while it is played, or record it as a movie. It only shows what the replay
says, and decides nothing. It is optional: everything else works without
it.

### Setting it up

You need Webots R2027a or later. Download it into `.deps/`, where the build
looks for it, check it and unpack it:

```bash
mkdir -p .deps/webots-dl .deps/webots-R2027a
```

```bash
curl -L -o .deps/webots-dl/webots-R2027a-x86-64.tar.bz2 https://github.com/cyberbotics/webots/releases/download/R2027a/webots-R2027a-x86-64.tar.bz2
```

```bash
sha256sum .deps/webots-dl/webots-R2027a-x86-64.tar.bz2
```

```bash
tar -xjf .deps/webots-dl/webots-R2027a-x86-64.tar.bz2 -C .deps/webots-R2027a
```

The download is 150 MB, 460 MB unpacked, and its SHA-256 should be
`4212cf2f548e1299337bc861d1034bcdf8aca75b6e7600842f82446b7cf2be53`. To use a
Webots installed elsewhere, set `WEBOTS_HOME`.

On NixOS, run `webots/run-webots.sh --setup` once. Elsewhere, install the
libraries Webots' installation guide lists, and `xvfb` to run it without a
screen. Then configure and build again, so that the build makes the
director, the part that plays replays in Webots:

```bash
cmake -B build && cmake --build build
```

`webots/run-webots.sh --check` says whether Webots can run here.

### Watching a replay

```bash
./build/competition/s2w-webots match.jsonl
```

```bash
webots/run-webots.sh match-webots/worlds/match.wbt
```

`s2w-webots` writes a project folder, `match-webots/` (or `--out DIR`). It
names the replay by its full path, so leave the replay where it is. With the
3D view focused:

| Key | |
|---|---|
| Space | pause or play |
| Left, Right | a round back or on; with Shift, ten |
| Home, End | the start or the end |
| + and − | the speed: 2, 5, 10, 20, 50 or 100 rounds a second |
| R | show or hide the sensor readings |

`--speed N` and `--readings` set how it starts.

### Following a match as it is played

Record a match with `s2w --match ... --record live.jsonl`, and in a second
terminal, started before or after it:

```bash
./build/competition/s2w-webots --follow live.jsonl
```

```bash
webots/run-webots.sh live-webots/worlds/match.wbt
```

Webots shows each round as soon as its line is written, and waits at the
newest one.

### Recording a movie or an animation

```bash
./build/competition/s2w-webots match.jsonl --movie match.mp4
```

```bash
webots/run-webots.sh --batch --mode=fast --minimize match-webots/worlds/match.wbt
```

Webots plays the match once, records it and quits. A movie is a 1280 × 720
MP4 with labels; recording takes about as long as the film with a graphics
card, and far longer without one. `--animation FILE.html` records the 3D
scene for a browser instead, quickly and without rendering (add
`--no-rendering`). An animation has no labels, needs the internet (it loads
Webots' player from cyberbotics.com) and must be served over HTTP, for
example with `python3 -m http.server`.

## Is an ability too strong?

`--balence` reads a tournament's replays and asks, of each ability: how much
was it used, and did robots win clearly more often when they used it?

```bash
./build/competition/s2w robots.txt --out results/ --allerretour 10 --balence
```

The report has three tables. **Use** shows how often each ability was used,
whether robots asked for it while it was cooling down, and how often it took
effect. **Wins when used** compares each robot's win rate in the matches it
used an ability in with its rate in the others, averaged over the robots
that did both, in percentage points. **By robot** shows the same for each
robot and ability. The verdicts:

| Verdict | When |
|---|---|
| `OVERUSED: wins more when used` | at least 10 points more, and the 95% interval lies above 0 |
| `wins less when used` | the same, below 0 |
| `no clear difference` | neither |
| `too few matches to tell` | fewer than 10 matches with it, or without it |
| `cannot tell: each robot used it always or never` | nothing to compare: play a tournament with it switched off |
| `never used`, `switched off in every match` | nothing to judge |

**The fair test** plays the same robots on the same mazes twice, once with
the ability switched off, and reads both tournaments together. Write
`jammer-off.toml`, a copy of your settings, if you use any, with these
lines:

```toml
[jammer]
enabled = false
```

```bash
./build/competition/s2w robots.txt --out on/ --allerretour 10 --seed 1
```

```bash
./build/competition/s2w robots.txt --out jammer-off/ --allerretour 10 --seed 1 --config jammer-off.toml
```

```bash
./build/competition/s2w --out on/ --out jammer-off/ --balence
```

Switch off one ability per tournament: two switched off together cannot be
told apart. A match found in two folders counts once.

Read the verdicts with care. A difference is an association, not a cause: a
robot that falls behind plays for longer, and so has more chances to use an
ability. Each robot is compared only with itself, the interval is
approximate, and the verdict is about these robots, not about what a better
robot could do with the ability.

## Settings

The rules of a match are in a TOML file: `--config FILE`, or else
`configs/default.toml`, which lists every setting at its default, with
comments. A setting left out keeps its default. The seed is the exception:
it comes from `--seed`, and a tournament sets each match's own.

| Table | Key | Default | |
|---|---|---|---|
| `[simulation]` | `instruction_budget_per_round` | 100,000 | ticks per robot per round |
| | `boot_instruction_budget` | 4,000,000 | ticks to boot before round 1 |
| | `maximum_rounds` | 2,000 | the match ends after this round |
| | `icount_shift` | 9 | a tick lasts 2^shift ns; 0 to 10 |
| `[maze]` | `width`, `height` | 15 | in cells, 3 to 255 |
| | `loop_percent` | 10 | the share of walls knocked down to make loops |
| | `start_percent` | 100 | how far the starts are from the station, in % of the furthest possible |
| `[robot]` | `cell_mm` | 200 | 10 to 10,000 |
| | `move_rounds` | 4 | rounds a cell takes |
| | `turn_rounds` | 2 | rounds a quarter turn takes |
| `[sensors]` | `distance_range_mm` | 2,000 | sensors read nothing beyond this |
| | `distance_noise_mm` | 10 | keep it under half a cell |
| | `radar_range_mm` | 0 | 0: the station is heard everywhere |
| | `radar_noise_mm` | 50 | |
| `[energy]` | `initial_battery` | 100,000,000 | 0: no battery |
| | `cpu_energy_per_instruction` | 1 | |
| | `motor_energy_per_move` | 50,000 | per cell |
| | `motor_energy_per_turn` | 25,000 | per quarter turn |
| | `sensor_energy_per_read` | 10,000 | per set of readings |

Each ability has its own table, `[speaker]`, `[jammer]`, `[hammer]` and
`[hacker]`:

| Key | Speaker | Jammer | Hammer | Hacker | |
|---|---|---|---|---|---|
| `enabled` | true | true | true | true | `false` switches it off |
| `energy_per_use` | 500,000 | | 200,000 | 1,000,000 | |
| `energy_per_round` | | 1,000,000 | | | while it lasts |
| `instructions_per_use` | 10,000 | 10,000 | 5,000 | 100,000 | taken from the user's next round, at most a whole round |
| `cooldown_rounds` | 80 | 100 | 40 | 100 | from one use to the next |
| `effect_rounds` | 20 | 30 | 60 | | how long it lasts |
| `range_mm` | 1,000 | | | | in a straight line |
| `signal_percent` | | 400 | | | its strength, in % of the station's |
| `victim_slowdown_percent` | | | 200 | | how much longer the victim's moves take |
| `user_slowdown_percent` | | | 0 | | how much longer the user's take |

A round lasts `instruction_budget_per_round` × 2^`icount_shift` ns: 51.2 ms
by default. Its length cannot be set on its own.

The file may hold only `[table]` headers, `key = value` lines (each key
once), whole numbers (`_` may separate digits), `true` or `false` for
`enabled`, and `#` comments. Anything else, such as an unknown key, a
fraction or a value out of range, is refused with the file, line and reason,
and the file then changes nothing.

## Before you trust a result

* **Run untrusted firmware on a machine you can afford to lose.** QEMU is
  not a hardened security boundary. The sandbox (bubblewrap, plus QEMU's own
  seccomp filter) limits what a compromised QEMU could reach, but it can
  read system folders, nothing limits its processor, memory or disk use, and
  esptool reads each firmware outside it. A hostile firmware could also
  stretch a match of seconds to hours.
* **Repeatability was tested on one machine**, with one build of QEMU. Every
  tournament match is played twice, which catches a match that does not
  repeat, but cannot repair it.
* **Check replays with the same build.** A replay records each firmware's
  SHA-256, but not the QEMU build, its ROMs, the bootloader or the partition
  table.
* **A replay is not signed.** The viewer shows whatever the file says. A
  single match's replay cannot be checked on its own; a tournament checks
  each of its matches.
* **The rules are a game, not physics.** Instructions are counted, not
  cycles. The SHA accelerator finishes in no time, so hashing with it is
  nearly free. Sound and radio pass through walls.
* **The defaults are not tuned.** The prices and the abilities were set by
  hand and tried in a few dozen matches of the example robots, not balanced
  over real competitions.
* **The starts are equally far from the station, not equal.** That is why
  each pair plays from both starts.
* **Tournaments play two robots a match.** Matches of more robots can be
  played only with `--match`, and no rating carries from one tournament to
  the next.
* **Without `--seed`, two tournaments started in the same second get the
  same mazes.**
* **The viewer was tried in Chromium only,** and Webots only on NixOS, with
  an Intel graphics chip and with software rendering.
* **Old files.** Replays and tournament folders from before a match that
  nobody finished became a draw are refused; their pages still open.
