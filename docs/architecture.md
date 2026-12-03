# Architecture (Milestone 1)

```
 s2w-emu / tests                         qemu-system-riscv32 (patched)
 ┌───────────────────┐   socket pair    ┌──────────────────────────────┐
 │ S2wEmu            │◄────────────────►│ lockstep controller          │
 │ s2w_emu_run()     │  grant / report  │   virtual-clock stop timer   │
 └───────────────────┘                  │   in-memory UART0, UART1     │
                                        │ esp32c3 machine ── firmware  │
                                        └──────────────────────────────┘
                                           bubblewrap + seccomp
```

The future world simulator will use the emulator library
(`emulator/runner/include/s2w/emu/emulator.h`) or a native test agent, and will
know nothing about QEMU. The emulator layer knows nothing about mazes.

## The budget

The unit of budget is the **tick**: one instruction slot, equal to 2^shift ns of
virtual time.

* A grant of N ticks lets the guest advance exactly N slots, then freezes it.
* A busy CPU executes exactly N instructions.
* An idle CPU (`wfi`) lets slots pass without executing anything. Unused slots
  are lost; nothing carries over.
* Each report gives both `ticks` and `instructions` executed, so energy can later
  be charged for real work only.

Tasks, interrupt handlers and the FreeRTOS tick all run on the one emulated core
and therefore draw from the same N slots. Creating more tasks buys no extra work.

### Round duration

The brief suggested `round_duration_ms = 50` with
`instruction_budget_per_round = 100000`. QEMU only offers 2^N ns per
instruction, so these cannot both be exact. The default shift of 9 (512 ns) gives
**100000 ticks = 51.2 ms** of virtual time. Round duration is therefore derived
from the budget and shift, not set separately.

At about 2 million instructions per second this is far slower than a real
ESP32-C3. That is a competition rule, not a hardware model. Booting ESP-IDF takes
about 2.1 million ticks (21 rounds at the default), so Milestone 3 should treat
boot as free setup that happens before round 1.

## Lockstep protocol

Defined in one header, `emulator/qemu/overlay/include/hw/misc/s2w_arena_wire.h`,
used by both sides.

1. QEMU stops before the first instruction and sends report 0.
2. The host sends a grant: tick count plus bytes for UART1.
3. QEMU delivers the bytes, runs, stops, and sends a report: counters, UART1
   output and console output.

The stop is a timer on QEMU's virtual clock. Inside its callback QEMU blocks on
the socket, so nothing in the guest can move until the next grant. Stops lie on an
absolute grid, so rounding cannot accumulate.

Consequences for firmware:

* A request written in round k is seen by the host at the end of round k; the
  reply arrives at the start of round k+1.
* Transmit never blocks. Output beyond 4 KiB (UART1) or 16 KiB (console) per
  round is discarded and counted.
* UART0 is the normal ESP-IDF console. UART1 is reserved for the robot link.

## Reset

* **Guest reboot** (`esp_restart`, panic, watchdog): handled inside QEMU. The
  report counts it. Virtual time keeps running; reboot costs the robot ticks.
* **Power cycle** (`s2w_emu_power_cycle()`): a new QEMU process with the same
  flash file. RTC memory is lost and virtual time restarts at 0.
* Flash writes last as long as the `S2wEmu` handle. Every new one copies the
  pristine image, so firmware cannot carry knowledge into the next match.

## Errors

Library calls return `S2W_EMU_OK` or an error code, and `s2w_emu_error()` gives
the message:

* `S2W_EMU_BAD_ARGUMENT`: the call was rejected and nothing changed.
* `S2W_EMU_FAILED`: QEMU is missing, died or hung, and has been stopped. A match
  hit by this must be voided, never scored.

## Firmware images

A participant supplies an application ELF. The host converts it with `esptool`
and merges it with the platform's bootloader and partition table (ESP-IDF's
default single-app layout, app at most 1 MB, 4 MB flash).

## Isolation

What the guest can touch is limited to the emulated machine: no network device is
created, semihosting is off (tested), and both UARTs are in-memory buffers.

In case a device model has a bug, the QEMU process is also confined:

* QEMU's seccomp filter (`-sandbox`, spawn and privilege changes denied);
* bubblewrap: its own network, PID and user namespaces, and a filesystem holding
  only read-only system directories, the QEMU binary, the ROM directory and a
  private work directory. Where bubblewrap cannot work, `s2w-emu` refuses to
  run unless told `--no-sandbox`.

## Why patch QEMU

| Alternative | Why not |
|---|---|
| Host timeouts | Measures the host, not the guest |
| TCG plugin that blocks at N instructions | Counts exactly, but cannot deliver UART input at a defined point or control idle time |
| GDB single-stepping | Far too slow for 10^5 instructions per round |
| `-icount` with a stock chardev | Not deterministic; see [qemu-research.md](qemu-research.md) |

A TCG plugin is still used, in the tests, as an independent check on the counts.

The changes are `emulator/qemu/overlay/` (new files) and
`emulator/qemu/patches/` (edits). QEMU is GPL-2.0; those files follow it,
whatever licence the rest of this repository uses.

## Code style

Host code (library, `s2w-emu`, tests) is C++ written in a C style: plain structs
and functions with an `s2w_` prefix, the C and POSIX libraries, and return codes.
It is compiled as C++11 with `-fno-exceptions -fno-rtti`.

* Arrays that grow use `std::vector`, the only part of the C++ library in use.
  Bounded data (paths, protocol buffers, a round's output) uses fixed arrays.
* No `std::string` or other containers, no templates of our own, no member
  functions, lambdas, exceptions or smart pointers.
* A struct that holds a `std::vector` is created with `new T()`, which zeroes
  its plain fields, and released with `delete`.
* Running out of memory aborts the process, as `std::vector` does without
  exceptions.

The test harness (`tests/support/test.h`) follows the same rules: a failed check
prints a message and exits, and a full run forks one child process per test.
