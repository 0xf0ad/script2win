# How it works

For anyone who wants to understand or change the platform.

## The layout

```
emulator/qemu/      the QEMU build script, new QEMU files and patches
emulator/runner/    the emulator library, and s2w-emu
simulator/          the world: maze, robots, sensors, energy, abilities; s2w-sim
competition/        matches, settings, replays, tournaments; s2w and s2w-webots
viewer/             the match viewer and leaderboard: one HTML file
webots/             the Webots director, robot and station models, run-webots.sh
configs/            default.toml, the default settings
firmware/sdk/       the participants' SDK (ESP-IDF component "robot")
firmware/examples/  the example robots, and the probe firmware the tests use
firmware/tests/     firmware for the tests
tests/              the tests, an instruction-count plugin, stress tools
tsawer/             background pictures for the viewer (optional)
```

## Three layers

```
 robot firmware (ESP32-C3)        competition/: S2wMatch            simulator/
 ┌────────────────────────┐ UART1 ┌────────────────────────┐       ┌──────────────┐
 │ participant code       │ lines │ per robot:             │ play  │ S2wWorld     │
 │ SDK (firmware/sdk)     │◄─────►│   S2wEmu + link reader │──────►│ maze, robots │
 │ ESP-IDF, FreeRTOS      │       │ rounds, boot, verdicts │ sense │ sensors      │
 └────────────────────────┘       └────────────────────────┘       └──────────────┘
   patched QEMU, one process          emulator/runner: S2wEmu
   per robot, bubblewrap + seccomp    (grant / report socket)
```

Each layer works without the one above it:

* **The emulator** (`emulator/`) runs one firmware for an exact number of
  instruction slots and carries bytes in and out of its UART1. It knows
  nothing about mazes.
* **The world simulator** (`simulator/`) holds the maze, the robots, their
  batteries and abilities, and the rules. It knows nothing about QEMU.
* **The competition** (`competition/`) is the only code that knows both.
  `S2wMatch` gives each robot an emulator, translates the UART1 protocol,
  charges instructions and plays the rounds. Settings, replays, tournaments,
  the viewer and the `s2w` tool build on it.

### A match, step by step

1. **Setup.** The world is built from the seed, and one emulator powered on
   per robot. Each chip's hardware random number generator is seeded from
   the match's seed and the robot's slot.
2. **Boot.** Every emulator runs 4,000,000 ticks with no input while ESP-IDF
   starts and the SDK sends `HELLO`. The world does not move. The
   instructions are charged to each battery.
3. **Rounds.** Each robot still racing, with power, is sent its lines: the
   match's details after a `HELLO`, a hacker's answer, then its status and
   any readings it asked for. It runs exactly 100,000 ticks, less the
   instructions of an ability it used the round before, and is charged for
   what it executed. Then `s2w_world_play()` applies every robot's movement
   and ability together.
4. **End.** When no robot can still arrive (each has arrived, or has no
   power and stands still), or after the last round.

All robots of a round run at once, each QEMU in its own process. This cannot
change the result: each robot's input is fixed before any of them runs,
each emulator is deterministic given its input, and the world sees only the
requests.

A robot whose emulator dies or hangs is out, as if its battery were empty,
so that no firmware can take a lost match from its opponent. Only if every
robot's emulator fails in the same round is the match void
(`S2W_MATCH_FAILED`), and never scored.

## The emulator

```
 s2w-emu / S2wMatch                      qemu-system-riscv32 (patched)
 ┌───────────────────┐   socket pair    ┌──────────────────────────────┐
 │ S2wEmu            │◄────────────────►│ lockstep controller          │
 │ s2w_emu_run()     │  grant / report  │   virtual-clock stop timer   │
 └───────────────────┘                  │   in-memory UART0, UART1     │
                                        │ esp32c3 machine ── firmware  │
                                        └──────────────────────────────┘
                                           bubblewrap + seccomp
```

### Ticks and rounds

The budget is counted in **ticks**: one instruction slot, 2^shift ns of the
chip's time. A grant of N ticks lets the guest advance exactly N slots, then
freezes it. A busy CPU executes N instructions; an idle one (`wfi`) lets the
slots pass, and unused ones are lost. Reports give both ticks and
instructions, so energy is charged for real work only. Tasks, interrupt
handlers and the FreeRTOS tick share the one core's slots.

