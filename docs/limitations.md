# Limitations

## Fidelity

* Instructions are counted, not cycles. All instructions cost the same; there are
  no cache misses or stalls.
* DMA and the crypto accelerators finish in zero virtual time, so work moved onto
  them is nearly free.
* Many peripherals are stubs or absent; see
  [qemu-research.md](qemu-research.md). Participants should treat only the CPU,
  memory, timers, UARTs and flash as available.
* The emulated CPU runs about 2 million instructions per second of guest time at
  the default settings, far below the real chip.

## Determinism

See [determinism.md](determinism.md). In short: tested on one machine with one
build; not proven, and not tested across hosts.

## Security

* QEMU's device models are not a hardened security boundary. The sandbox reduces
  what a compromised QEMU could reach; run untrusted submissions on a machine or
  VM you can afford to lose.
* No CPU, memory or disk limits are placed on the QEMU process.
* The sandbox exposes system directories read-only so QEMU can load its
  libraries: `/usr`, `/lib*`, the dynamic linker's cache, and the Nix or Guix
  store where there is one.
* The sandbox needs unprivileged user namespaces. Where they are disabled
  (common in containers), `s2w-emu` only runs with `--no-sandbox`.
* A participant's ELF is parsed by `esptool` on the host, outside the sandbox.
* Without bubblewrap (`--no-sandbox`) only the seccomp filter applies.

## Operation

* A host watchdog (60 s without progress by default) abandons a run with an
  error. Such a run must be voided, never scored.
* Participants must build with ESP-IDF's default single-app partition layout.
  Only ELFs built with ESP-IDF v6.1.1 have been tried, against that build's
  bootloader.
* The platform bootloader and partition table are currently taken from the probe
  firmware's build.
* `s2w-match` reads a TOML settings file, but only a small part of TOML
  ([configuration.md](configuration.md)). `s2w-emu` and `s2w-sim` take
  command-line flags only.
* Each emulator is one QEMU process and boot takes real work.

## Matches and the SDK

* Two-robot matches are tested for reproducibility and for isolation between
  the robots, with a handful of firmware pairs and mazes. Fairness between the
  two slots rests on the rules (equal budget, battery, prices and start
  distance) and on these tests. It has not been measured statistically over
  many firmware matches; the native agents' 500 races are the only such count.
* The two starts differ (see the World simulator section). A tournament
  should play each pairing twice, with the slots swapped; that comes with
  Milestone 6.
* The SDK, ESP-IDF's UART driver and the FreeRTOS tick cost about 11,000
  instructions per round in a loop that reads every round: about a ninth of the
  budget, and as many energy units. Every robot pays it, but it has not been
  optimised.
* Boot gets a fixed 4,000,000 ticks before round 1, about twice what ESP-IDF
  needs. Work done before `robot_init()` comes out of that boot budget, not the
  round budget, but the maze is not known then. The boot's instructions are
  charged to the battery like any others.
* A 1,000-round match takes 1 to 2 seconds of host time on the test machine,
  with one robot or two: the robots of a round run at once, in separate QEMU
  processes. Nothing has been optimised for tournament throughput.
* Nothing is recorded for replay yet (Milestone 6); `s2w-match --trace` prints
  the rounds, and `--print-config` the settings.
* The explorer example's map fits mazes up to about 60 x 60 cells.
* Firmware built against an older SDK (protocol 1 or 2) does not work with
  this host; `s2w-match` says so. Rebuild it.

## Energy

* The model is a rule, not physics: a fixed price per instruction, reading,
  cell and quarter turn. Real power use depends on clock speed, peripherals
  and load; none of that is modelled.
* Instructions are counted, not cycles, so every instruction costs the same
  (see Fidelity). Work moved to DMA or the crypto accelerators executes few
  instructions and is therefore nearly free.
* An idle CPU costs nothing, and neither does reading the battery level.
* A charge the battery cannot cover takes what is left, so a robot's last move
  or turn can be cheaper than the price.
* The default prices are the brief's example values, measured against the
  example robots ([energy.md](energy.md)) but not tuned by real competitions.
* Native test agents pay for readings and motions but not for thinking.

## Abilities

See [abilities.md](abilities.md).

* The effects are rules, not physics. Sound and radio pass through walls; the
  jammer's signal falls with the square of the distance, with no walls or
  reflections; the hammer does no lasting damage.
* There is no health, and a robot is not told when it is hit.
* An ability's instructions are taken from the user's next round instead of
  being run as code: the chip has no such peripheral to emulate. Their price
  is a fixed setting, not measured. When they take the whole round (the
  hacker's, at the defaults), the firmware does not run in it at all.
* The defaults were set by hand and tried in a few dozen matches between
  the example robots, not balanced over many competitions. In those matches
  the saboteur's abilities cost the explorer up to 2.1 times as many rounds,
  mostly through the speaker, and the jammer's price left saboteurs with
  little energy: two saboteurs ran out in three of ten tries.
* The hacker reports one robot, the nearest, never all of them. Matches have
  up to eight robots (`S2W_MAX_ROBOTS`); more would need a bigger digit in
  the viewer and new colours, not new rules.
* The saboteur example is a demonstration, not a strong player.

## Replays and tournaments

* A replay names its firmware by SHA-256 but not the QEMU build, ROMs,
  bootloader or partition table it was played with. Checking it with
  different ones may find a difference that is not a change to the replay.
* A replay is not signed. Checking it shows whether the match it describes is
  the one its settings and firmware play; the viewer shows whatever the file
  says, checked or not.
* Checking plays the whole match again, so it takes as long as the match.
  Tournaments check every match by default and take twice as long.
* A replay keeps at most `--record-console` bytes of each robot's console per
  round (2048 by default). The rest is not in the file, but it is in the report
  digest, so a change to it is still found when checking.
* Only matches set up from settings can be checked: starts chosen with
  `s2w_match_place()` (the tests use it) are not played again.
* The viewer draws robots between cells as moving smoothly; the world only
  knows which cell a robot is in and how many rounds its motion has left. The
  hacker's line starts at the hacker's cell at the end of its round.
* A replay of 2,000 rounds is about 700 KB, and its page holds it again, with
  75 KB of viewer: a tournament of 60 full-length matches writes about 90 MB.
* The viewer has been tried in Chromium only. It needs canvas and TextDecoder.
* Tournaments are round robins of two-robot matches: *n* robots on *s* seeds
  play *n*(*n* − 1)·*s* matches. Matches of more robots are played with
  `s2w-match` only. There is no rating carried from one
  tournament to the next.
* A tournament folder can only be finished with exactly the same robots,
  firmware, seeds, settings and console limit. `--standings` lists void
  matches as not played: the reasons were printed when they were played.
* The leaderboard shows seeds as JavaScript numbers, exact up to 2^53; the
  files hold them exactly.

## World simulator

* Grid model: robots sit in cells and turn in 90-degree steps. There is no
  continuous motion, slip or acceleration.
* A robot blocks another robot's distance sensor at the edge of its cell, not
  at its body.
* The radar ignores walls entirely; a real radio signal would be weakened by them.
* No health. Doors, obstacles, traps and energy cells are not planned.
* Equal start distance means equal shortest-path length only. The turns on
  each path, and the maze around each start, differ.
