# Systems results: OkLang v0.4 vs C

Measured 2026-12-22 on one Linux machine. Method: [MEASURE.md](MEASURE.md). Contracts: [TASKS.md](TASKS.md).

- **Correctness:** all 14 submission sets pass every case, with no failures.
- **Audio and disk:** v4 matches plain C or is within a few percent of it. Idiomatic v4 audio was about 3% faster than the C reference.
- **Image:** v4 is about 5% slower than C at 640x480. At 12 MP the difference is within noise.
- **v3 to v4:** the same source files took 1.59x to 2.02x the C time on audio and image with the v3 compiler. Disk was already at parity.

## Correctness

Seven models, each with a v3 and a v4 set of three tasks. v3 sets were scored with the v3 compiler, v4 sets with the final one.

| Model | v3 audio | v3 image | v3 disk | v4 audio | v4 image | v4 disk |
|---|---|---|---|---|---|---|
| astra | 264/264 | 310/310 | 255/255 | 264/264 | 310/310 | 255/255 |
| deepseek | 264/264 | 310/310 | 255/255 | 264/264 | 310/310 | 255/255 |
| fable | 264/264 | 310/310 | 255/255 | 264/264 | 310/310 | 255/255 |
| luna | 264/264 | 310/310 | 255/255 | 264/264 | 310/310 | 255/255 |
| neon | 264/264 | 310/310 | 255/255 | 264/264 | 310/310 | 255/255 |
| opus | 264/264 | 310/310 | 255/255 | 264/264 | 310/310 | 255/255 |
| sol | 264/264 | 310/310 | 255/255 | 264/264 | 310/310 | 255/255 |
| **Total** | 1848/1848 | 2170/2170 | 1785/1785 | 1848/1848 | 2170/2170 | 1785/1785 |

That is 5,803/5,803 cases per version. The timed `base` and `current` files also pass all 829 cases each. The model submissions were not timed.

## Time per call: C vs idiomatic v4

Medians of 12 rounds from the `v4 current` run.

| Workload | C | OkLang v4 |
|---|---:|---:|
| Audio mix, 1,024 samples | 0.323 us | 0.316 us |
| Audio mix, 960,000 samples | 311.650 us | 303.164 us |
| Image shrink, 640x480 | 73.997 us | 77.948 us |
| Image shrink, 4032x3024 | 3.733 ms | 3.967 ms |
| Disk copy 8 MiB, 4 KiB chunks, sync stubbed | 2.233 ms | 2.217 ms |
| Disk copy 8 MiB, 256 KiB chunks, sync stubbed | 553.777 us | 557.294 us |
| Disk copy 8 MiB, 256 KiB chunks, real sync | 3.375 ms | 3.355 ms |

## Paired ratios to C

OkLang time / C time: median of the per-round ratios, with quartiles. Below 1 means OkLang was faster. Each variant is its own run with its own C baseline, so compare ratios, not absolute times, between variants.

- **v3 base:** `systems/base` with the v3 compiler.
- **v4 base:** the same source files with the final compiler, so only the compiler changed.
- **v4 current:** `systems/current`, which uses `clamp`, `add_fits`, `min` and `step`. Its image file is identical to the base one.

| Workload | v3 base | v4 base | v4 current |
|---|---|---|---|
| Audio 1,024 | 1.593 [1.591, 1.598] | 1.006 [1.001, 1.013] | 0.975 [0.970, 0.980] |
| Audio 960,000 | 1.595 [1.583, 1.602] | 0.998 [0.985, 1.006] | 0.971 [0.965, 0.977] |
| Image 640x480 | 2.015 [1.999, 2.024] | 1.051 [1.039, 1.064] | 1.048 [1.039, 1.058] |
| Image 4032x3024 | 1.649 [1.628, 1.664] | 1.015 [0.959, 1.027] | 1.040 [1.016, 1.114] |
| Disk 4 KiB, stubbed | 0.996 [0.978, 1.007] | 1.006 [0.978, 1.027] | 0.989 [0.975, 1.011] |
| Disk 256 KiB, stubbed | 0.991 [0.984, 1.008] | 0.995 [0.988, 1.006] | 1.003 [0.990, 1.014] |
| Disk 256 KiB, real sync | 0.994 [0.976, 1.028] | 0.985 [0.960, 1.013] | 0.994 [0.982, 1.011] |

### Noise floor

A second copy of the same C, timed in the same rounds. If its range overlaps the OkLang range above, treat the two as equal.