QEMU offers only 2^N ns per instruction, so 50 ms rounds of 100,000
instructions cannot both be exact: the default shift of 9 (512 ns) makes
100,000 ticks last 51.2 ms. About 2 million instructions a second is far
slower than a real ESP32-C3; it is a rule of the competition. Booting
ESP-IDF takes about 2 million ticks, 20 rounds' worth, hence the separate
boot.

### The lockstep protocol

`emulator/qemu/overlay/include/hw/misc/s2w_arena_wire.h` defines it for both
sides:

1. QEMU stops before the first instruction and sends report 0.
2. The host sends a grant: a tick count, and bytes for UART1.
3. QEMU delivers the bytes, runs, stops, and reports its counters, its UART1
   output and its console output.

The stop is a timer on QEMU's virtual clock, on an absolute grid so that
rounding never adds up, and QEMU blocks inside it until the next grant. So a
request written in round *k* is answered at the start of round *k* + 1.
Sending never blocks the guest; in a round, output beyond 4 KiB on UART1
(the robot link) or 16 KiB on UART0 (the console) is dropped and counted.

### Reboots, errors and images

* **A guest reboot** (`esp_restart`, a panic, a watchdog) happens inside QEMU
  and is counted; the chip's time keeps running, so it costs the robot
  ticks. **A power cycle** (`s2w_emu_power_cycle()`) starts a new QEMU with
  the same flash; RTC memory is lost and time restarts at 0. Every new
  `S2wEmu` copies the pristine flash image, so nothing carries into the next
  match.
* Calls return `S2W_EMU_OK` or an error, and `s2w_emu_error()` says why:
  `S2W_EMU_BAD_ARGUMENT` (refused, nothing changed) or `S2W_EMU_FAILED`
  (QEMU missing, dead or hung, and stopped).
* An emulator keeps its flash in a folder in `$TMPDIR` until it is closed,
  so a tool that runs emulators catches Ctrl-C with `s2w/emu/stop.h`.
* A participant supplies an application ELF. The host converts it with
  esptool and adds the platform's bootloader and partition table: ESP-IDF's
  single-app layout, an app of at most 1 MB, 4 MB of flash.

### Isolation

The guest can reach only the emulated machine: no network device is
created, semihosting is off, and both UARTs are buffers in memory. In case a
device model has a bug, QEMU itself runs behind its seccomp filter
(`-sandbox`: no spawning, no privilege changes) and inside bubblewrap: its
own network, process and user namespaces, and a filesystem of read-only
system folders, the QEMU binary, the ROMs and a private work folder.

Espressif's device models trust the firmware, so
`0004-esp32c3-contain-the-firmware.patch` makes them check what it writes:
sizes and addresses stay inside their buffers, timers neither divide by zero
nor fire without a pause, and erasing flash that is already blank costs the
host nothing. It also leaves out what a robot does not need (AES, RSA, HMAC,
DS and DMA) and keeps eFuses from being burned. Firmware can still be slow
to emulate, by remapping flash or rewriting its own code: by estimate, 1 to
3 seconds a round at worst, far below the 60-second limit but enough to
stretch a match to hours.

### Why QEMU is patched

| Alternative | Why not |
|---|---|
| Timeouts on the host | they measure the host, not the guest |
| A TCG plugin that stops at N instructions | it counts exactly, but cannot deliver UART input at a defined point or control idle time |
| Single-stepping with GDB | far too slow for 100,000 instructions a round |
| `-icount` with a stock character device | not deterministic (below) |

The base is Espressif's QEMU fork, tag `esp-develop-9.2.2-20260417` (QEMU
9.2.2), the one ESP-IDF 6.1.1 pins; upstream QEMU has no `esp32c3` machine.
`-icount shift=N,align=off,sleep=off` makes every instruction advance the
chip's time by exactly 2^N ns. It counts instructions, not cycles, and
`esp_cpu_get_cycle_count()` reads a nominal 160 MHz from that time. Four
problems made identical runs differ, and each was reproduced and fixed:

1. **The random number generator was seeded from the host's clock.** It now
   uses `qemu_guest_getrandom`, which follows `-seed`.
2. **The guest's time depended on when the host sent data,** since an idle
   guest skips ahead while the host thinks. The lockstep controller now
   freezes it between rounds.
3. **Idle time could be skipped before instructions were counted:** after a
   `wfi`, QEMU's main thread could jump to the next timer from a stale
   count, so under load a few runs diverged. In the new strict mode only the
   CPU thread runs timers or skips idle time, between slices.
