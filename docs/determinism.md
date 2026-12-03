# Determinism: what was tested

## Claim

With the same QEMU build, flash image, seed, shift, sequence of budgets and
sequence of UART1 inputs, every report is identical: virtual time, instructions
executed, reset count, UART1 output and console output.

This is an **observation from testing on one machine** (x86-64, 8 threads,
NixOS), not a proof.

## Tests (`ctest`)

| Test | What must be identical |
|---|---|
| `preemptive_workload_is_reproducible_under_host_noise` | three tasks racing on unlocked state, with a periodic timer and RNG; run quietly, repeated, with random host delays, and with every core busy |
| `guest_reboot_is_reproducible` | two software reboots, 9 runs, some under load |
| `power_cycle_gives_an_identical_fresh_chip` | boot before and after a power cycle |
| `flash_writes_last_a_match_but_never_leak_into_the_next` | NVS writes across reboot and power cycle |
| `output_flood_is_bounded_and_reproducible` | truncated output |
| `hardware_rng_follows_the_seed` | `esp_random()` values |
| `instruction_count_matches_independent_plugin` | reported count equals a TCG plugin's count exactly |

## The race that single test runs missed

The suite passed when run once. Repeating it in parallel then failed. The cause
was item 3 in [qemu-research.md](qemu-research.md): idle time skipped from a
stale instruction count.

`tests/stress/determinism_stress.cpp` measures the rate. Two workloads, each run
repeatedly and compared with a first run:

| QEMU build | Parallel | Rounds per run | Runs that diverged |
|---|---|---|---|
| before the fix | 16 | 130 | 1 of 400 |
| before the fix | 24 | 600 | 25 of 800 |
| with the fix | 24 | 600 | 0 of 1200 |
| with the fix | 12 | 2000 | 0 of 96 |

A race like this is more likely on a loaded machine, which is why the tool runs
many emulators at once.

## What this does not establish

* Zero failures in 1200 runs still allows a failure rate of up to about 0.25% at
  95% confidence for this kind of workload.
* Little comparison across machines. Four QEMU binaries built on different
  distributions with different compilers (NixOS, Fedora 45, Ubuntu 22.04,
  Alpine) gave identical instruction counts for the boot and the plugin test,
  and for the same `s2w-emu` input. Their full traces were not compared, and
  all four ran on the same CPU.
* DMA, crypto accelerators and TWAI were never exercised.
* The wait added before flash cache refills is a precaution; no failure was
  provoked without it.
* Two guests in one match do not exist yet (Milestone 4).

## If a divergence appears later

Do not trust a single run for a ranked result. The proposed safeguard, to be built
with replay in Milestone 6:

1. Record `s2w_round_digest()` of every round's report, and the inputs sent.
2. Re-execute the match from those inputs.
3. If any hash differs, void the match and keep both traces for diagnosis.

This detects a divergence; it does not repair one.

If divergences persist, the next candidate is the remaining host-clock
dependence: QEMU still splits execution slices at host-timer deadlines, and
strict mode could stop it doing so. With exact accounting the split should not be
visible to the guest, and no test has shown otherwise.
