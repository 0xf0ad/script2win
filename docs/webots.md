# Watching a match in 3D with Webots

[Webots](https://cyberbotics.com/) is an open-source robot simulator. Here
it is only a stage: `s2w-webots` turns a replay into a Webots world, and a
small program in that world, the **director**, moves the robots exactly as
the replay says, round by round. Webots decides nothing about the match.
Matches are played and checked as before ([replay.md](replay.md)), and the
browser viewer stays the main way to watch them. Webots is optional:
without it, everything else builds and runs as usual.

* [Setting it up](#setting-it-up)
* [Watching a replay](#watching-a-replay)
* [Following a match as it is played](#following-a-match-as-it-is-played)
* [Recording a movie or an animation](#recording-a-movie-or-an-animation)
* [Checking the director](#checking-the-director)
* [How it works](#how-it-works)
* [Limitations](#limitations)

## Setting it up

Webots R2027a or later is needed. It has been tried only on NixOS, from
Cyberbotics' tarball, with an Intel UHD 620 and with software rendering.

1. Download the tarball (150 MB; it unpacks to 460 MB) and unpack it in
   `.deps/`, where the build and `webots/run-webots.sh` look for it:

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

   The SHA-256, as GitHub lists it, is
   `4212cf2f548e1299337bc861d1034bcdf8aca75b6e7600842f82446b7cf2be53`. To use
   a Webots installed elsewhere, set `WEBOTS_HOME`.

2. On NixOS, build the shell Webots runs in, and `xvfb-run` for running it
   without a screen:

   ```bash
   webots/run-webots.sh --setup
   ```

   The tarball expects a few system libraries in `/usr/lib`; `webots/fhs.nix`
   gathers them. On other distributions, install the libraries Webots' own
   installation guide lists, and `xvfb` to run it without a screen.

3. Configure the build again, so that it finds Webots and builds the
   director:

   ```bash
   cmake -B build && cmake --build build
   ```

   CMake looks in `S2W_WEBOTS_HOME`, then `WEBOTS_HOME`, then
   `.deps/webots-R2027a/webots`, then `/usr/local/webots`, and says which it
   found. Without Webots, `s2w-webots` still builds and writes worlds, but
   with no director in them the robots stay where they start.

`webots/run-webots.sh --check` says whether Webots can run here.
`webots/run-webots.sh WORLD` runs it the way the tests do: inside the NixOS
shell, on a virtual screen if there is no display, with its settings kept in
`.deps/webots-state/` and its telemetry and update check off.

## Watching a replay

```bash
./build/competition/s2w-webots match.jsonl
```

```bash
webots/run-webots.sh match-webots/worlds/match.wbt
```

`s2w-webots` writes a Webots project folder, `match-webots/` for
`match.jsonl` (`--out DIR` chooses another): the world, the two models it
uses (a robot and the station) and a copy of the director. The world holds
the maze, the station and the robots where they start. It points at the
replay by its full path, so keep the replay where it is, or write the project
again.

The director holds the first round for a second, then plays the match at 10
rounds a second, gliding the robots between cells as the viewer does. With
the 3D view focused:

| Key | Does |
|---|---|
| Space | pause or play; from the start again once the match has ended |
| Left, Right | step back or on one round; with Shift, ten |
| Home, End | jump to the start or the end |
| + and - | change the speed: 2, 5, 10, 20, 50 or 100 rounds a second |
| R | show or hide the sensor readings |

`--speed N` starts at another speed and `--readings` with the readings shown.

Labels at the top left give the round, the speed and whether it is paused;
for each robot, in its colour, its slot, name and battery, and when it
arrived, ran out of energy or, at the end of the match, how far from the
station it stopped; and at the last round, the result.

The robots look as in the viewer: a disc in the robot's colour, with a nose
where it faces and its slot number on top. So do the marks for what they
did:

* a speaker's reach, a disc spreading out in the round it sounds;
* a jammer's rings, pulsing out while it broadcasts;
* grey dots round a robot whose distance sensors a speaker scrambled;
* a ring round a robot a hammer slowed, and the hammer's strike in the cell
  ahead;
* a hacker's line to the robot the station told it about, and a square round
  that robot's cell;
* with the readings shown, each robot's four distance readings as rays, with
  a bar across the end of those that hit something, and its radar as a ring.

The viewer draws some of these dashed or dotted; Webots draws them solid, or
faint for rays that found nothing.

## Following a match as it is played

`s2w-match` writes each round's line to the replay as soon as the round is
played, so Webots can show a match before it ends:

```bash
./build/competition/s2w-match --elf firmware/examples/saboteur/build/saboteur.elf --elf firmware/examples/explorer/build/explorer.elf --seed 1 --record live.jsonl
```

and, in a second terminal, started before or after it:

```bash
./build/competition/s2w-webots --follow live.jsonl
```

```bash
webots/run-webots.sh live-webots/worlds/match.wbt
```

With `--follow`, `s2w-webots` waits up to a minute for the replay's first
line, which `s2w-match` writes before the robots boot. If the file already
holds a finished match, from an earlier run, it waits instead for
`s2w-match` to start recording a new one over it, so that the world is made
from the match being played. Its director reads the file again at every
step and takes only whole lines. When it catches up with the match it waits
at the newest round ("so far", "waiting for the next"), and End jumps to the
newest round and goes on following. Once the last line is written it plays
to the end and stops, as for a finished replay.

The director only reads the file, so Webots can fall behind the match but
never slow it or change it. The example robots play several hundred rounds a
second, faster than Webots starts: with them, following mostly lets you
start watching before the match has ended.

Every world records the first line of the replay it was made from (as a
hash). If another match is recorded over that file later, the director
refuses it and says to run `s2w-webots` again, rather than play it in the
wrong maze. While following, it stops following if the file gets shorter,
which is what recording a new match over it does.

## Recording a movie or an animation

```bash
./build/competition/s2w-webots match.jsonl --movie match.mp4
```

```bash
webots/run-webots.sh --batch --mode=fast --minimize match-webots/worlds/match.wbt
```

With `--movie FILE.mp4` or `--animation FILE.html`, the director plays the
match once from the start, without keys, holding the first and last rounds
for a second. It records the movie or animation as it goes, then quits
Webots once the file is written, with status 0, or 1 if the recording
failed. `--speed` and `--readings` work as for watching; at 10 rounds a
second a 2,000-round match is a film of over three minutes.

* **A movie** is an MP4 (H.264) of 1280×720 at 31.25 frames a second, with
  the labels. Webots draws every frame it records, so it must render (no
  `--no-rendering`), and it takes about as long as the film with a graphics
  card. With software rendering, as under `xvfb-run`, it takes far longer:
  a three-robot match of 380 rounds at 100 rounds a second, 5.8 seconds of
  film, took 57 seconds here.
* **An animation** is a page, `FILE.html`, with `FILE.json`, `FILE.w3d` and
  `FILE.css` beside it, that replays the 3D scene in a browser. It is
  recorded without rendering (add `--no-rendering`) in seconds: 380 rounds at
  50 rounds a second took 6 seconds. It has no labels, because Webots would
  store the full path of their font file, which names your home folder, in
  the JSON. Webots' web player is not in it: the page loads it from
  cyberbotics.com, and browsers refuse to read its files from disk, so
  serve the folder and open it over HTTP:

  ```bash
  python3 -m http.server --directory .
  ```

  and open `http://localhost:8000/match.html`. Unlike the viewer, it does not
  work offline.

A followed match cannot be recorded; record its replay once it has ended.

## Checking the director

With `S2W_DIRECTOR_CHECK=1` in its environment, the director checks itself
instead of playing for someone to watch. It shows every round once, one per
step and with the readings shown, reads back from Webots where each robot
and each mark is, and compares them with the replay. It then quits Webots
with status 0 if everything matched, 1 if not, and 2 if it could not play
the replay at all. Following a replay, it checks each round once its line
arrives, until the match ends.

```bash
S2W_DIRECTOR_CHECK=1 webots/run-webots.sh --batch --mode=fast --no-rendering --minimize match-webots/worlds/match.wbt
```

Without rendering, an eight-robot 2,000-round match takes about 30 seconds.

The tests (`ctest -R webots`) cover the rest without Webots: where the
replay puts every robot and mark, how the walls are merged, the world file,
and reading a replay as it is written. One test, `director_from_end_to_end`,
needs Webots, QEMU and the example firmware, and is skipped without them:

1. It records a match of the saboteur against the explorer and checks it in
   Webots as above, abilities and readings included.
2. It writes the same match out again a line at a time, each line in two
   writes, while a director made with `--follow` checks each round as it
   arrives. It must have seen the file grow.
3. It checks that `--follow` on a finished replay waits for a new match.
4. It checks that the director refuses another match's replay, and one with
   no rounds.

## How it works

| File | What it is |
|---|---|
| [competition/include/s2w/match/webots.h](../competition/include/s2w/match/webots.h) | the interface, with the coordinates and the marks |
| [competition/src/webots.cpp](../competition/src/webots.cpp) | the world file, reading and following a replay, where robots and marks are at any time |
| [competition/tools/s2w_webots.cpp](../competition/tools/s2w_webots.cpp) | `s2w-webots` |
| [webots/controllers/s2w_director/s2w_director.cpp](../webots/controllers/s2w_director/s2w_director.cpp) | the director, a Webots supervisor |
| [webots/protos/](../webots/protos/) | the robot and station models, compiled into `s2w-webots` |
| [webots/run-webots.sh](../webots/run-webots.sh), [webots/fhs.nix](../webots/fhs.nix) | running Webots here, and its NixOS shell |
| [webots/spike/](../webots/spike/README.md) | the first experiment, which checked that Webots runs, renders and records here |
| [tests/webots/](../tests/webots/) | the tests |

* **Nothing in Webots decides anything.** The director is a supervisor: it
  sets each robot's position and heading, and the marks, from the replay.
  The robots have no physics and no controller. Where they are at any time
  comes from one function, `s2w_webots_poses_at()`, a port of the viewer's
  `positions()` and `poseAt()`, so a robot is where the viewer draws it.
* **The marks exist from the start.** Each robot has 42 hidden in the world:
  discs, rings and bars, in its colour or the viewer's ink. The director
  only changes their position, size and transparency (1 hides one), and
  only when they change. Webots animations record changes to fields but not
  objects added later, which is why nothing is added.
* **A ring is a cylinder's side, drawn twice.** Webots does not draw the
  inside of a shape, so a ring drawn once loses its far half; a mirrored copy
  that shares its geometry draws that half. Changing the radius moves both.
* **The coordinates:** cell (x, y) of a maze `width` by `height` cells has
  its centre at X = (x + ½ − width/2) × cell and Y = (height/2 − y − ½) ×
  cell, with X east, Y north and Z up; a robot facing north is turned a
  quarter turn, as Webots robots face +X.
* **Following:** the replay reader takes whole lines only, in order, and
  stops for good at the last line or at one that is cut short or out of
  order, as the viewer does. A reader that follows a file reads what was
  added since its last read and keeps any part line for the next.
* **The world** looks north at the maze from 60° above, lit by one light
  that casts shadows. It runs at a 16 ms step, on one thread.

## Limitations

See [limitations.md](limitations.md#webots).
