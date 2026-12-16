# Limitations

## Fidelity

* Instructions are counted, not cycles. Every instruction costs the same;
  there are no cache misses or stalls.
* DMA and the crypto accelerators finish in zero virtual time, so work moved
  onto them is nearly free, in time and in energy.
* Many peripherals are stubs or absent ([qemu-research.md](qemu-research.md)).
  Treat only the CPU, memory, timers, UARTs and flash as available.
* The emulated CPU runs about 2 million instructions per second of guest time
  at the defaults, far below the real chip.

## Determinism

Tested on one machine with one build; not proven, and not tested across hosts
([determinism.md](determinism.md)).

## Security

* QEMU's device models are not a hardened security boundary. The sandbox
  reduces what a compromised QEMU could reach; run untrusted submissions on a
  machine or VM you can afford to lose.
* No CPU, memory or disk limits are placed on the QEMU process.
* The sandbox exposes system directories read-only so QEMU can load its
  libraries: `/usr`, `/lib*`, the dynamic linker's cache, and the Nix or Guix
  store where there is one.
* The sandbox needs unprivileged user namespaces. Where they are disabled
  (common in containers), `s2w-emu` runs only with `--no-sandbox`, and then
  only the seccomp filter applies.
* A participant's ELF is parsed by `esptool` on the host, outside the
  sandbox.

## Operation

* A host watchdog (60 s without progress by default) abandons a run with an
  error. Such a run must be voided, never scored.
* Participants must build with ESP-IDF's default single-app partition layout.
  Only ELFs built with ESP-IDF v6.1.1 have been tried, against that build's
  bootloader, which is currently taken from the probe firmware's build along
  with the partition table.
* `s2w-match` reads only a small part of TOML
  ([configuration.md](configuration.md)); `s2w-emu` and `s2w-sim` take
  command-line flags only.
* Each emulator is one QEMU process, and boot takes real work.

## Matches and the SDK

* Matches are tested for reproducibility with two to eight robots, and for
  isolation between two robots, with a handful of firmware and mazes. Fairness
  between the slots rests on the rules (equal budget, battery, prices and
  start distance) and on these tests. It has not been measured statistically
  over many firmware matches; the native agents' 500 races are the only such
  count.
