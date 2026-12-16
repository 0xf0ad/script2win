# The Webots spike (phase 0)

Phase 0 of the Webots plan asks whether Webots R2027a runs on this machine and
on NixOS, under a supervisor written to the project's C++ rules, and whether it
can record what it shows. This folder is a throwaway answer: a hand-made 3×3
maze, one robot, and a supervisor that drives it along a path written into its
code. It reads no replay, and nothing outside this folder uses it.

**Result: go.** Every check passed on 15 December 2026, on NixOS with an Intel
UHD 620 (Mesa 26.3.2).

## Running it

From the top of the repository, once Webots is unpacked (see
[Setting up](#setting-up)):

| Command | What it does |
|---|---|
| `webots/spike/spike.sh build` | builds the FHS shell (NixOS only) and the supervisor |
| `webots/spike/spike.sh gui` | opens the maze in Webots; the robot goes round until you close it |
| `webots/spike/spike.sh batch` | plays the path once, fast and without rendering, and records the HTML5 animation |
| `webots/spike/spike.sh record` | plays it once on this display and records an MP4, the HTML5 animation and a PNG |
| `webots/spike/spike.sh xvfb` | the same as `record`, on a virtual display |

`batch`, `record` and `xvfb` end by comparing the robot's pose, as Webots
reports it, with the end of the path, and exit with status 0 if they match.
They write to `webots/spike/out/`. To watch an animation, serve its folder,
for example with `python3 -m http.server --directory webots/spike/out/record`,
and open `http://localhost:8000/spike.html`.

`spike.sh` starts `bin/webots-bin` with the environment Webots' own launcher
sets, but not the launcher itself, which adds a menu entry to
`~/.local/share/applications`. Webots keeps its settings and caches in
`.deps/webots-state/` rather than your home folder, with telemetry and the
update check off.

## Setting up

    mkdir -p .deps/webots-dl .deps/webots-R2027a
    curl -L -o .deps/webots-dl/webots-R2027a-x86-64.tar.bz2 \
      https://github.com/cyberbotics/webots/releases/download/R2027a/webots-R2027a-x86-64.tar.bz2
    sha256sum .deps/webots-dl/webots-R2027a-x86-64.tar.bz2
    tar -xjf .deps/webots-dl/webots-R2027a-x86-64.tar.bz2 -C .deps/webots-R2027a

The tarball is 150 MB and unpacks to 460 MB. Its SHA-256, as GitHub lists it,
is `4212cf2f548e1299337bc861d1034bcdf8aca75b6e7600842f82446b7cf2be53`. To use
a Webots installed elsewhere, set `WEBOTS_HOME`.

On NixOS, `spike.sh` builds [fhs.nix](../fhs.nix) the first time. It is a
buildFHSEnv shell holding the system libraries the tarball looks for in
`/usr/lib` but does not bundle: libGLU, sndio, xcb-util and a few common ones.
Here it took 2 MB from the Nix cache, and `xvfb-run` another 1 MB.

## What was checked

| Check | Result |
|---|---|
| The supervisor builds as C++11 with `-fno-exceptions -fno-rtti` | yes, with no warnings under `-Wall -Wextra`. It uses only Webots' C API; `libController` is plain C and needs only libc and libm |
| Webots runs from the tarball on NixOS | yes, in the FHS shell |
| The UHD 620 draws it | yes: `webots-bin` holds `/dev/dri/renderD128` with the i915 driver, and used the GPU's render engine for 10 s of a 16 s session |
| Batch mode | yes: `--batch --mode=fast --no-rendering` played 401 steps (6.4 s of simulated time) in 0.13 s; the whole command, compiling included, took 2.2 s |
| Without a screen | yes, with `xvfb-run` and software rendering |
| MP4 | yes: 1280×720 H.264, 200 frames |
| HTML5 animation | yes, also without rendering; it plays in a browser when served over HTTP |
| A picture of the 3D view | yes, as PNG |
| Moving a robot from the supervisor | the pose Webots reports at the end is exactly the one set: x 0.2 m, y 0, heading π/2 |

## Findings for the next phases

- **Animations need the internet.** The exported page loads Webots' web
  player from cyberbotics.com: about 180 files, including a WebAssembly
  renderer, plus a logo from raw.githubusercontent.com. Webots' guide also says
  to serve it over HTTP, as browsers do not let a page opened from disk read
  its scene files. It cannot replace the viewer, which works offline from one
  file.
- **Animations can reveal local paths.** The animation's JSON stores the
  absolute path of each label's font, such as
  `/home/<user>/…/resources/fonts/Arial.ttf`. An animation meant for others
  should have no labels, or that path rewritten.
- **Movies take real time.** Webots draws every frame it records. On this
  display, fast mode keeps to the screen's 60 Hz: 6.4 s of simulated time took
  6.7 s. Under `xvfb-run`, with software rendering, it took 40 s and four
  minutes of processor time. At the spike's 160 ms a round, a 2000-round match
  is 5 minutes of film: at least 6 minutes to record on this GPU, over half an
  hour without one.
- **Frames come every 32 ms.** With `basicTimeStep 16` and the default 60 FPS,
  the movie (31.25 frames a second) and the animation are both sampled every
  32 ms of simulated time.
- **Supervisor writes land on the next step.** A field set before
  `wb_robot_step` takes effect at the start of that step and reads back exactly
  afterwards, so the director's own checks can compare poses exactly.
- **The GPU works hard even for a small scene.** In the GUI the render engine
  was busy about 60 % of the time for this one-robot maze, with Webots' default
  shadows and ambient occlusion. A 15×15 maze with eight robots may need those
  turned down; that was not measured.
- **Start-up is quick once warm.** The very first start took 11.5 s; after
  that, starting Webots, playing the path and quitting takes about 2 s.
- **NixOS quirks, handled in `spike.sh`.** The fontconfig bundled with Webots
  cannot read NixOS's newer `/etc/fonts` and printed 45 errors and warnings a
  run, so Webots now sees only the fonts it ships
  (`.deps/webots-state/fonts.conf`). Separately, Qt reads a settings section
  called `[General]` as keys outside any section, so Webots' own `General` keys
  must be written as `[%General]`.
- **What Webots contacts.** Its source shows two network uses. It checks
  `api.github.com` for a newer release when it starts with dialogs allowed (on
  by default, off here; `--batch` never checks). It sends telemetry only if
  that is ticked in its first-launch dialog, and then only for worlds that ship
  with Webots. The spike's world uses built-in nodes only, so Webots fetches
  nothing else.
- **Exported PNGs are uncompressed**, 2.7 MB at 1280×720.

## Not checked

- Ubuntu, the `.deb`, the Docker image, or any other GPU.
- A full-size maze, more than one robot, or a path longer than 34 rounds.
- Reading a replay; that is phase 2.
- Whether Webots gives the same result twice. Here it only shows a match that
  has already been decided, so nothing depends on it.

## Files

| File | What it is |
|---|---|
| [worlds/spike.wbt](worlds/spike.wbt) | the maze, from built-in nodes only, with the station at (2, 1) |
| [controllers/spike_director/spike_director.cpp](controllers/spike_director/spike_director.cpp) | the supervisor |
| [spike.sh](spike.sh) | builds and runs everything above |
| [fhs.nix](../fhs.nix) | the NixOS FHS shell for the Webots tarball |
