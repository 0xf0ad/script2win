# Watching a match in 3D with Webots

[Webots](https://cyberbotics.com/) is an open-source robot simulator. Here it
is only a stage. `s2w-webots` turns a replay into a Webots world, and a small
supervisor in it, the **director**, moves the robots exactly as the replay
says. Webots decides nothing about the match. It is optional: without it,
everything else builds and runs.

## Setting it up

Webots R2027a or later is needed. It has been tried only on NixOS, from
Cyberbotics' tarball, with an Intel UHD 620 and with software rendering.

1. Download the tarball (150 MB; 460 MB unpacked) into `.deps/`, where the
   build and `webots/run-webots.sh` look for it, and check it:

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

2. On NixOS, build the shell Webots runs in (`webots/fhs.nix`), and
   `xvfb-run`:

   ```bash
   webots/run-webots.sh --setup
   ```

   Elsewhere, install the libraries Webots' own installation guide lists, and
   `xvfb` to run it without a screen.

3. Configure the build again, so that it finds Webots and builds the
   director:

   ```bash
   cmake -B build && cmake --build build
   ```

   CMake looks in `S2W_WEBOTS_HOME`, `WEBOTS_HOME`,
   `.deps/webots-R2027a/webots` and `/usr/local/webots`. Without Webots,
   `s2w-webots` still writes worlds, but their robots never move.

`webots/run-webots.sh --check` says whether Webots can run here.
`webots/run-webots.sh WORLD` runs it the way the tests do: on a virtual
screen if there is no display, with its settings in `.deps/webots-state/`, and
with telemetry and the update check off.

## Watching a replay

```bash
./build/competition/s2w-webots match.jsonl
```

```bash
webots/run-webots.sh match-webots/worlds/match.wbt
```

`s2w-webots` writes a project folder, `match-webots/` (or `--out DIR`). It
holds the world, the robot and station models, and a copy of the director.
The world names the replay by its full path, so keep the replay where it is.

The director holds the first round for a second, then plays 10 rounds a
second, gliding the robots between cells as the viewer does. With the 3D view
focused:

| Key | Does |
|---|---|
| Space | pause or play; from the start again once the match has ended |
| Left, Right | step back or on one round; with Shift, ten |
| Home, End | jump to the start or the end |
| + and - | change the speed: 2, 5, 10, 20, 50 or 100 rounds a second |
| R | show or hide the sensor readings |

`--speed N` sets the starting speed, and `--readings` starts with the
readings shown.

Labels show the round, the speed and whether it is paused. For each robot
they show its slot, name and battery, and when it arrived or ran out of
energy. At the end they show how far from the station each robot stopped, and
the result. Robots, and the marks for abilities and readings, look as in the
viewer, except that Webots draws dashed and dotted lines solid or faint.

## Following a match as it is played

`s2w-match` writes each round as soon as it is played, so Webots can show a
match before it ends:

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
line. If the file holds a finished match, it waits instead for a new one to be
recorded over it.

The director reads only whole lines, as they arrive. It waits at the newest
round ("so far"), and End jumps there. Once the last line is written, it plays
to the end. It only reads the file, so it can fall behind the match but never
slow or change it. The example robots play several hundred rounds a second,
faster than Webots starts.

Each world records which match it was made from, as a hash of the replay's
first line. The director refuses a different match recorded over the file,
and says to run `s2w-webots` again.

## Recording a movie or an animation

```bash
./build/competition/s2w-webots match.jsonl --movie match.mp4
```

```bash
webots/run-webots.sh --batch --mode=fast --minimize match-webots/worlds/match.wbt
```

With `--movie FILE.mp4` or `--animation FILE.html`, the director plays the
match once, holding the first and last rounds for a second, and records it.
It then quits Webots with status 0, or 1 if recording failed. `--speed` and
`--readings` work as for watching: at 10 rounds a second, a 2,000-round match
makes a film of over three minutes.

* **A movie** is an H.264 MP4 of 1280×720 at 31.25 frames a second, with the
  labels. Webots must render to record one:
  * with a graphics card, it takes about as long as the film;
  * with software rendering, far longer: 57 seconds for 5.8 seconds of film
    here.
* **An animation** is `FILE.html`, with `FILE.json`, `FILE.w3d` and
  `FILE.css` beside it. It replays the 3D scene in a browser.
  * It records without rendering (add `--no-rendering`), in seconds.
  * It has no labels: Webots would store their font's full path, which names
    your home folder.
  * It loads Webots' player from cyberbotics.com, so it does not work
    offline. Browsers also refuse to read its files from disk: serve the
    folder (`python3 -m http.server`) and open
    `http://localhost:8000/match.html`.

A followed match can be recorded only once it has ended.

## Checking the director

With `S2W_DIRECTOR_CHECK=1` set, the director shows every round once. It reads
back where each robot and mark is, and compares them with the replay. It then
quits Webots with status 0 if all matched, 1 if not, or 2 if it could not play
the replay at all:

```bash
S2W_DIRECTOR_CHECK=1 webots/run-webots.sh --batch --mode=fast --no-rendering --minimize match-webots/worlds/match.wbt
```

An eight-robot match of 2,000 rounds takes about 30 seconds without rendering.

`ctest -R webots` covers the rest without Webots. One test,
`director_from_end_to_end`, needs Webots, QEMU and the example firmware, and
is skipped without them. It:

* checks a recorded match in Webots;
* follows the same match while it is written line by line;
* waits on a finished replay;
* refuses another match's replay;
* records an animation and a movie.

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

* **Webots decides nothing.** The director, a supervisor, sets each robot's
  pose and the marks from the replay. Robots have no physics and no
  controller. Their poses come from `s2w_webots_poses_at()`, a port of the
  viewer's, so a robot is where the viewer draws it.
* **The marks exist from the start**, 42 per robot, hidden until needed. The
  director only changes their position, size and transparency, because Webots
  animations record changes to fields but not objects added later.
* **A ring is drawn twice:** a cylinder's side and its mirror image. Webots
  does not draw the inside of a shape, so a ring drawn once loses its far half.
* **Coordinates:** in a `width` × `height` maze, the centre of cell (x, y) is
  at X = (x + ½ − width/2) × cell and Y = (height/2 − y − ½) × cell, with X
  east, Y north and Z up.
* **The world** looks north at the maze from 60° above, lit by one light. It
  runs at a 16 ms step on one thread.

## Limitations

See [limitations.md](limitations.md#webots).
