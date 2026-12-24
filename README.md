# script2win

A programming competition for robots that run real firmware. You write the
software for a small robot in C, for the ESP32-C3 microcontroller. It runs
unchanged in an emulator and drives the robot through a random maze; the
first robot to reach the station wins. No hardware is needed.

Every robot gets the same processing budget each round, the same battery
and the same prices, so the better program wins, not the faster computer.

## How a match works

1. Each robot's firmware boots in its own emulator, a patched QEMU.
2. Every round, each robot runs for exactly 100,000 instructions, 51.2 ms of
   the chip's time. It can ask to move, read its sensors, or use one of four
   abilities that hinder or find the other robots.
3. The world applies every robot's requests together and charges each
   battery.
4. The first robot to reach the station wins. Robots that arrive in the same
   round draw, and so do robots that never arrive.

Matches are recorded and can be watched in a browser, or in 3D with Webots.
A tournament plays every pair of robots on several mazes, from both starts,
and ranks them.

## Install

You need x86-64 Linux with:

| | Version | For |
|---|---|---|
| glib | 2.66 or later (not on Ubuntu 20.04 or RHEL 8) | QEMU |
| Python | 3.8 or later, with `venv` (and `tomli` before 3.11) | QEMU's build |
| GCC or Clang | GCC 7.4 or Clang 10 | everything |
| CMake | 3.16 | the tools and tests |
| ESP-IDF | 6.x (tested: 6.1.1) | building firmware |
| bubblewrap | any | the sandbox (recommended) |
| Webots | R2027a | watching in 3D (optional) |

The packages on Debian and Ubuntu:

```bash
sudo apt install git build-essential ninja-build pkg-config python3 python3-venv python3-tomli libglib2.0-dev libpixman-1-dev libgcrypt20-dev libseccomp-dev zlib1g-dev libfdt-dev cmake bubblewrap
```

On Fedora (RHEL 9 and its clones need the CRB repository):

```bash
sudo dnf install git-core diffutils gcc gcc-c++ make ninja-build pkgconf-pkg-config python3 glib2-devel pixman-devel libgcrypt-devel libseccomp-devel zlib-devel libfdt-devel cmake bubblewrap
```

On Alpine:

```bash
sudo apk add bash git build-base samurai pkgconf python3 glib-dev pixman-dev libgcrypt-dev libseccomp-dev zlib-dev dtc-dev linux-headers cmake bubblewrap
```

On NixOS, `nix-shell` in the repository gives you everything but ESP-IDF.
Elsewhere, install the same: git, diff, a C and C++ compiler, ninja,
pkg-config, Python, CMake, bubblewrap, and the development files for glib,
pixman, libgcrypt, libseccomp and zlib. `emulator/qemu/build.sh` lists
anything missing.

Install ESP-IDF 6.x for the ESP32-C3 with Espressif's
[Linux setup guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32c3/get-started/linux-macos-setup.html).
`scripts/build-firmware.sh` finds it through `export.sh`, `$IDF_ACTIVATE`,
`$IDF_PATH`, an EIM install in `~/.espressif`, or `~/esp/esp-idf`. To run firmware someone
else built, you only need esptool 5 or later.

Then, from the top of the repository, build QEMU, the firmware and the
tools, and run the tests:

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

* Building QEMU downloads about 200 MB and takes several minutes.
* `build-firmware.sh` builds the example robots and the tests' firmware;
  name projects to build only those, or your own.
* CMake finds esptool in ESP-IDF's environment, or in `python3`;
  `-DS2W_ESPTOOL_PYTHON=PATH` picks another Python.
* There are 137 tests. Those whose firmware is not built are skipped, and so
  is the one that needs Webots. With CMake before 3.20, run `ctest` inside
  `build`.

It has been built and tested on NixOS, Fedora 45, Ubuntu 22.04 and
Alpine 3.24 (x86-64, December 2026), the current version on NixOS only.
ARM64, Debian, Arch and Ubuntu 23.10 or later have not been tried.

### The sandbox

The tools run QEMU inside bubblewrap, which needs unprivileged user
namespaces. Hardened kernels, Ubuntu 23.10 and later, and most containers
and CI runners turn them off. To check:

```bash
bwrap --unshare-all --ro-bind / / --proc /proc --dev /dev true && echo works
```

Where it does not work, the tools refuse to run and say why. `--no-sandbox`
runs QEMU without it, behind its own seccomp filter only, and the tests then
skip the isolation test.

## Try it

Race the saboteur against the explorer, and write a page to watch it:

```bash
./build/competition/s2w --match --elf firmware/examples/saboteur/build/saboteur.elf --elf firmware/examples/explorer/build/explorer.elf --seed 1 --html match.html
```

Open `match.html` in a browser. For a tournament, list the robots in a
file, `robots.txt`:

```
saboteur  firmware/examples/saboteur/build/saboteur.elf
explorer  firmware/examples/explorer/build/explorer.elf
wall      firmware/examples/wall_follower/build/wall_follower.elf
```

```bash
./build/competition/s2w robots.txt --out results --allerretour 2
```

Then open `results/index.html`: the standings, and every match to watch.

## Read next

| To | Read |
|---|---|
| write a robot | [Writing a robot](docs/robots.md) |
| run matches and tournaments, watch them, change the rules | [Running a competition](docs/competition.md) |
| understand or change the platform | [How it works](docs/internals.md) |
