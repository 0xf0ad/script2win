# Replays and the viewer

A match can be recorded to a **replay**, a text file that says what happened
in every round. A replay can be **played again** to check it, and **watched**
in a browser. Tournaments ([tournament.md](tournament.md)) record every match
this way.

## Recording a match

```bash
build/competition/s2w-match \
    --elf firmware/examples/saboteur/build/saboteur.elf \
    --elf firmware/examples/explorer/build/explorer.elf \
    --seed 1 --record match.jsonl
```

`--record-console N` keeps up to N bytes of each robot's console output per
round (default 2048; 0 keeps none). The replay is written as the match goes,
each line as soon as its round is played, so a match that is stopped leaves a
replay cut short, and `s2w-match` says so, and a program can follow the file
while the match is played, as `s2w-webots --follow` does
([webots.md](webots.md#following-a-match-as-it-is-played)).

## Checking a replay

```bash
build/competition/s2w-replay --verify match.jsonl
```

This reads the settings and firmware named in the replay, plays the match
again in the emulator, and compares every line with the recorded one, byte for
byte. It prints `the same, all N lines` (exit status 0), or the first line
that differs and what differs in it (exit status 1):

```
match.jsonl: differs from line 51 (round 49): robot 1's battery: recorded 96429003, now 96429002
```

A firmware path in the replay is taken as it is if absolute, else relative to
the replay's folder, so a folder of replays and firmware can be moved as a
whole; `--elf PATH`, once per robot in slot order and for no more robots
than the replay has, uses another copy. Either way its SHA-256 must match
the recorded one, or nothing is played (exit status 2).
Status 2 also means the match could not be played at all: not a replay,
missing firmware, or a failed emulator. Checking needs the same QEMU build,
bootloader and partition table ([limitations.md](limitations.md)).

## Watching

```bash
build/competition/s2w-replay --html match.jsonl     # writes match.html
build/competition/s2w-replay --viewer viewer.html   # the viewer alone
```

`--html` writes one page holding the viewer and the replay (`--out PAGE` names
it). It opens in any browser, from disk, with nothing loaded from the network,
and shows its match straight away: it does not need the `.jsonl` file beside
it. If the replay inside cannot be shown, the page says why rather than asking
for a file. `--viewer` writes the viewer alone; drop a replay on it, or choose
one. A replay page also opens other replays dropped on it.

The page shows the maze, with the station and the robots moving between cells,
each with its slot number, a nose pointing where it faces, and a trail. It
draws what the abilities did (the speaker's reach, the jammer's signal, the
hammer's blow, a hacker's line to the robot it was told about, scrambled
sensors, slowdowns) and, if switched on, each robot's distance readings as
rays and its radar as a dotted circle. Beside it:

* a panel per robot: its state, battery, requests and results, instructions,
  readings, effects on it, energy by kind, moves, turns, bumps and firmware
  hash;
* events (abilities, bumps, arrivals, empty batteries), each a link to its
  round;
* a timeline with marks for abilities and arrivals: Space plays and pauses,
  the arrow keys step (Shift: 10 rounds), Home and End jump;
* charts of battery left and of instructions per round against the budget;
* each robot's console output up to the round shown, every round as a table,
  and the match settings.

Each robot keeps its colour everywhere: up to eight, checked for contrast in
light and dark. Eight colours cannot all be told apart with every kind of
colour blindness, so each robot also carries its slot number, and robots with
the same firmware are named by slot ("explorer #3"). With more than two
robots the panels move below the maze. The look is a simple Aero-style glass:
panels are translucent windows with glossy title bars on a sky-blue
background, robots are glossy orbs with their slot numbers, and the maze,
timeline and charts are drawn smoothly at the screen's resolution. The page
follows the browser's light or dark setting until the button at the top right
switches it. The choice is kept where the browser lets pages opened from disk
store settings: Chrome shares it between pages, Firefox keeps it per page. The
leaderboard's links pass it on to the matches (`#theme=dark`), in any browser.

A match can also be watched in 3D, in the Webots robot simulator, and
recorded as a movie ([webots.md](webots.md)).

The viewer is `viewer/viewer.html`: one file of HTML, CSS and plain
JavaScript, compiled into the tools (`competition/embed.cmake`), so
`s2w-replay` and `s2w-tournament` need no files beside them. A page holds its
data in a `<script type="text/plain" id="s2w-data">` element; the JSON writer
escapes `<`, `>` and `&`, so data can never end that element early.

## The file

A replay is a [JSON Lines](https://jsonlines.org/) file, one JSON object per
line:

1. **The header**: `"format": "s2w-replay"`, `"version": 2`, and everything
   needed to play the match again or draw it: the `settings` as TOML (as
   `--print-config` writes them, seed included), `console_max`, the `robots`
   (`name`, `firmware` path, `sha256`), the `seed`, the `maze` (`width`,
   `height`, `cell_mm`, `station`, and `walls`: one hex digit per cell, row by
   row from the top left, bit *d* set for a wall on side *d*, 0 north to 3
   west), the `starts` (`[x, y, heading]`), the `rules` and `abilities` the
   viewer needs, and the `columns` of each robot's row.
2. **Round 0**, the boot, then **one line per round**:
   `{"round": R, "robots": [[...], ...], "world": "...", "console": [...]}`.
   Each robot's row holds, in the order `columns` gives:
   * whether it ran, its budget (`ticks`), the `instructions` it executed, and
     `report`, a digest of everything its emulator reported (UART output,
     instruction count, random numbers);
   * its state after the round: `x`, `y`, `dir`, `motion` (0 idle, 1 moving,
     2 turning), `rounds_left`, the target `to_x`, `to_y`, `to_dir`, and the
     round it `finished` in (-1 until then);
   * its energy: `battery`, what it drew for `cpu`, `motor`, `sensors` and
     `abilities`, and `empty_round`;
   * its requests: `move` (-1 none, 0 forward, 1 backward, 2 left, 3 right, 4
     stop) and `move_result`, `ability` (-1 none, 1 speaker to 4 hacker) and
     `ability_result`, as the SDK's `RESULT_*` numbers
     ([firmware-sdk.md](firmware-sdk.md));
   * what it read, if it asked (`seen`): `front`, `right`, `back`, `left`,
     `radar`, in mm (-1 out of range);
   * the abilities' state: `disrupted_until`, `slowed_until`,
     `burdened_until`, `jam_from`, `jam_until`, and its latest hack
     (`hack_round`, `hack_found`, `hack_ahead`, `hack_right`, `hack_heading`);
   * its `moves`, `turns` and `bumps` so far.

   `world` is a digest of the whole world after the round. `console` appears
   when a robot printed, with up to `console_max` bytes each; bytes from 0x80
   up are written as `\u0080` to `ÿ`, one per byte.
3. **The end line**: `{"end": true, ...}` with the `rounds` played, the
   `winner` (a slot, or -1 for a draw) and the `reason`, each robot's
   `finished` round and `path_left` in cells, the final `world` digest, and
   each robot's counters (`stats`): instructions, boot instructions, the most
   in one round, rounds run, readings, moves and abilities asked for, bad
   lines, reboots, hello lines, protocol version, and each ability's `used`
   and `landed`.

Digests are 16 hex digits, as strings, because JavaScript cannot hold 64-bit
integers exactly. Version 1 replays, from before a match nobody finished
became a draw, are refused: playing one again where nobody arrived would not
give its end line. Their pages still open, as each holds its own viewer. A replay is about 350 bytes a round with two robots: 120 KB
for 300 rounds, 700 KB for 2,000. Its page adds 75 KB of viewer.

## Who wins

The same rule decides every match (`s2w_match_outcome()`):

1. The first robot to reach the station wins (`arrived first`); robots that
   arrive in the same round draw (`arrived in the same round`).
2. If nobody arrives, because the round limit came first or every robot ran
   out of energy, the match is a draw (`nobody arrived`), however near some
   robots came. The end line still records each robot's path left to the
   station, in cells along the corridors, and the viewer shows it, but it
   decides nothing.

## The code

`competition/include/s2w/match/replay.h` has recording
(`s2w_replay_record()`, or the line writers for a tool with its own match
loop) and checking (`s2w_replay_verify()`); `json.h`, `sha256.h` and
`viewer.h` sit beside it. The tools are `competition/tools/s2w_replay.cpp` and
`--record` in `s2w_match.cpp`. `tests/replay/replay_test.cpp` records
matches, plays them again, changes them line by line and checks that each
change is found and named. It also checks that the viewer's script looks up
only elements its page has: one missing element left every page asking for
a replay file instead of showing what it holds.
