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
* There is no TOML configuration yet; `s2w-emu` takes command-line flags.
* Each emulator is one QEMU process and boot takes real work. Nothing has been
  optimised for tournament throughput.

## Matches and the SDK

* Two-robot matches run (`s2w-match --elf A --elf B`) and were tried by hand,
  but the automated tests cover one robot. Two-robot tests come with
  Milestone 4, along with energy and the fairness checks.
* Every robot's emulator gets the same guest RNG seed, so identical firmware in
  both slots makes identical random choices. Milestone 4 decides whether that
  stays.
* Abilities are refused (`RESULT_UNAVAILABLE`) until Milestone 5.
* The SDK, ESP-IDF's UART driver and the FreeRTOS tick cost about 11,000
  instructions per round in a loop that reads every round: about a ninth of the
  budget. Every robot pays it, but it has not been optimised.
* Boot gets a fixed 4,000,000 ticks before round 1, about twice what ESP-IDF
  needs. Work done before `robot_init()` comes out of that boot budget, not the
  round budget, but the maze is not known then.
* Robots run one after another, so host time grows with the number of robots.
  A 1,000-round match with one robot takes about 2 seconds.
* Nothing is recorded for replay yet (Milestone 6); `s2w-match --trace` prints
  the rounds.
* The explorer example's map fits mazes up to about 60 x 60 cells.

## World simulator

* Grid model: robots sit in cells and turn in 90-degree steps. There is no
  continuous motion, slip or acceleration.
* A robot blocks another robot's distance sensor at the edge of its cell, not
  at its body.
* The radar ignores walls entirely; a real radio signal would be weakened by them.
* No battery or health yet. Doors, obstacles, traps and energy cells are not planned.
* Equal start distance means equal shortest-path length only. The turns on
  each path, and the maze around each start, differ.
