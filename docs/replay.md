# Replays and the viewer

A **replay** is a text file saying what happened in every round of a match.
It can be **played again** to check it, and **watched** in a browser.
Tournaments ([tournament.md](tournament.md)) record every match this way.

## Recording a match

```bash
build/competition/s2w-match \
    --elf firmware/examples/saboteur/build/saboteur.elf \
    --elf firmware/examples/explorer/build/explorer.elf \
    --seed 1 --record match.jsonl
```

`--record-console N` keeps up to N bytes of each robot's console output per
round (default 2048; 0 keeps none). Each line is written as soon as its round
is played. A stopped match therefore leaves a replay cut short, and
`s2w-match` says so. Another program can also follow the file while the match
is played ([webots.md](webots.md#following-a-match-as-it-is-played)).

## Checking a replay

```bash
build/competition/s2w-replay --verify match.jsonl
```

This plays the match again in the emulator, from the settings and firmware
the replay names, and compares every line byte for byte. It prints
`the same, all N lines` (status 0), or the first difference (status 1):

```
match.jsonl: differs from line 51 (round 49): robot 1's battery: recorded 96429003, now 96429002
```

A relative firmware path is read from the replay's folder, so replays and
firmware can be moved together. `--elf PATH`, once per robot in slot order,
uses other copies. Either way each SHA-256 must match the recorded one.
Status 2 means nothing could be played: a hash that does not match, not a
replay, missing firmware or a failed emulator. Checking needs the same QEMU
build, bootloader and partition table ([limitations.md](limitations.md)).

## Watching

```bash
build/competition/s2w-replay --html match.jsonl     # writes match.html
build/competition/s2w-replay --viewer viewer.html   # the viewer alone
```

`--html` writes one page holding the viewer and the replay (`--out PAGE` names
it). It opens from disk in any browser, without the network, and needs no
other file but an optional background picture. If its replay cannot be shown,
it says why. `--viewer` writes the viewer alone, to drop replays on.

The page draws the maze, the station and the robots moving between cells,
each with its slot number, a nose and a trail. It also shows what the
abilities did and, if switched on, each robot's distance readings and radar.
Beside the maze:

* a panel per robot: its battery and what it asked for and, under Details, its
  state, instructions, readings, effects, energy by kind, moves, turns, bumps
  and firmware hash;
* events (abilities, bumps, arrivals, empty batteries), each linked to its
  round;
* a timeline: Space plays and pauses, the arrow keys step (Shift: 10 rounds),
  Home and End jump;
* charts of battery left and of instructions per round against the budget;
* each robot's console, every round as a table, and the settings.

Each robot keeps its colour everywhere: up to eight, checked for contrast in
light and dark. It also carries its slot number, since eight colours cannot
all be told apart with every kind of colour blindness. Robots with the same
firmware are named by slot ("explorer #3"). The look is Aero-style glass. The
page follows the browser's light or dark setting until the button at the top
right switches it; leaderboard links pass the choice on (`#theme=dark`).

Each time a page opens, its background is a random picture from `tsawer/`. The
page looks for that folder beside itself, then in each of the five folders
above, so pages written inside the repository find it; elsewhere the
background is a blue sky. The build gives the page the pictures' names (JPEG,
PNG or WebP): after adding one, build again and write the page again.

The viewer is `viewer/viewer.html`, one file of HTML, CSS and plain
JavaScript compiled into the tools. A page holds its data in a
`<script type="text/plain" id="s2w-data">` element. The JSON writer escapes
`<`, `>` and `&`, so data cannot end that element early, and the viewer
refuses a replay whose rows are not numbers.

A match can also be watched in 3D, or recorded as a movie, in Webots
([webots.md](webots.md)).

## The file

A replay is in [JSON Lines](https://jsonlines.org/), one object per line:

1. **The header**: `"format": "s2w-replay"`, `"version": 2`, and what is
   needed to play the match again or draw it:
   * the `settings` as TOML, seed included, and `console_max`;
   * the `robots` (`name`, `firmware` path, `sha256`) and the `seed`;
   * the `maze`: `width`, `height`, `cell_mm`, `station`, and `walls`, one
     hex digit per cell, row by row from the top left, with bit *d* set for a
     wall on side *d* (0 north to 3 west);
   * the `starts` (`[x, y, heading]`);
   * the `rules` and `abilities` the viewer needs;
   * the `columns` of each robot's row.
2. **Round 0**, the boot, then **one line per round**:
   `{"round": R, "robots": [[...], ...], "world": "...", "console": [...]}`.
   Each robot's row holds, in the order of `columns`:
   * whether it ran, its budget (`ticks`), the `instructions` executed, and
     `report`, a digest of what its emulator reported (UART output,
     instruction count, random numbers);
   * its state after the round: `x`, `y`, `dir`, `motion` (0 idle, 1 moving,
     2 turning), `rounds_left`, the target `to_x`, `to_y`, `to_dir`, and the
     round it `finished` in (-1 until then);
   * its energy: `battery`, what it drew for `cpu`, `motor`, `sensors` and
     `abilities`, and `empty_round`;
   * its requests and results: `move` (-1 none, 0 forward, 1 backward, 2 left,
     3 right, 4 stop) and `move_result`, `ability` (-1 none, 1 speaker to 4
     hacker) and `ability_result`, as the SDK's `RESULT_*` numbers;
   * what it read, if it asked (`seen`): `front`, `right`, `back`, `left`,
     `radar`, in mm (-1 out of range);
   * the abilities' state: `disrupted_until`, `slowed_until`,
     `burdened_until`, `jam_from`, `jam_until`, and its latest hack
     (`hack_round`, `hack_found`, `hack_ahead`, `hack_right`, `hack_heading`);
   * its `moves`, `turns` and `bumps` so far.

   `world` is a digest of the whole world after the round. `console` appears
   when a robot printed. It holds up to `console_max` bytes each, with bytes
   from 0x80 up written as `\u0080` to `ÿ`, one per byte.
3. **The end line**: `{"end": true, ...}`. It holds:
   * the `rounds` played, the `winner` (a slot, or -1 for a draw) and the
     `reason`;
   * each robot's `finished` round and `path_left` in cells;
   * the final `world` digest;
   * each robot's counters (`stats`): instructions, boot instructions, the
     most in one round, rounds run, readings, moves and abilities asked for,
     bad lines, reboots, hello lines, protocol version, and each ability's
     `used` and `landed`.

Digests are 16 hex digits, as strings, since JavaScript cannot hold 64-bit
integers exactly. A replay is about 350 bytes a round with two robots, or
700 KB for 2,000 rounds; its page adds 75 KB of viewer.

Version 1 replays, from before a match nobody finished became a draw, are
refused: playing one again where nobody arrived would not give its end line.
Their pages still open.

## Who wins

The same rule decides every match (`s2w_match_outcome()`):

1. The first robot to reach the station wins (`arrived first`). Robots that
   arrive in the same round draw (`arrived in the same round`).
2. If nobody arrives, because the round limit came first or every robot ran
   out of energy, it is a draw (`nobody arrived`), however near some came.
   Each robot's path left to the station is recorded but decides nothing.

## The code

* `competition/include/s2w/match/replay.h` has recording
  (`s2w_replay_record()`, or line writers for a tool with its own match loop)
  and checking (`s2w_replay_verify()`).
* The tools are `competition/tools/s2w_replay.cpp`, and `--record` in
  `s2w_match.cpp`.
* `tests/replay/replay_test.cpp` records matches and plays them again. It
  changes them line by line and checks that each change is found and named.
  It also checks that the viewer's script looks up only elements its page
  has.
