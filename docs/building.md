# Building and testing

Works on any x86-64 Linux distribution that has the packages below in recent
enough versions. The [tested](#tested-distributions) list is at the end.

## What you need

| | Minimum | Needed for |
|---|---|---|
| glib | 2.66 | QEMU 9.2 |
| Python | 3.8, with `venv` support (and `tomli` before 3.11) | QEMU's build |
| GCC or Clang | GCC 7.4 or Clang 10 | everything |
| CMake | 3.16 | the runner and tests |
| ESP-IDF | 6.x (tested: 6.1.1) | building firmware |
| bubblewrap | any | the sandbox (optional) |

glib rules out older releases such as Ubuntu 20.04 and RHEL 8. ARM64 has not
been tried; nothing in this code is specific to x86-64.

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

NixOS: `nix-shell` in the repository root provides everything except ESP-IDF;
run the commands below inside it.

Other distributions: install git, diff, a C/C++ compiler, ninja, pkg-config,
Python 3 (plus tomli before 3.11), CMake, bubblewrap, and the development files
for glib, pixman, libgcrypt,
libseccomp and zlib. libfdt is optional: without it, QEMU's build downloads its
own. `emulator/qemu/build.sh` lists anything it finds missing.

## 2. Install ESP-IDF (to build firmware)

Follow Espressif's
[Linux setup guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32c3/get-started/linux-macos-setup.html)
for ESP-IDF 6.x, with the ESP32-C3 target. `scripts/build-firmware.sh` finds it
through, in order: an environment already set up with `export.sh`,
`$IDF_ACTIVATE` (an EIM activation script), `$IDF_PATH`, an EIM install in
`~/.espressif`, then `~/esp/esp-idf`.

Running firmware someone else built needs only esptool 5 or later, for
example `pip install 'esptool>=5'` in a virtual environment.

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

The QEMU build downloads about 200 MB of source and takes several minutes.
`build-firmware.sh` builds the probe, the three example robots (wall follower,
explorer, saboteur) and the three test firmware (`sdk_check`, `ability_check`
and `hog`); give it names or paths to build just those. With CMake older than
3.20, run `ctest` from inside `build` instead.

CMake looks for esptool in the active ESP-IDF environment, in ESP-IDF's usual
install locations, then in `python3`. To choose one, add
`-DS2W_ESPTOOL_PYTHON=/path/to/python` to the first `cmake` command.

`ctest` runs four suites: the simulator tests (seconds, no emulator), the
emulator tests, the match tests (real firmware driving robots), and the replay
tests (recording, checking, tournaments and pages; the tournament test alone
takes about 80 seconds). Tests whose firmware has not been built are reported
as skipped.

To watch firmware solve a maze:

```bash
./build/competition/s2w-match --elf firmware/examples/explorer/build/explorer.elf --seed 7
```

Two robots racing, with the settings from a file:

```bash
./build/competition/s2w-match --config configs/default.toml --elf firmware/examples/explorer/build/explorer.elf --elf firmware/examples/wall_follower/build/wall_follower.elf --seed 2
```

The saboteur against the explorer, with abilities, then without:

```bash
./build/competition/s2w-match --elf firmware/examples/saboteur/build/saboteur.elf --elf firmware/examples/explorer/build/explorer.elf --seed 5
```

```bash
./build/competition/s2w-match --elf firmware/examples/saboteur/build/saboteur.elf --elf firmware/examples/explorer/build/explorer.elf --seed 5 --no-abilities
```

Record a match, check it by playing it again, and turn it into a page to
watch in a browser ([replay.md](replay.md)):

```bash
./build/competition/s2w-match --elf firmware/examples/saboteur/build/saboteur.elf --elf firmware/examples/explorer/build/explorer.elf --seed 1 --record match.jsonl
```

```bash
./build/competition/s2w-replay --verify match.jsonl
```

```bash
./build/competition/s2w-replay --html match.jsonl
```

A tournament between the example robots, with its leaderboard in
`results/index.html` ([tournament.md](tournament.md)); write the robots'
names and firmware paths in `robots.txt` first:

```bash
./build/competition/s2w-tournament robots.txt --out results --seeds 2
```

The same with the native agent, without the emulator:

```bash
./build/simulator/s2w-sim --seed 7 --size 11x9 --robots 2
```

Optional: measure how often identical runs diverge (slow; loads every core):

```bash
./build/tests/determinism_stress 200 24 600
```

The same for whole two-robot matches, 8 at a time, then for two saboteurs
using their abilities on each other:

```bash
./build/tests/match_stress 400 8
```

```bash
./build/tests/match_stress 160 8 2 sabotage
```

## The sandbox

`s2w-emu` runs QEMU inside bubblewrap, which needs unprivileged user
namespaces. Most distributions allow them. Some systems turn them off:
hardened kernels, Ubuntu 23.10 and later through AppArmor, and nearly all
containers and CI runners. To check:

```bash
bwrap --unshare-all --ro-bind / / --proc /proc --dev /dev true && echo works
```

Where the sandbox does not work:

* `s2w-emu` and `s2w-match` refuse to run, and say why, unless given
  `--no-sandbox`. QEMU's own seccomp filter still applies.
* The tests run QEMU without it and report the isolation test as skipped.

## Talking to a firmware by hand

```bash
./build/emulator/s2w-emu --elf firmware/examples/m1_probe/build/m1_probe.elf --rounds 33 --send "30:PING hello" --send "31:TIME" --send "32:RAND"
```

The probe firmware's commands are listed at the top of
`firmware/examples/m1_probe/main/probe_main.c`.

## Changing the QEMU patches

`build.sh` applies the patches to `.deps/qemu-src`. If you change a patch after
that directory has been prepared, delete `.deps/qemu-src` and `.deps/qemu-build`
and run it again.

## Tested distributions

December 2026, x86-64. Each was built from scratch with the package list above
and its own compiler, CMake and Python, then ran the full test suite with its
own bubblewrap. All 20 tests passed on each, including the sandbox test.
That was before Milestones 2 to 5; their tests have run on NixOS only.

| Distribution | C library | Compiler | CMake | Python |
|---|---|---|---|---|
| NixOS 27.05 | glibc 2.44 | GCC 16.2, Clang 21.1 | 4.5 | 3.12 |
| Fedora 45 | glibc 2.44 | GCC 16.2 | 4.3 | 3.15 |
| Ubuntu 22.04 | glibc 2.35 | GCC 11.4 | 3.22 | 3.10 |
| Alpine 3.24 | musl | GCC 15.2 | 4.2 | 3.14 |

Fedora, Ubuntu and Alpine ran in their own root filesystems inside
bubblewrap, not on their own kernels or hardware. ESP-IDF ran only on NixOS;
the others used the same firmware binary. Not tried: Debian, Arch, openSUSE,
ARM64, and Ubuntu 23.10+ with its AppArmor restrictions.
