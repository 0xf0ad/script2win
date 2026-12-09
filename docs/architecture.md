# Architecture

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

Three layers, each usable without the one above it:

* **Emulator** (`emulator/`): runs one firmware for an exact number of
  instruction slots and carries bytes in and out of its UART1. Knows nothing
  about mazes.
* **World simulator** (`simulator/`, [simulator.md](simulator.md)): the maze,
  the robots, their batteries ([energy.md](energy.md)) and abilities
  ([abilities.md](abilities.md)), and the rules. Knows nothing about QEMU.
* **Competition** (`competition/`): the only code that knows both. `S2wMatch`
  gives each robot an emulator, translates the UART1 protocol
  ([firmware-sdk.md](firmware-sdk.md)) to and from the world, charges each
  robot for its instructions and plays the rounds; `s2w-match` is its command
  line. The settings file ([configuration.md](configuration.md)), replays
  ([replay.md](replay.md)) and tournaments ([tournament.md](tournament.md))
  build on it. The viewer, `viewer/viewer.html`, is compiled into the tools.

## A match

1. **Setup.** Build the world from the seed and power on one emulator per
   robot. Each chip's hardware RNG seed comes from the match seed and the
   robot's slot (`s2w_match_guest_seed`).
2. **Boot.** Every emulator runs `boot_ticks` (4,000,000) with no input while
   ESP-IDF starts and the SDK sends `HELLO`. The world does not move. The
   instructions are charged to each battery.
3. **Rounds.** Each robot still racing with power is sent its lines: the match
   information after a `HELLO`, a hacker's answer, then its status and any
   readings it asked for. It runs exactly `round_ticks` (100,000, less the
   instructions of an ability it used the round before) and is charged for
   the instructions it executed. Then one `s2w_world_play()` applies every
   robot's movement and ability together.
4. **End.** When no robot can still arrive (each has reached the station or
   has no power and stands still), or after `max_rounds`.

### Scheduling

All robots of a round run at once, each QEMU in its own process, so on a
multi-core host their rounds overlap instead of adding up. This cannot change
results: each robot's input is fixed before any of them runs, each emulator is
deterministic given its input, its noise comes from its own stream, and the
world sees only the requests. The tests check it rather than assume it: a
match played with the robots in turn and twice at once must be identical, and
a robot's match must not change when an opponent standing still burns its
whole budget instead of idling ([determinism.md](determinism.md)).

An emulator that dies or hangs ends the match as `S2W_MATCH_FAILED`: void,
never scored.

The example firmware `explorer` and `wall_follower` are C ports of the
simulator's native agents and take exactly the same path, one round later
because their first readings arrive in round 2. The tests check this cell by
cell, which shows that readings, movements and verdicts cross the emulator
boundary unchanged.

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

### The budget

The unit of budget is the **tick**: one instruction slot, 2^shift ns of
virtual time. A grant of N ticks lets the guest advance exactly N slots, then
freezes it. A busy CPU executes N instructions; an idle one (`wfi`) lets the
slots pass, and unused slots are lost. Each report gives both ticks and
instructions, so energy is charged for real work only. Tasks, interrupt
handlers and the FreeRTOS tick all share the one core's slots, so more tasks
buy no extra work.

### Round duration

The brief suggested 50 ms rounds of 100,000 instructions. QEMU offers only
2^N ns per instruction, so both cannot be exact: the default shift of 9 (512
ns) makes **100,000 ticks = 51.2 ms**. A round's length therefore follows from
the budget and the shift. About 2 million instructions per second is far
slower than a real ESP32-C3; it is a competition rule, not a hardware model.
Booting ESP-IDF takes about 2 million ticks, 20 rounds' worth, hence the
separate boot phase.

### Lockstep protocol

Defined in `emulator/qemu/overlay/include/hw/misc/s2w_arena_wire.h`, used by
both sides:

1. QEMU stops before the first instruction and sends report 0.
2. The host sends a grant: a tick count and bytes for UART1.
3. QEMU delivers the bytes, runs, stops, and reports its counters, UART1
   output and console output.

The stop is a timer on QEMU's virtual clock, on an absolute grid so that
rounding never accumulates, and QEMU blocks inside it until the next grant.
So a request written in round k is answered at the start of round k+1.
Transmit never blocks; output beyond 4 KiB (UART1) or 16 KiB (console) in a
round is dropped and counted. UART0 is the ESP-IDF console, UART1 the robot
link.

### Resets, errors and images

* A **guest reboot** (`esp_restart`, panic, watchdog) happens inside QEMU and
  is counted; virtual time keeps running, so it costs the robot ticks. A
  **power cycle** (`s2w_emu_power_cycle()`) starts a new QEMU with the same
  flash; RTC memory is lost and time restarts at 0. Every new `S2wEmu` copies
  the pristine image, so nothing carries into the next match.
* Calls return `S2W_EMU_OK` or an error, and `s2w_emu_error()` says why:
  `S2W_EMU_BAD_ARGUMENT` (rejected, nothing changed) or `S2W_EMU_FAILED`
  (QEMU missing, dead or hung, and stopped; a match hit by it is void).
* A participant supplies an application ELF. The host converts it with
  `esptool` and adds the platform's bootloader and partition table (ESP-IDF's
  single-app layout, app at most 1 MB, 4 MB flash).

### Isolation

The guest can reach only the emulated machine: no network device is created,
semihosting is off (tested), and both UARTs are in-memory buffers. In case a
device model has a bug, QEMU itself is confined by its seccomp filter
(`-sandbox`: no spawning or privilege changes) and by bubblewrap: its own
network, PID and user namespaces, and a filesystem of read-only system
directories, the QEMU binary, the ROMs and a private work directory. Where
bubblewrap cannot work, `s2w-emu` refuses to run unless told `--no-sandbox`.

### Why patch QEMU

| Alternative | Why not |
|---|---|
| Host timeouts | Measures the host, not the guest |
| TCG plugin that blocks at N instructions | Counts exactly, but cannot deliver UART input at a defined point or control idle time |
| GDB single-stepping | Far too slow for 10^5 instructions per round |
| `-icount` with a stock chardev | Not deterministic; see [qemu-research.md](qemu-research.md) |

A TCG plugin is still used, in the tests, as an independent check on the
counts. The changes are in `emulator/qemu/overlay/` (new files) and
`emulator/qemu/patches/` (edits). They are GPL-2.0, like QEMU, whatever
licence the rest of this repository uses.

## Code style

Host code is C++11 written as C: plain structs and `s2w_` functions, the C and
POSIX libraries, and return codes, compiled with `-fno-exceptions -fno-rtti`.
`std::vector` is the only part of the C++ library in use; bounded data uses
fixed arrays. No `std::string`, templates of our own, member functions,
lambdas, exceptions or smart pointers. A struct holding a vector is created
with `new T()`, which zeroes its plain fields, and released with `delete`.
Running out of memory aborts. The test harness (`tests/support/test.h`)
follows the same rules: a failed check prints a message and exits, and a full
run forks one process per test.
