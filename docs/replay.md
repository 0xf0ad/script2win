# Replays and the viewer

A match can be recorded to a **replay**: a text file that says what happened in
every round. A replay can be **played again** to check it, and **watched** in a
browser. Tournaments ([tournament.md](tournament.md)) record every match this way.

## Recording a match

```bash
build/competition/s2w-match \
    --elf firmware/examples/saboteur/build/saboteur.elf \
    --elf firmware/examples/explorer/build/explorer.elf \
    --seed 1 --record match.jsonl
```

`--record-console N` keeps up to N bytes of each robot's console output per
round (default 2048; 0 keeps none). The match is played as usual; the replay is
written as it goes, so a match that is stopped leaves a replay that is cut
short, and `s2w-match` says so.

## Checking a replay

```bash
build/competition/s2w-replay --verify match.jsonl
```

This reads the settings and the firmware named in the replay, plays the match
again in the emulator, and compares every line it writes with the recorded one,
byte for byte. It prints either `the same, all N lines` (exit status 0) or the
first line that differs and what differs in it (exit status 1):

```
match.jsonl: differs from line 51 (round 49): robot 1's battery: recorded 96429003, now 96429002
```

A firmware is found the way the replay names it: an absolute path as it is, a
relative one relative to the replay's own folder, so a folder of replays and
firmware can be moved as a whole. `--elf PATH` (once per robot, in slot order)
uses another copy instead. Either way its SHA-256 must be the one recorded:
other firmware is refused before anything is played (exit status 2). Exit
status 2 also means the match could not be played again at all: a file that is
not a replay, missing firmware, or an emulator that failed.

Checking needs the same build of QEMU and the same flash bootloader and
partition table; see [Limitations](limitations.md).

## Watching

```bash
build/competition/s2w-replay --html match.jsonl     # writes match.html
build/competition/s2w-replay --viewer viewer.html   # the viewer alone
```

`--html` writes one page holding the viewer and the replay: open it in any
browser, from disk, with no server and nothing loaded from the network.
`--out PAGE` names it. `--viewer` writes the viewer with no match in it; drop a
replay file on it, or choose one, to watch it. A replay page also opens other
replays dropped on it.

The page shows:

* **The maze**, with the station broadcasting from its cell and the robots
  moving between cells as they did, each with its slot number and a nose
  pointing where it faces. Trails show where each robot has been.
* **What the abilities did:** the speaker's reach spreading out from the robot
  that used it, the jammer's signal around a jamming robot, the hammer's blow,
  and a dashed line from a hacker to where it was told the nearest robot is.
  Scrambled sensors show as specks around a robot, a hammer's slowdown as a
  dashed ring.
* **Sensor readings** (switched on below the maze): the four distances each
  robot read in this round as rays, and the radar's distance to the station as
  a dotted circle; with a jammer on, it no longer passes through the station.
* **A panel per robot:** its state, battery, what it asked for and what
  happened, the instructions it executed, its readings, the effects on it, the
  energy it used by kind, its moves, turns and bumps, and its firmware's hash.
* **Events:** abilities used, refused or missed, bumps, arrivals, an empty
  battery. Select one to go to its round.
* **The timeline**, with marks where abilities were used (with two robots,
  one above, the other below; with more, a lane each) and flags where robots
  arrived. Play and pause with the button
  or Space; step with the arrow keys (Shift: 10 rounds), Home and End.
* **Two charts:** battery left (or energy used, without a battery) and the
  instructions each robot executed per round against its budget. Point at one
  to read the values; click to go to that round.
* **Console output** of each robot up to the round shown, this round's in
  full colour.
* **Every round as a table**, and the match settings and firmware hashes.

Each robot keeps its colour everywhere: up to eight, checked for contrast in
both light and dark. Eight colours cannot all be told apart with every kind of
colour blindness, so each robot also carries its slot number in the maze, and
the panels, events and table name it. Robots running the same firmware are
named by slot, "explorer #0", "explorer #3". With more than two robots the
panels move below the maze, side by side.

The maze, the timeline and the charts are drawn in whole pixels and scaled
up without smoothing; titles use a pixel font built into the page, with the
real text kept for screen readers. The page follows the browser's light or
dark setting.

The viewer is `viewer/viewer.html` in the source tree: one file of HTML, CSS
and plain JavaScript. The build compiles it into the tools
(`competition/embed.cmake`), so `s2w-replay` and `s2w-tournament` need no files
beside them. A page holds its data in a `<script type="text/plain"
id="s2w-data">` element; the JSON writer escapes `<`, `>` and `&`, so data can
never end that element early.

## The file