4. **`wfi` charged instructions twice.** It did not end its translation
   block, so the instructions after it were charged, then charged again
   after waking; an independent TCG plugin now agrees with the count
   exactly.

Two smaller risks were closed too: a guest reset could let the main thread
skip time first, and a cache refill could read flash while a write was
pending. A two-line build fix keeps user-mode networking out of the binary.

The changes are in `emulator/qemu/overlay/` (new files) and
`emulator/qemu/patches/` (edits), under GPL-2.0 like QEMU, whatever licence
the rest of this repository uses. `build.sh` applies them to
`.deps/qemu-src`; after changing one, delete `.deps/qemu-src` and
`.deps/qemu-build` and run it again.

**What the machine emulates.** The RV32IMC core, the interrupt matrix,
UART0 and UART1, the system timer, timer groups and watchdogs, SPI flash
with its cache, the random number generator, and enough of the eFuses,
clocks and RTC to boot. SHA (without DMA) and XTS-AES finish in no time, and
only the bootloader's use of SHA is tested. TWAI is connected to nothing;
GPIO and USB Serial/JTAG are stubs. DMA, AES, RSA, HMAC, DS, I2C, I2S,
general SPI, RMT, LEDC, the ADC, Wi-Fi and Bluetooth are absent. A register
that is not emulated reads 0 and ignores writes.

**Talking to a firmware by hand.** `s2w-emu` runs one firmware and sends it
lines in chosen rounds. It prints what the firmware says, with anything but
plain ASCII text as `\xNN`. The probe's commands are listed at the top of
`firmware/examples/m1_probe/main/probe_main.c`:

```bash
./build/emulator/s2w-emu --elf firmware/examples/m1_probe/build/m1_probe.elf --rounds 33 --send "30:PING hello" --send "31:TIME" --send "32:RAND"
```

## Determinism

**The claim.** With the same QEMU build, flash image, seed, shift, budgets
and UART1 input, every report is identical: the chip's time, instructions
executed, reset count, UART1 output and console output. With the same
firmware, settings and seed, every round of a match is identical too, every
battery level and the final world, whether a round's robots run at once or
in turn. This was observed in testing on one machine (x86-64, NixOS), and is
not proven.

**How it is checked.** The tests compare, byte for byte:

* the same firmware run again, under random host delays and with every core
  busy, through reboots, power cycles, flash writes and output floods;
* the instruction count against an independent TCG plugin's;
* matches of two to eight robots, with abilities, run in turn and at once,
  and a robot's rounds against an opponent that burns its whole budget and
  against one that idles;
* recorded matches played again from their replays, and whole tournaments
  played with one match and four at a time, and stopped and resumed;
* 5,000 rounds of random moves and abilities in the simulator, twice.

Two stress tools repeat runs and whole matches many times at once, since a
race is likelier on a loaded machine. They are slow and load every core:

```bash
./build/tests/determinism_stress 200 24 600
```

```bash
./build/tests/match_stress 400 8
```

**What is not established.** Other machines and CPUs; SHA, XTS-AES and TWAI
in a robot's firmware, never exercised; and the wait before flash cache
refills is a precaution, as no failure was provoked without it. Firmware
that does more each round, or reboots, has been repeated only in the
ordinary tests.

**If a match ever diverges.** A replay records, every round, each robot's
report digest (its UART output, instruction count and random numbers) and
the world's digest. A tournament plays every match again and voids one that
differs, naming the first value that differs. This detects a divergence but
does not repair it. The next suspect would be QEMU still splitting its
slices at host-timer deadlines, which strict mode could stop.

## The world simulator

The simulator owns the maze, the robots and the rules ([Writing a
robot](robots.md) describes them). Each round a controller sees an
`S2wObservation` and answers with an `S2wAction`, and the simulator checks
and applies every action. Controllers are the native test agents or, through
`competition/`, real firmware.

| Header (`simulator/include/s2w/sim/`) | |
|---|---|
| `world.h` | the world, a round at a time: `s2w_world_init`, `s2w_world_observe`, `s2w_world_step` (moves), `s2w_world_play` (moves and abilities) |
| `maze.h` | generating mazes, walls, shortest paths, drawing as text |
| `agents.h` | the native agents and `s2w_run` |
| `rng.h` | the seeded random numbers everything uses |