* The starts differ (see [World simulator](#world-simulator)), so a tournament
  plays each pairing twice, with the slots swapped
  ([tournament.md](tournament.md)).
* The SDK, ESP-IDF's UART driver and the FreeRTOS tick cost about 11,000
  instructions a round in a loop that reads every round: about a ninth of the
  budget, and as many energy units. Every robot pays it; it has not been
  optimised.
* Boot gets a fixed 4,000,000 ticks, about twice what ESP-IDF needs. Work
  before `robot_init()` comes out of the boot budget rather than the rounds',
  but the maze is not known then, and its instructions are charged to the
  battery like any others.
* A 1,000-round match takes 1 to 2 seconds of host time on the test machine,
  with one robot or two. Nothing has been optimised for tournament
  throughput.
* The explorer example's map fits mazes up to about 60 × 60 cells.
* Firmware built against an older SDK (protocol 1 or 2) does not work with
  this host; `s2w-match` says so.

## Energy

* The model is a rule, not physics: a fixed price per instruction, reading,
  cell and quarter turn. Clock speed, peripherals and load are not modelled.
* Instructions are counted, not cycles, so work moved to DMA or the crypto
  accelerators executes few instructions and is nearly free.
* An idle CPU costs nothing, and neither does reading the battery level.
* A charge the battery cannot cover takes what is left, so a robot's last
  move or turn can be cheaper than the price.
* The default prices are the brief's example values, measured against the
  example robots ([energy.md](energy.md)) but not tuned by real competitions.
* Native test agents pay for readings and motions but not for thinking.

## Abilities

* The effects are rules, not physics. Sound and radio pass through walls; the
  jammer's signal falls with the square of the distance, with no walls or
  reflections; the hammer does no lasting damage.
* There is no health, and a robot is not told when it is hit.
* An ability's instructions are taken from the user's next round instead of
  being run as code, since the chip has no such peripheral to emulate. Their
  price is a fixed setting, not measured. When they take the whole round (the
  hacker's, at the defaults), the firmware does not run in it at all.
* The defaults were set by hand and tried in a few dozen matches between the
  example robots, not balanced over many competitions. In those matches the
  saboteur's abilities cost the explorer up to 2.1 times as many rounds,
  mostly through the speaker, and the jammer's price left saboteurs with
  little energy: two saboteurs ran out in three of ten tries.
* The hacker reports one robot, the nearest, never all of them.
* `s2w-abilities` finds associations, not causes: robots choose when to use
  an ability, and a robot that falls behind has more rounds to use one in.
  Only a second tournament with the ability switched off compares like with
  like, and its interval is approximate
  ([ability-analysis.md](ability-analysis.md#what-a-result-means)).
* Matches have at most eight robots (`S2W_MAX_ROBOTS`); more would need a
  bigger digit in the viewer and new colours, not new rules.
* The saboteur example is a demonstration, not a strong player.

## Replays and tournaments

* A replay names its firmware by SHA-256 but not the QEMU build, ROMs,
  bootloader or partition table. Checking it with different ones may find a
  difference that is not a change to the replay.
* A replay is not signed. Checking shows whether the match it describes is the
  one its settings and firmware play; the viewer shows whatever the file says,
  checked or not.
* Checking plays the whole match again, so tournaments, which check every
  match by default, take twice as long.
* A replay keeps at most `--record-console` bytes of each robot's console per
  round (2048 by default). The rest is not in the file, but it is in the
  report digest, so a change to it is still found when checking.
* Only matches set up from settings can be checked: starts chosen with
  `s2w_match_place()`, as some tests do, are not played again.
* The viewer draws robots moving smoothly between cells; the world only knows
  a robot's cell and how many rounds its motion has left. The hacker's line
  starts at the hacker's cell at the end of its round.
* A 2,000-round replay is about 700 KB and its page holds it again, with 75 KB
  of viewer: 60 full-length matches write about 90 MB.
* The viewer has been tried in Chromium only. It needs canvas and
  TextDecoder.
* Tournaments are round robins of two-robot matches; matches of more robots
  are played with `s2w-match` only. No rating carries from one tournament to
  the next.
* Replays and tournament folders from before a match nobody finished became
  a draw cannot be used with the new tools. They refuse version 1 replays,
  and `s2w-tournament` cannot finish or rank again a folder whose results
  include such a match: it calls the line not a result of this tournament.
  Pages already written still open.
* A tournament folder can only be finished with exactly the same robots,
  firmware, seeds, settings and console limit. `--standings` lists void
  matches as not played; the reasons were printed when they were played.
* The leaderboard shows seeds as JavaScript numbers, exact up to 2^53; the
  files hold them exactly.

## Webots

Watching matches in Webots ([webots.md](webots.md)) is optional, and nothing
about a match depends on it.

* It has been tried only on NixOS, from Cyberbotics' R2027a tarball in an FHS
  shell, with an Intel UHD 620 and with software rendering under `xvfb-run`.
  Other distributions, the `.deb`, the Docker image and other graphics cards
  were not tried.
* Webots only shows a replay. Whether it draws the same frames twice was not
  tested; no result depends on it.
* The keys were not tried by hand in a Webots window. The director's playing,
  marks, following and recording were checked in batch mode and in pictures
  and movies.
* Lines the viewer draws dashed or dotted are solid or faint in Webots, and
  thin ones, such as the square round a robot a hacker found, are hard to see
  in a small view. Once, a ring's previous size showed faintly for a frame.
* Large mazes and eight robots were checked without rendering only; how fast
  a graphics card draws them was not measured. Software rendering is slow.
* Following a match, the director cannot tell that `s2w-match` has stopped
  without writing its last line, as when a match is void or killed: it waits
  at the newest round. It notices a new match recorded over the file while it
  follows only if the file is then shorter than what it has read; when it
  starts, it refuses any replay other than the one its world was made from.
* The example robots play several hundred rounds a second, faster than
  Webots starts, so following them mostly lets you start watching before the
  match ends.
* A movie takes about as long to record as its film with a graphics card, and
  about ten times as long with software rendering.
* An animation loads Webots' web player from cyberbotics.com and must be
  served over HTTP, so, unlike the viewer, it does not work offline or from
  disk. It has no labels, because Webots would store their font's full path,
  which names your home folder, in it.
* A project points at its replay by full path, and holds a 1.3 MB copy of the
  director; moving the replay means writing the project again.

## World simulator

* Grid model: robots sit in cells and turn in 90-degree steps. There is no
  continuous motion, slip or acceleration.
* A robot blocks another's distance sensor at the edge of its cell, not at
  its body.
* The radar ignores walls entirely; a real radio signal would be weakened by
  them.
* No health. Doors, obstacles, traps and energy cells are not planned.
* Equal start distance means equal shortest-path length only. The turns on
  each path, and the maze around each start, differ.