| Workload | v3 base run | v4 base run | v4 current run |
|---|---|---|---|
| Audio 1,024 | 0.999 [0.991, 1.003] | 1.005 [0.999, 1.012] | 1.007 [1.000, 1.019] |
| Audio 960,000 | 1.001 [0.995, 1.013] | 0.995 [0.991, 1.009] | 1.006 [0.992, 1.010] |
| Image 640x480 | 0.997 [0.988, 1.008] | 1.003 [0.994, 1.005] | 0.997 [0.990, 1.007] |
| Image 4032x3024 | 0.987 [0.926, 0.997] | 0.996 [0.986, 1.029] | 1.024 [0.988, 1.063] |
| Disk 4 KiB, stubbed | 1.001 [0.989, 1.022] | 1.001 [0.981, 1.010] | 1.002 [0.993, 1.013] |
| Disk 256 KiB, stubbed | 1.005 [0.993, 1.015] | 0.996 [0.987, 1.004] | 0.994 [0.977, 1.015] |
| Disk 256 KiB, real sync | 0.986 [0.954, 1.006] | 0.986 [0.961, 1.007] | 1.006 [0.985, 1.035] |

By that rule, the v4 differences that stand are audio in `v4 current` (faster) and image at 640x480 in both v4 runs (slower).

## Why v4 is faster than v3

The v3 compiler emits a checked helper call for each arithmetic step and buffer access. For the audio and image loops, v4 tests the index range once before the loop and then runs a copy without per-access index checks. If that test fails, a fully checked copy runs instead. v4 also uses 32-bit arithmetic where values are known to fit.

## Caveats

- **One machine, one compiler.** Three runs back to back, one per variant, 12 rounds each. No run was repeated or dropped.
- **Background load.** A leftover experimental fuzzer from v4 compiler testing kept another core (CPU 1) busy during the timings, which ran on CPU 3. It was stopped afterwards, and the timings were not rerun. Load average was about 1.5. Rounds are interleaved, so it affects C and OkLang alike, but it may add noise.
- **Clock speed** was not fixed (governor `powersave`).
- **Caches are warm.** CPU 3 has 48 KiB L1d and 3 MiB L2, with 36 MiB L3 shared. Audio 1,024 fits in L1, image 640x480 in L2, and audio 960,000 in L3. Image 4032x3024 is larger than L3 and is the noisiest CPU workload.
- **Disk input is always in the page cache**, so no figure shows cold reads. "Sync stubbed" replaces fsync with a no-op. System calls dominate, so parity there says little about generated code.
- **The C reference is plain portable C** at `-O3`, without hand-written SIMD, LTO or `-march=native`. A tuned C version could be faster.
- **Three small kernels** do not predict the speed of other programs.

## Setup

| | |
|---|---|
| CPU | Intel Core Ultra 9 275HX, pinned to CPU 3 for all runs |
| System | Linux 7.3.6-arch1-1 x86_64, ext4 on NVMe |
| C compiler | GCC 16.2.1 20260810, `-std=c11 -O3 -DOK_NO_MAIN` for C and emitted C |
| v4 compiler | `src/ok.c` sha256 `25462db1778f6bd25d2911819be59d0de43a5f2dd27b99cc2a0c348dec1ac530` |
| v4 binary | `ok` sha256 `4a2e3936106895842a2a88df2c29aa6275577379d34b704eb0c851f0d326ef41` |
| v3 compiler | source sha256 `c332da54e3f92dd1865bbed241066607bd3dcdb85ed5b05a5d3c771f7c6a34a4` |
| v3 binary | sha256 `b247d6145506a0ff4c106f20a8b5ce99e2bd57687b8a5918284053a528903553` |

## Raw data

- [results/v3-base.tsv](results/v3-base.tsv), [results/v4-base.tsv](results/v4-base.tsv), [results/v4-current.tsv](results/v4-current.tsv): unedited `raw.tsv` from each run. MEASURE.md describes the columns and has a command that recomputes the medians.
- [results/scores.tsv](results/scores.tsv): cases passed per version, model and task.
- [results/ok-v4-to-v3.patch](results/ok-v4-to-v3.patch): turns the final `src/ok.c` back into the exact v3 compiler source.

## Reproduce

From `oklang/`:

```sh
make
mkdir -p build
patch -o build/ok-v3.c src/ok.c systems/results/ok-v4-to-v3.patch
sha256sum build/ok-v3.c                 # c332da54...
cc -std=c11 -O2 -Wall -Wextra -Wpedantic -o build/ok-v3 build/ok-v3.c

OK=build/ok-v3 sh systems/score.sh systems/v3
sh systems/score.sh systems/v4

OK=build/ok-v3 CPU=3 sh systems/run.sh systems/base perf
CPU=3 sh systems/run.sh systems/base perf
CPU=3 sh systems/run.sh systems/current perf
```

Omit `CPU=3` on another machine to let the harness pick a core. The patch only applies to the `src/ok.c` with the hash above.