```c
S2wWorldConfig config;
S2wWorld world;
char error[256];

s2w_world_config_init(&config);   /* the defaults */
config.robot_count = 1;
config.maze.seed = 7;
if (s2w_world_init(&world, &config, error, sizeof(error)) != 0)
    die(error);

while (!s2w_world_over(&world) && world.round < 2000) {
    S2wObservation seen;
    S2wAction action;

    s2w_world_observe(&world, 0, &seen);   /* sensors and status */
    action = decide(&seen);                /* your controller */
    s2w_world_step(&world, &action, NULL); /* one round */
}
```

With more robots, observe each, then pass all the actions, in slot order, to
one `s2w_world_step()`. `s2w_world_play()` takes a movement and an ability
per robot and returns a verdict for each. Everything is integer arithmetic
driven by the seed, with no floating point, host clock or `rand()`, and
`s2w_world_digest()` fingerprints the world. The tests pin the first random
numbers for a seed and the default maze's fingerprint: changing either
changes every maze and every recorded match.

**The native agents** see only the observation, as firmware does. The wall
follower keeps one hand on the wall. The explorer maps the maze from its
distance sensors, tracks its position by counting its moves, and heads for
the nearest cell it has not visited; a robot in its way is routed around,
waited for, then stepped away from. Two explorers in one race need different
`patience` values, so that one gives way. The example firmware `explorer`
and `wall_follower` are C ports of these, and the tests check that they take
the same path, cell by cell, one round later.

`s2w-sim` runs the native agents without the emulator. It prints the maze
(`*` is the station, `^ > v <` the robots), the shortest path from the
starts, and how each robot did. `--agent wall`, `--robots N`, `--loops`,
`--noise`, `--move-rounds`, `--battery` and `--rounds` change the run:

```bash
./build/simulator/s2w-sim --seed 7 --size 11x9 --robots 2
```

## The UART1 protocol

The SDK hides this. Lines are ASCII ending in `\n` (a `\r` before it is
ignored), with decimal numbers that fit in 31 bits; `ahead` and `right` may
be negative.

From the firmware, at most 63 characters a line:

| Line | Meaning |
|---|---|
| `HELLO <version>` | the SDK started; the host answers with an `I` line and forgets earlier requests |
| `MOVE <movement> <seq>` | movement 0–4, as `Movement`; seq 0–65,535; the last in a round counts |
| `SENSE` | send readings at the start of the next round |
| `ABILITY <ability> <seq>` | ability 0–4, as `Ability`; the last in a round counts |

A request counts in the round its newline arrives in. Anything else is
ignored and counted. During the boot only `HELLO` and `SENSE` count.

From the host, at the start of a round:

```
I <version> <cell_mm> <width> <height> <move_rounds> <turn_rounds> <range_mm> <ticks> <battery> <per_instruction> <per_move> <per_turn> <per_reading>
A <ability> <enabled> <energy> <instructions> <cooldown> <effect_rounds> <range_mm> <percent> <self_percent>
H <found> <ahead> <right> <heading>
R <round> <motion> <at_station> <battery> <instructions> <move_seq> <move_result> <ability_seq> <ability_result> [<front> <right> <back> <left> <radar>]
```

* **`I`** comes only in the round after a `HELLO`; its `<battery>` is the
  capacity, 0 for none. Four **`A`** lines follow, one per ability, 1 to 4.
* **`H`** comes in the round after an accepted hacker.
* **`R`** comes every round, last, with readings only in the round after a
  `SENSE`. `battery` is what is left after paying for them (−1: no limit).
  `instructions` is how many the firmware executed in the round before.
* `move_seq` and `move_result` repeat the last `MOVE` judged since the
  `HELLO` until the next one (0 0 if none), and likewise for abilities.
  Results use the `ActionResult` numbers; `RESULT_PENDING` never appears.

The protocol's version is 3. The SDK ignores an `I` line of another version,
and `s2w --match` warns about a robot whose `HELLO` gives another.

## Files

