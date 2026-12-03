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
