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
* Abilities are refused (`RESULT_UNAVAILABLE`) until Milestone 5.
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
* Firmware built against the Milestone 3 SDK (protocol 1) does not work with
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

## World simulator

* Grid model: robots sit in cells and turn in 90-degree steps. There is no
  continuous motion, slip or acceleration.
* A robot blocks another robot's distance sensor at the edge of its cell, not
  at its body.
* The radar ignores walls entirely; a real radio signal would be weakened by them.
* No health yet. Doors, obstacles, traps and energy cells are not planned.
* Equal start distance means equal shortest-path length only. The turns on
  each path, and the maze around each start, differ.