A replay is a [JSON Lines](https://jsonlines.org/) file: one JSON object per
line, in this order:

1. **The header.** `"format": "s2w-replay"`, `"version": 1`, and everything
   needed to play the match again or to draw it:
   * `settings`: every match setting as TOML, as `s2w-match --print-config`
     writes it, seed included;
   * `console_max`: the `--record-console` limit;
   * `robots`: each robot's `name`, `firmware` (its path, see above) and
     `sha256`;
   * `seed`, and `maze`: `width`, `height`, `cell_mm`, the `station` cell and
     `walls`, one hex digit per cell, row by row from the top left, where bit
     *d* set means a wall on side *d* (0 north, 1 east, 2 south, 3 west);
   * `starts`: each robot's `[x, y, heading]`;
   * `rules`: the numbers the viewer needs (round and boot budgets, the round
     limit, move and turn times, the battery, sensor ranges);
   * `abilities`: each ability's settings, speaker, jammer, hammer, hacker;
   * `columns`: the names of the numbers in each robot's row, below.
2. **Round 0**, the boot phase, then **one line per round**:
   `{"round": R, "robots": [[...], [...]], "world": "...", "console": [...]}`.
   Each robot's row holds, in the order `columns` gives:
   * whether it ran, its budget (`ticks`) and the `instructions` it executed,
     and `report`, a digest of everything its emulator reported (its UART
     output, its instruction count, its random numbers), as 16 hex digits;
   * its state at the end of the round: cell `x`, `y` and heading `dir`,
     `motion` (0 idle, 1 moving, 2 turning), `rounds_left` in it and its target
     `to_x`, `to_y`, `to_dir`, and the round it `finished` in (-1 until then);
   * its energy: `battery` left, and what it has drawn for `cpu`, `motor`,
     `sensors` and `abilities`, and the round it ran out in (`empty_round`);
   * what it asked for: `move` (-1 none, else 0 forward, 1 backward, 2 turn left,
     3 turn right, 4 stop) and `move_result`, `ability` (-1 none, else 1
     speaker, 2 jammer, 3 hammer, 4 hacker) and `ability_result`, with the
     numbers of the SDK's `RESULT_*` ([firmware-sdk.md](firmware-sdk.md));
   * what it read, if it asked (`seen`): `front`, `right`, `back`, `left` and
     `radar`, in mm (-1 out of range);
   * the abilities' state: the rounds it is `disrupted_until` (speaker),
     `slowed_until` (hit by a hammer) and `burdened_until` (swung one), the
     rounds its jammer broadcasts (`jam_from`, `jam_until`), its latest hack
     (`hack_round`, `hack_found`, `hack_ahead`, `hack_right`, `hack_heading`);
   * its `moves`, `turns` and `bumps` so far.

   `world` is a digest of the whole world after the round, as 16 hex digits.
   `console` appears in a round in which a robot printed, with up to
   `console_max` bytes of each robot's output; bytes from 0x80 up are written
   as `\u0080` to `ÿ`, one per byte (UTF-8 text arrives as its bytes).
3. **The end line**: `{"end": true, ...}` with the `rounds` played, the
   `winner` (a slot, or -1 for a draw) and the `reason`, the round each robot
   `finished` in, its `path_left` in cells, the final `world` digest, and each
   robot's counters (`stats`): instructions, boot instructions, the most in one
   round, rounds run, readings, moves and abilities asked for, bad lines,
   reboots, hello lines, its protocol version, and each ability's uses and
   effects (`used`, `landed`, speaker to hacker).

Digests are hex strings rather than numbers because JavaScript cannot hold
64-bit integers exactly.

A replay is about 350 bytes per round with two robots: 120 KB for a
300-round match, 700 KB for the full 2,000 rounds. Its page is the replay
plus 75 KB of viewer.

## Who wins

The rule is the same wherever a match is decided (`s2w_match_outcome()`):

1. The first robot to reach the station wins (`arrived first`). Robots that
   arrive in the same round draw (`arrived in the same round`).
2. If nobody arrives within the round limit, the robot with the shorter path
   left to the station wins (`nearer the station`), counted in cells along the
   maze's corridors. Equal paths draw (`equally near`).

## The code

* `competition/include/s2w/match/replay.h`: recording (`s2w_replay_record()`,
  or the line writers for a tool with its own match loop) and checking
  (`s2w_replay_verify()`).
* `json.h` (a writer, and a reader that finds members without building a
  tree), `sha256.h`, `viewer.h` (the page with data inside).
* `competition/tools/s2w_replay.cpp`, and `--record` in `s2w_match.cpp`.
* `tests/replay/replay_test.cpp` records matches, plays them again, changes
  them line by line and checks that the change is found and named.
