# Configuration

A match's rules are set in a TOML file. `configs/default.toml` holds every
setting at its default, with comments:

```bash
./build/competition/s2w-match --config configs/default.toml --elf robot.elf
```

Settings are applied in this order: the built-in defaults, then the file,
then `s2w-match`'s other options (`--seed`, `--budget`, `--battery`, ...).
`--print-config` prints the settings in effect, as a file that loads back to
the same settings, and stops:

```bash
./build/competition/s2w-match --config my.toml --seed 9 --print-config
```

Host settings (paths to QEMU, the ROM and esptool; the sandbox) are not match
rules and stay on the command line.

## Keys

All values are whole numbers, except `enabled`, which is `true` or `false`.
A key left out keeps its default.

| Table | Key | Default | Range | Meaning |
|---|---|---|---|---|
| `simulation` | `seed` | 1 | 0 – 2^64 − 1 | maze, sensor noise, tie-breaks, and each robot's hardware RNG |
| | `instruction_budget_per_round` | 100,000 | 1 – 2^31 − 1 | ticks (instruction slots) per robot per round |
| | `boot_instruction_budget` | 4,000,000 | 1 – 2^32 | ticks each robot gets to boot before round 1 |
| | `maximum_rounds` | 2,000 | 1 – 2^32 − 1 | the match ends after this many rounds |
| | `icount_shift` | 9 | 0 – 10 | one tick lasts 2^shift ns of the chip's time |
| `maze` | `width`, `height` | 15 | 3 – 255 | in cells |
| | `loop_percent` | 10 | 0 – 100 | share of the remaining walls removed to make loops |
| | `start_percent` | 100 | 1 – 100 | how far the starts are from the station, of the furthest possible |
| `robot` | `cell_mm` | 200 | 10 – 10,000 | side of one cell |
| | `move_rounds` | 4 | 1 – 100,000 | rounds per cell of travel |
| | `turn_rounds` | 2 | 1 – 100,000 | rounds per quarter turn |
| `sensors` | `distance_range_mm` | 2,000 | ≥ 1 | distance sensors read −1 beyond this |
| | `distance_noise_mm` | 10 | ≥ 0 | each reading is off by up to this; keep it below `cell_mm` / 2 |
| | `radar_range_mm` | 0 | ≥ 0 | 0: the station is heard everywhere |
| | `radar_noise_mm` | 50 | ≥ 0 | |
| `energy` | `initial_battery` | 100,000,000 | 0 – 2^31 − 1 | 0: no battery |
| | `cpu_energy_per_instruction` | 1 | 0 – 2^31 − 1 | |
| | `motor_energy_per_move` | 50,000 | 0 – 2^31 − 1 | |
| | `motor_energy_per_turn` | 25,000 | 0 – 2^31 − 1 | |
| | `sensor_energy_per_read` | 10,000 | 0 – 2^31 − 1 | |
| `speaker` | `enabled` | true | true, false | |
| | `energy_per_use` | 500,000 | 0 – 2^31 − 1 | |
| | `instructions_per_use` | 10,000 | 0 – 2^31 − 1 | taken from the user's next round; at most `instruction_budget_per_round`, and then the user does not run in that round |
| | `cooldown_rounds` | 80 | 1 – 1,000,000 | from one use to the next |
| | `effect_rounds` | 20 | 0 – 1,000,000 | how long the readings are scrambled |
| | `range_mm` | 1,000 | 0 – 2^31 − 1 | in a straight line |
| `jammer` | `enabled` | true | true, false | |
| | `energy_per_round` | 1,000,000 | 0 – 2^31 − 1 | in every round it broadcasts in |
| | `instructions_per_use` | 10,000 | 0 – 2^31 − 1 | as above |
| | `cooldown_rounds` | 100 | 1 – 1,000,000 | |
| | `effect_rounds` | 30 | 0 – 1,000,000 | how long it broadcasts |
| | `signal_percent` | 400 | 0 – 100,000 | its strength, in % of the station's |
| `hammer` | `enabled` | true | true, false | |
| | `energy_per_use` | 200,000 | 0 – 2^31 − 1 | |
| | `instructions_per_use` | 5,000 | 0 – 2^31 − 1 | as above |
| | `cooldown_rounds` | 40 | 1 – 1,000,000 | |
| | `effect_rounds` | 60 | 0 – 1,000,000 | how long the victim (and the user, if `user_slowdown_percent` is set) is slowed |
| | `victim_slowdown_percent` | 200 | 0 – 100,000 | how much longer the victim's moves and turns take |
| | `user_slowdown_percent` | 0 | 0 – 100,000 | how much longer the user's take |
| `hacker` | `enabled` | true | true, false | |
| | `energy_per_use` | 1,000,000 | 0 – 2^31 − 1 | |
| | `instructions_per_use` | 100,000 | 0 – 2^31 − 1 | as above: a whole round at the default budget |
| | `cooldown_rounds` | 100 | 1 – 1,000,000 | |

The rules behind them are in [simulator.md](simulator.md) (maze, movement,
sensors), [energy.md](energy.md) (energy and how the prices were chosen),
[abilities.md](abilities.md) (the four abilities and their defaults) and
[architecture.md](architecture.md) (ticks and rounds). `s2w-match
--no-abilities` switches all four off.

Two of the brief's example keys are named differently or missing:

* `round_duration_ms` cannot be set. A round lasts
  `instruction_budget_per_round` × 2^`icount_shift` ns: 51.2 ms at the
  defaults. QEMU offers only powers of two per instruction, so both cannot be
  set separately.
* Energy prices are whole numbers in units of 1/100,000 of the brief's units,
  so the brief's `cpu_energy_per_instruction = 0.00001` is `1` here.

## What is accepted

The reader takes the part of TOML these settings need:

* `[table]` headers, each at most once, and only the tables above;
* `key = value` lines, each key at most once;
* decimal whole numbers, optionally with a `+` and with `_` between digits
  (`100_000`);
* `true` and `false`, for `enabled` only;
* comments from `#` to the end of a line, and blank lines;
* LF or CRLF line ends.

Everything else is refused with the file name, the line number and the
reason. That includes unknown tables and keys (so a misspelt key is not
silently ignored), fractions, strings, numbers for `enabled` and booleans for
anything else, negative numbers, hex, leading zeros and values out of range.
A file with any error changes nothing.

Code: `competition/include/s2w/match/config.h`, `competition/src/config.cpp`.
