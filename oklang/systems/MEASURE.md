# Measuring the systems tasks

Compares OkLang functions with handwritten C for the three tasks (`audio.ok`, `image.ok`, `disk.ok`). Run from `oklang/`:

```sh
sh systems/run.sh systems/base          # correctness, a second or two
sh systems/run.sh systems/base perf     # correctness, then timings, about 10 s
sh systems/score.sh systems/v3          # one row per submission folder below v3
```

Needs Linux 5.9+, cc, nm, sha256sum, awk. Exit status: 0 all pass, 1 some task failed, 2 setup problem. Environment: `OK` compiler, `REF` C reference folder, `CC`, `SEED`, `ROUNDS`, `CPU`, `KEEP=1`; see the top of `run.sh`.

## What a task goes through

Tasks are independent: one that fails does not stop the others. Each ends with `RESULT <task> <status>`.

| Status | Meaning |
|---|---|
| `pass`, `fail` | all cases passed, or some did not |
| `missing`, `check-failed`, `wrong-signature` | nothing was compiled |
| `emit-failed` | emitted C has the wrong ABI, does not compile, or uses or defines unexpected symbols |
| `setup-reference` | the C reference itself is missing or fails the cases |
| `setup-runner`, `perf-failed` | the runner stopped, or a timed run crashed or gave wrong output |

Only the `.ok` file is read from a submission. The C reference and the emitted C are compiled as separate files with the same flags, `-std=c11 -O3 -DOK_NO_MAIN`, without LTO. The C reference must first pass every case.

## Correctness

264 audio, 310 image and 255 disk cases, the same for every submission with the same `SEED`. Expected results come from a third implementation inside `runner.c`. Each case checks the result, every output byte, that inputs are unchanged, and that nothing outside the buffers was written (canaries, plus a no-access page on each side).

- **audio**: every reachable value of `3a+2b`, saturation, lengths 0 to 35, unequal lengths, random.
- **image**: every size from 0x0 to 7x7, every tile sum 0 to 1020, dimensions of 32768, out-of-range and overflowing dimensions, wrong lengths, random.
- **disk**: real files, checked byte for byte with their length, plus the exact sequence of read, write and sync calls. Includes an input offset above 4 GiB, input that ends early, unusable descriptors, and injected errors, short transfers, interruptions and sync failure.

Submitted code runs in a child process that keeps no file descriptor except the case's own scratch files (input read-only, output write-only). A seccomp filter kills it on any system call other than positional read/write, sync, clock and exit. Time, CPU, file size and core dumps are limited. Scratch files live in a private folder under `build/`, removed at the end.

## Timing

- Per round, three functions run once each: C, OkLang, and a second copy of the same C. The order rotates through all six permutations, so use a multiple of 6 for `ROUNDS` (default 12, at least 9).
- `OkLang/C` is the median of the per-round ratios, with quartiles. Above 1 means OkLang is slower. `C copy/C` is the noise floor: do not claim a difference when the two ranges overlap.
- All three share one process, one pinned core (the fastest one that is not CPU 0) and the same buffers. Calls are repeated to fill about 20 ms per sample. Warm-up rounds are not kept.
- Every sample's output is checked outside the timed part, after being made wrong beforehand.

Disk is timed two ways. **Sync stubbed** replaces fsync with a no-op and hits the page cache, so it shows CPU and system-call cost. **Real sync** includes fsync on the actual device. The input is always cached, so neither measures cold reads. One perf run writes about 350 MB through fsync, always to the same 8 MiB file; the stubbed runs rewrite cached pages, which the kernel may also flush.

Results hold for one machine, compiler version and filesystem. The run prints them, and they are in the raw file.

## Raw series

Each perf run keeps a new folder `build/systems-perf-<UTC time>.XXXX/` with `raw.tsv` and the exact `.ok`, emitted C and reference C it timed. `build/` is not in git, so copy the folder to keep it.

`raw.tsv` starts with `# oklang-systems-raw 1` and `#` lines for host, load and hashes. The tab-separated columns are task, workload, unit, units per call, calls per sample, round, position in round, variant (`c`, `ok`, `c2`) and nanoseconds per sample.

Recompute the paired medians:

```sh
awk -F'\t' '!/^#/ { t[$2,$6,$8] = $9; if ($6 >= n[$2]) n[$2] = $6 + 1 }
END { for (w in n) for (r = 0; r < n[w]; r++) printf "%s\t%.6f\n", w, t[w,r,"ok"] / t[w,r,"c"] }' raw.tsv |
sort -t"$(printf '\t')" -k1,1 -k2,2n |
awk -F'\t' '$1 != w { show(); w = $1; k = 0 } { q[++k] = $2 } END { show() }
function show() { if (k) printf "%.3f  %s\n", (q[int((k + 1) / 2)] + q[int(k / 2) + 1]) / 2, w }'
```