**A replay** is [JSON Lines](https://jsonlines.org/), one object a line:

1. **The header**, `"format": "s2w-replay"`, `"version": 2`, with everything
   needed to play the match again or draw it: the settings as TOML, the
   robots (name, firmware path, SHA-256), the seed, the maze (its walls one
   hex digit per cell, row by row from the top left, bit *d* for side *d*,
   0 north to 3 west), the starts, the rules the viewer needs, and the
   columns of each robot's row.
2. **Round 0**, the boot, then **one line per round**:
   `{"round": R, "robots": [[...], ...], "world": "...", "console": [...]}`.
   A robot's row holds, in the order of the columns: whether it ran, its
   budget, the instructions it executed and a digest of its report; where it
   is and its motion; its battery and what each kind of use cost; its
   requests and their results; its readings, if it asked; the abilities'
   effects on it and its latest hack; and its moves, turns and bumps.
   `console` holds up to 2,048 bytes a robot, bytes from 0x80 up written as
   `\u0080` to `ÿ`.
3. **The end line**, `{"end": true, ...}`: the rounds played, the winner (a
   slot, or −1 for a draw) and the reason, each robot's arrival round and
   distance left, the final world digest, and each robot's counters, with
   `failed_round` for one whose emulator failed.

Digests are 16 hex digits, as strings, since JavaScript cannot hold 64-bit
integers exactly. Version 1 replays, from before a match nobody finished
became a draw, are refused.

**A tournament's folder** holds `tournament.txt` (the mazes' seeds and the
`--seed` they came from, and each robot's name and SHA-256), the settings,
the firmware copies, and `results.jsonl`, one line a match, written in
schedule order whatever order the matches finish in:

```json
{"match":1,"seed":1,"robots":["saboteur","explorer"],"rounds":297,"winner":0,
 "reason":"arrived first","finished":[215,297],"path_left":[0,0],
 "energy_used":[18109065,12091962],"world":"4627df35db321449",
 "replay":"matches/0001-saboteur-explorer-s1.jsonl"}
```

Replays name their firmware as `../firmware/NAME.elf`, so the folder can be
moved. A folder from before the seeds were drawn gives `seeds = N` and
`first_seed = S` instead, and still resumes.

## The viewer

`viewer/viewer.html` is one file of HTML, CSS and plain JavaScript, compiled
into the tools. A page holds its data in a
`<script type="text/plain" id="s2w-data">` element; the JSON writer escapes
`<`, `>` and `&`, so data cannot end it early. The build lists the pictures
in `tsawer/` and writes their names into its copy of the page, in place of
`@S2W_PICTURES@`.

## The Webots director

The director is a Webots supervisor. It sets each robot's pose and the marks
from the replay; robots have no physics and no controller.

* **Poses** come from `s2w_webots_poses_at()`, a port of the viewer's, so a
  robot is where the viewer draws it.
* **The marks exist from the start**, 42 a robot, hidden until needed: Webots
  animations record changes to fields, not objects added later.
* **A ring is drawn twice**, as a cylinder's side and its mirror image,
  since Webots does not draw the inside of a shape.
* **Coordinates:** in a `width` × `height` maze, cell (x, y) is centred at
  X = (x + ½ − width/2) × cell and Y = (height/2 − y − ½) × cell, with X
  east, Y north and Z up. The camera looks north from 60° above, and the
  world runs at a 16 ms step.
* With `S2W_DIRECTOR_CHECK=1` set, the director shows every round once,
  reads back where each robot and mark is, and quits with status 0 if all
  match the replay, 1 if not, or 2 if it could not play the replay.

The code is in `competition/src/webots.cpp`, `competition/tools/s2w_webots.cpp`,
`webots/controllers/s2w_director/`, `webots/protos/` (compiled into
`s2w-webots`) and `webots/run-webots.sh`, with `webots/fhs.nix` for NixOS.

## Tests

`ctest --test-dir build` runs five suites: the simulator, the emulator,
matches, replays and Webots. Tests skip themselves without the firmware or
Webots they need. Besides the examples, they use firmware from
`firmware/tests`: `sdk_check` calls each SDK function and reboots itself,
`ability_check` uses every ability in a fixed order, and `hog` spins on
three tasks to run its battery down. The harness, `tests/support/test.h`,
forks one process per test.

## Code style

Host code is C++11 written as C: plain structs and `s2w_` functions, the C
and POSIX libraries, and return codes, compiled with
`-fno-exceptions -fno-rtti`. `std::vector` is the only part of the C++
library in use, and bounded data uses fixed arrays: no `std::string`,
templates of our own, member functions, lambdas, exceptions or smart
pointers. A struct holding a vector is created with `new T()`, which zeroes
its plain fields, and released with `delete`; running out of memory aborts.
