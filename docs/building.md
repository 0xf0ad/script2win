# Building and testing

Works on x86-64 Linux distributions that have the packages below in recent
enough versions; the [tested](#tested-distributions) ones are listed at the
end.

## What you need

| | Minimum | Needed for |
|---|---|---|
| glib | 2.66 | QEMU 9.2 |
| Python | 3.8, with `venv` support (and `tomli` before 3.11) | QEMU's build |
| GCC or Clang | GCC 7.4 or Clang 10 | everything |
| CMake | 3.16 | the runner and tests |
| ESP-IDF | 6.x (tested: 6.1.1) | building firmware |
| bubblewrap | any | the sandbox (optional) |
| Webots | R2027a | watching matches in 3D (optional; [webots.md](webots.md#setting-it-up)) |

glib rules out older releases such as Ubuntu 20.04 and RHEL 8. ARM64 has not
been tried.

## 1. Install the packages

Debian and Ubuntu:

```bash
sudo apt install git build-essential ninja-build pkg-config python3 python3-venv python3-tomli libglib2.0-dev libpixman-1-dev libgcrypt20-dev libseccomp-dev zlib1g-dev libfdt-dev cmake bubblewrap
```

Fedora (the RHEL 9 family needs the CRB repository for some of these):

```bash
sudo dnf install git-core diffutils gcc gcc-c++ make ninja-build pkgconf-pkg-config python3 glib2-devel pixman-devel libgcrypt-devel libseccomp-devel zlib-devel libfdt-devel cmake bubblewrap
```

Alpine:

```bash
sudo apk add bash git build-base samurai pkgconf python3 glib-dev pixman-dev libgcrypt-dev libseccomp-dev zlib-dev dtc-dev linux-headers cmake bubblewrap
```

NixOS: `nix-shell` in the repository root provides everything except ESP-IDF.

Elsewhere: git, diff, a C/C++ compiler, ninja, pkg-config, Python 3 (with
tomli before 3.11), CMake, bubblewrap, and the development files for glib,
pixman, libgcrypt, libseccomp and zlib. libfdt is optional; without it QEMU's
build downloads its own. `emulator/qemu/build.sh` lists anything missing.

## 2. Install ESP-IDF

Follow Espressif's
[Linux setup guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32c3/get-started/linux-macos-setup.html)
for ESP-IDF 6.x with the ESP32-C3 target. `scripts/build-firmware.sh` looks
for it in an environment set up with `export.sh`, then `$IDF_ACTIVATE`,
`$IDF_PATH`, an EIM install in `~/.espressif`, and `~/esp/esp-idf`. Running
firmware someone else built needs only esptool 5 or later.

## 3. Build and test

From the repository root:

```bash
emulator/qemu/build.sh
```

```bash
scripts/build-firmware.sh
```

```bash
cmake -B build && cmake --build build
```

```bash
ctest --test-dir build --output-on-failure
```

* The QEMU build downloads about 200 MB of source and takes several minutes.
* `build-firmware.sh` builds the probe, the three example robots and the three
  test firmware; give it names or paths to build only those.
* CMake finds esptool in ESP-IDF's environment or usual install locations,
  then in `python3`; `-DS2W_ESPTOOL_PYTHON=/path/to/python` chooses one.
* `ctest` runs five suites: the simulator (seconds), the emulator, matches,
  replays (the tournament test alone takes about 80 seconds) and Webots.
  Tests whose firmware is not built are skipped, and so is the one Webots
  test that runs Webots, without it. With CMake older than 3.20, run `ctest`
  inside `build`.
* If Webots is installed ([webots.md](webots.md#setting-it-up)), CMake finds
  it and builds the director, the program that plays replays in it. Install
  it before configuring, or configure again after.

## Trying it

A robot alone, then the saboteur against the explorer, recorded:

```bash
./build/competition/s2w-match --elf firmware/examples/explorer/build/explorer.elf --seed 7
```

```bash
./build/competition/s2w-match --elf firmware/examples/saboteur/build/saboteur.elf --elf firmware/examples/explorer/build/explorer.elf --seed 1 --record match.jsonl
```

Check the recording by playing it again, then make a page to watch it in a
browser ([replay.md](replay.md)):

```bash
./build/competition/s2w-replay --verify match.jsonl
```

```bash
./build/competition/s2w-replay --html match.jsonl
```

The same match in 3D, if Webots is installed ([webots.md](webots.md)):

```bash
./build/competition/s2w-webots match.jsonl
```

```bash
webots/run-webots.sh match-webots/worlds/match.wbt
```

A tournament, after listing the robots' names and firmware paths in
`robots.txt` ([tournament.md](tournament.md)):

```bash
./build/competition/s2w-tournament robots.txt --out results --seeds 2
```

How the robots used each ability in it, and whether they won more when they
did ([ability-analysis.md](ability-analysis.md)):

```bash
./build/competition/s2w-abilities results
```

The native agents, without the emulator:

```bash
./build/simulator/s2w-sim --seed 7 --size 11x9 --robots 2
```

The stress tools repeat emulator runs and whole matches to measure how often
identical runs diverge ([determinism.md](determinism.md)). They are slow and
load every core:

```bash
./build/tests/determinism_stress 200 24 600
```

```bash
./build/tests/match_stress 400 8
```

## The sandbox

`s2w-emu` runs QEMU inside bubblewrap, which needs unprivileged user
namespaces. Some systems turn them off: hardened kernels, Ubuntu 23.10 and
later through AppArmor, and nearly all containers and CI runners. To check:

```bash
bwrap --unshare-all --ro-bind / / --proc /proc --dev /dev true && echo works
```

Where it does not work, `s2w-emu` and `s2w-match` refuse to run, and say why,
unless given `--no-sandbox`; QEMU's own seccomp filter still applies. The
tests run QEMU without it and skip the isolation test.

## Talking to a firmware by hand

```bash
./build/emulator/s2w-emu --elf firmware/examples/m1_probe/build/m1_probe.elf --rounds 33 --send "30:PING hello" --send "31:TIME" --send "32:RAND"
```

The probe's commands are listed at the top of
`firmware/examples/m1_probe/main/probe_main.c`.

## Changing the QEMU patches

`build.sh` applies the patches to `.deps/qemu-src`. After changing one, delete
`.deps/qemu-src` and `.deps/qemu-build` and run it again.

## Tested distributions

December 2026, x86-64. Each was built from scratch with the packages above and
its own compiler, CMake, Python and bubblewrap, and all 20 tests passed on
each, the sandbox test included. That was before Milestones 2 to 6, whose
tests have run on NixOS only.

| Distribution | C library | Compiler | CMake | Python |
|---|---|---|---|---|
| NixOS 27.05 | glibc 2.44 | GCC 16.2, Clang 21.1 | 4.5 | 3.12 |
| Fedora 45 | glibc 2.44 | GCC 16.2 | 4.3 | 3.15 |
| Ubuntu 22.04 | glibc 2.35 | GCC 11.4 | 3.22 | 3.10 |
| Alpine 3.24 | musl | GCC 15.2 | 4.2 | 3.14 |

Fedora, Ubuntu and Alpine ran in their own root filesystems inside
bubblewrap, on the same kernel and hardware. ESP-IDF ran only on NixOS; the
others used the same firmware binary. Not tried: Debian, Arch, openSUSE,
ARM64, and Ubuntu 23.10+ with its AppArmor restrictions.
