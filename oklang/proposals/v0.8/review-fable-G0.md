# Gate G0, expert reviewer's part — Fable

## Vote: PASS WITH CONDITIONS

The port of P3a is right, the build integration is right, and `make bench-g0` is a sound basis for the verdict once three small things in it are repaired. I found **no defect in the ported code** and nothing that needs a decision of the plan changed.

The vote holds only if both of these are true, which the coordinator checks against the tables:

1. **The fixed compiler (K2c, accepted by the language reviewer) is vendored**, GB+T and all comparisons pass with GCC and Clang, and the bits are equal (section 5, T0 and T1).
2. **The quiet-machine run confirms B6** with the exact numbers of section 5 (T2 to T4), after the conditions `P3a-R` of section 6 are met.

What is merged today (the K2 compiler, `c2b8628`) does **not** pass G0 by itself: with GCC five kernels are above 1.25. G0 passes only with the emitter of K2b, repaired by K2c. So K3a must not start on `c893e5d`, as the language reviewer says; I have no reason to add to that.

### What I checked, and how

Read-only on `oklang-port` (`git diff c559676 0966312`). A scratch copy made with `git archive` in `/home/azero/data/fable-g0-061/`, GCC 16.2.1 and Clang 23.1.5, at most 4 jobs, niced. Nothing in the repository was changed. **No timing was done**; every speed number below is the workers'.

| Check | Result |
|---|---|
| `third_party/oklang/ok.c` against OkCore `c2b8628:oklang/src/ok.c` | **Same file** (sha256 `584ff654…`); `LICENSE` the same; `sha256sum -c SHA256SUMS` passes |
| Read `source_fade_mix.ok`, `pcm_convert_loops.ok`, both C files and all generated C against the C of `c559676` | **Equal for every input the C defines** (section 1) |
| My own differential test, old C against the port in one process: 4.44 million fade calls and 3 million PCM calls per compiler; NaN with payloads, infinities, subnormals, both zeros, steps that are negative, NaN or infinite, lengths 0, 1, 2, byte strides from 0 (overlapping samples), float strides from 0, format numbers 4, 5, 77, -1, `INT_MAX` | **0 differences, 0 traps**, GCC and Clang |
| The same under AddressSanitizer and UBSan, `-O1`, both compilers | **Clean**, 0 differences |
| 1.56 million fade calls where the C is undefined, on the port only | No trap, no write outside the buffer |
| Coverage (`gcov`) of the generated C over 900,000 of those test cases (600,000 fade, 300,000 PCM) | **None of the 72 lines of a checked loop copy ran**; every fast copy ran, except the two "wide" ramp copies, which need 2^31 frames |
| `make cmp` for `source_fade pcm_to_float pcm_from_float mixer_kernels resample_loop`, GCC and Clang | 476,000 cases each, **equal to the C** |
| `test_source_fade`, `test_source_fade_trap`, `test_alsa_convert`, `test_alsa_convert_trap` | pass |
| `make lint`, `make macos-types` | pass: 3 generated files, 4 files that call them, the public headers; canary rejected |
| Generated C with BreadMix's warnings and `-Werror`, `-O3`, both compilers; build log | No warning. Flags of the generated objects equal those of the C except `-O3` and `-DOK_NO_MAIN` |
| Undefined symbols of the ported objects | `memset`, `ok_trapped_rt`, `ok_fn_*` (and the stack protector's symbol, as in all C here): no allocation, lock or system call |
| Module numbers in the glue | FNV-1a of `source_fade_mix` is `0x6b7cf1ba`, of `pcm_convert_loops` `0xc80e6cc3`: correct |
| The same two sources and both bench kernels through the **K2b** compiler (`c893e5d`), with `k2b/pcm_convert_loops.ok`'s form | Indicative only: no warning with the full set, headers identical, same bits, 0 traps |

Not done by me: the full `make san` and `make tsan` (I rely on the worker's GB+T), any timing, anything on macOS.

## 1. The port

### `source_fade`: right

- **Same bits.** The C is defined when no part reaches the ramp, or when `0 <= dist / step < 2^32`. There:
  - `ramp = if f64(steps) < f64(n) then trunc(steps) else n` equals `(uint32_t)(dist / step)` clamped to `n`, also at `steps == n`.
  - `min(gain + step * f32(i + 1), target)` is `target < g ? target : g`, which is the C's `if (g > target) g = target`, also for a NaN `g` and on a tie. Downwards, `gain - step * k` equals the C's `gain + (-step) * k` in IEEE arithmetic, zeros included.
  - A step that is 0, negative or NaN gives `ramp = 0` on both sides.
- **Where the C was undefined** (NaN or infinite distance, a quotient of 2^32 or more) the port takes the whole block as ramp and clamps. That is defined, and cannot trap: `trunc` is reached only for `0 <= steps < n`. Defined is not the same as silent, though: a NaN gain still gives NaN samples, as the C did in practice. The engine never makes one (gains are 0, 1 or `bm_fade_gain_after`), so this needs no change, only a sentence in the `.ok` file (D9).
- **Lengths.** `out` and `src` both get `n`. Every preflight then holds for `n >= 1`. For 2^31 frames or more the ramp runs in its checked copy, with the same result; no block is that long.
- **Thin C (A4): minimal and correct.** 34 lines: the loop over the parts and the NULL test, which need pointers in a C struct, and the trap answer. Passing `any` and `&any` is fine: the result is stored only on success.

### `pcm_convert`: right

- **To float.** The sign extension `((u + 0x8000) & 0xFFFF) - 0x8000` (and the `^` form of K2b) is exact for 16, 24 and 32 bits. S32: the C rounds once, from `double`; the port rounds once, in `f32(Int)`, and then divides by 2^31, which is exact. Same bits for all 2^32 inputs, by argument, and none differed in the test.
- **From float.** `round_sat` clamps in `F64` and rounds to nearest even with the 1.5 x 2^52 sum; that equals `lrintf`/`lrint` in the default rounding mode, and the clamp order equals the C's (`NaN` and anything at or below the lower limit give the lower limit). `v & 255`, `(v >> 8) & 255` on a negative `v` give the two's complement bytes.
- **An invalid format** writes zeros to the floats and nothing to the card, as the C does, for any number.
- **`span`** is `(n - 1) * stride + size`, and 0 for `n = 0`: correct for every stride, also 0 and strides smaller than a sample. For S24_LE it counts 4 bytes although 3 are read, which is what the frame holds. With it:
  - every preflight holds for `n >= 1` (`(n-1)*stride < len`, `+1`, `+2`, `+3` likewise, `(n-1)*step < (n-1)*step + 1`);
  - a stride or count that does not fit `int64_t` gives a trap, not an access: the safe direction.
- **Thin C (A4): minimal and correct.** `bm_pcm_format_name` stays C (it returns a text). The format numbers written out in the `.ok` file are tied to the enum by a `_Static_assert` until `extern const` exists: good.

### Realtime

Safe. The generated code calls only `memset`. The checked copy is bounded by the same loop counts. The trap answers use `ok_trapped_rt` (relaxed atomics) and `memset`.

### Trap handling (A8)

- **Right for both.** Silence, counted once, at the outermost C function; nothing is read from a result after a trap; the part that is left is not tried. `test_source_fade_trap` and `test_alsa_convert_trap` test exactly that, and the lengths.
- **"Nothing latches" is acceptable, and better than a latch here.** A8 latches for two reasons: a half-updated state cannot be trusted, and a deterministic bug would trap again. The first does not apply: these kernels keep nothing, and the fade's gains live in the engine and move on in C. The second costs a bounded amount (B7) and heals itself: a fade that traps in every block is over after 10 ms, and the track then gets its source directly.
  - A latch on the engine would turn one silent block of one track into silence on every output until the stream is built anew.
  - For the capture conversion a latch would lose the rest of the take; without one, later blocks are recorded.
- **One thing A8 does not say yet:** a trap in `bm_pcm_to_float` while recording puts a silent block into the take. Nothing better is possible, the fault is visible (count, status message, exit status), and with the lengths of the glue it cannot happen. It must be written down (P3b-G0-2).
- **Should the engine be told of a fade trap? No.** Not through `bm_fade_mix` (the header is frozen, A4), and not by a latch. The engine needs nothing for its own correctness; the user is told through `bm_fault`. Decided now; written into A8's table in P3b; tested at engine level in P10b (P10b-G0).
- **Line 0 and a module number kept by hand** until `ok unit`: acceptable for one package, because these three functions cannot trap with their glue, and the function name and status are there. The two constants go in P3b (P3b-G0-1).

## 2. Build integration

| Point | Result |
|---|---|
| A2: generated files under `$(BUILD)/gen`, not committed; headers order-only before every C object; a `.c` and a `.ok` may not share a name; compiler built by the host compiler without sanitizer or `CFLAGS` | Met (`Makefile:117-141`, `:279-300`) |
| A2: `-ffp-contract=off` on every object, the refused flags in `CFLAGS`, `OPT`, `OKOPT`, the `a * b + c` proof in every build with both flag sets | Met (`Makefile:69-82`, `:304-310`). On x86-64 without `-march` no compiler can fuse, so the proof says something only on other targets; that is what it is for |
| A3: `-O3` for generated C, `-O1` under `san` and `tsan`, everything else the same | Met; seen in the build log |
| P0-1: layout of A1; P3a owns this refresh; a refresh runs every test | Met. `check.sh:206` sends `third_party/oklang/*` to the full scope |
| P0-4: `-DOK_NO_MAIN`; no shared module | Met; `ok_lint.sh` refuses `use` |
| Warnings in generated C | None, full warning set, both compilers, `-O3` and `-O1` |
| macOS type check | Passes. `types.sh:28` leaves out `src/os/linux/`, so `pcm_convert.c` is not checked while its generated C is. Right today (the file is not built for macOS); remember it when the file moves next to the resampler |
| "Pinned by checksum" (A17, rule 1) | **Not enforced:** nothing in `make`, `make lint` or `make check` runs `sha256sum -c` for `third_party/oklang/` (D5) |

## 3. The benchmark method

**Sound:** three sides in one process, six orders in turn, 36 rounds from six process starts, median of per-round ratios with quartiles, three layouts, the floor per layout, both flag sets, an efficiency core, correct-first with spoiled outputs, realistic calls (256 frames, 1.4 µs or more per call), builds finished before any timing, both compilers in one command. The slow path is measured two ways, and the README says honestly why the fade and the PCM conversion have only one.

**The right kernels against the right rows:** all 17 are class `audio`, so "any single audio kernel" and the mean of B6 judge them. No other row of B6 is due at G0.

**Three things to repair before the deciding run** (conditions P3a-R3 to R5):

1. **A wait that times out is not in the tables.** `quiet.sh:18` says so on stderr only, and `g0.sh:74` writes "waited for a quiet machine" whatever happened. Also, the "% of all cores busy" in each file's header is sampled at `run.sh:49`, **before** the wait of `run.sh:61`, and once for six starts. So the tables cannot show that the machine was quiet. The floor still guards the result, but a verdict run must prove its own condition.
2. **`bench-checked` trusts a `sed` pattern** (`bench.mk:134`). If the emitter writes its guard differently, nothing is replaced and the "slow path" silently measures the fast one. The emitter is about to change again (K2c).
3. **The mean counts what is not judged.** `report.awk:125` takes every `audio` kernel: both shapes of the resampler, and a kernel whose floor is off. `resample_loop` (array in the loop) is printed as **STOP** although it is measured on purpose and excluded.

**Limits that are fine but must be said in `G0.md`:**

- The mean says little: 9 of the 17 kernels are faster than the C because the C is not vectorised (`lrintf` per sample, a branch in the loop). Like for like (six mixer kernels and the resampler) the indicative means are 1.03 (GCC) and 1.02 (Clang). The single-kernel row binds, as expected in my v2 review.
- `G0.md` says that the real `bm_resampler_process`, the mixer's block and the daemon are not measured. It does not say that the benchmark's `out` is **one buffer with channel c at `c * n`**, while the real function writes to **planar pointers** (`bm_sample_t *const *out`, `bm_resample.h:66-68`). OkLang has no such parameter; P5 must decide how the output is reached, and that can cost (P5-G0).
- Not in G0 at all: the meter loop, any filter, any kernel reached through a `state`. The first real measurement found two emitter problems that the hand-written forms had missed; expect the same for `state` (K3d-G0).
- 15 % of 24 cores is three and a half busy cores. With the paired method and the floor that is acceptable; it must only be recorded.

## 4. The numbers so far (indicative, loaded machine)

- **Rows of B6 that bind at G0:** "any single audio kernel" (accept and stop both at 1.25). "Geometric mean" passes easily (0.85 and 0.86 over 17; 0.82 and 0.84 over the 16 judged). Nothing else is due.
- **K2 as vendored:** GCC 1.46, 1.36, 1.29, 1.31 and 1.24-1.26: stop. Clang passes. **K2b:** every intended shape passes with both; the worst is `resample_loop_outer`, 1.15 (GCC) and 1.18 (Clang); next are `mix_add_ramp` 1.05 (GCC) and `pcm_s16_to_float` 1.06 (Clang).
- **The resampler needs no decision at G0.**
  - Array before the loop, 1.15-1.18: accepted, if the deciding run has it at or below 1.25 in every layout with both compilers. It is the only kernel clearly above 1.10 like for like, and the remaining cost is per frame (two interval tests, four checked operations), not in the inner loops. Its margin to the limit is small, and P5 adds the planar output and the `state`; that is why P5 gets a gate of its own.
  - Array in the loop, 1.37 / 1.29: **excluded** from the gate. It is the same computation in the shape the guide advises against, measured on purpose (P3a-3), and the extra cost is the language's zeroing of 128 floats per frame. I agree with the language reviewer: no change of language, keep it as a regression row.
- **B7 is acceptable.** Checked copies: resampler 5.9 to 7.0 times the C, ramps 3.2 to 4.6, PCM to float 2.3 to 4.1, PCM from float up to 2; on an efficiency core `mix_set` 5.1. In time: about 20 µs for a resampler block, 5 to 16 µs for a kernel over 64 tracks or 32 channels, against a period of 5,333 µs.
  - **Do I agree that the preflights cannot fail with BreadMix's lengths? Yes, for the fade and the PCM conversion**, by the algebra of section 1 and by measurement: none of the 72 checked lines ran in 900,000 test cases. The one exception is a fade of 2^31 frames or more.
  - For the mixer and the resampler it is still a claim about code that does not exist. B7's acceptance rests on "cannot happen", so that must be tested, not argued: K4c-G0-1, P3b-G0-4, P7b-G0-2.

## 5. The deciding run: exactly what must hold

**T0. The run.** `make bench-g0` with its defaults (`QUIET=30`, not `QUIET=`; 36 rounds or more), on the same machine and a performance core, GCC 16.2.1 and Clang 23.1.5. In `G0-TABLES.md`: the commit without "and changes"; the `ok.c` hash equal to `third_party/oklang/SHA256SUMS`; no program start measured after a wait that timed out (P3a-R3).

**T1. Bits and tests**, GCC and Clang: the five units "equal to the C" (476,000 cases per compiler); "bench-check: ok, 24 kernels, the three sides give the same bytes"; `make cmp-san` for those units; GB+T (`make check-plan BASE=oklang-port` and its `next:` to `CHECK PASSED`, `make san`, `make tsan`, `make lint`, `make macos-types`).

**Judged: 16 kernels,** shipped flags (C `-O2`, OkLang `-O3`), each with GCC and with Clang: `source_fade`; `pcm_s16_to_float`, `pcm_s24_3_to_float`, `pcm_s24_to_float`, `pcm_s32_to_float`, `pcm_float_to_s16`, `pcm_float_to_s24_3`, `pcm_float_to_s24`, `pcm_float_to_s32`; `mix_add`, `mix_add_ramp`, `mix_set`, `mix_set_ramp`, `mix_scale`, `mix_scale_ramp`; `resample_loop_outer`.

| | Must hold, per compiler | Otherwise |
|---|---|---|
| **T2. Floor** | `C copy/C` median within **0.97 to 1.03 in each of the three layouts**, for each of the 16 | That kernel is not decided: measure it again. Not a pass, not a stop |
| **T3. Single kernel** | For each of the 16: **median over the layouts <= 1.25, and the median of each layout <= 1.25** | Above 1.25 in the median or in any one layout: **STOP** (B6) |
| **T4. Mean** | Geometric mean of the 16 medians **<= 1.10** | Above 1.15: **STOP**. Between: see below |

**Excluded, reported only:** `resample_loop` (reason above; expected 1.3 to 1.4, and it may say STOP in its own row); all `*.slow` rows and the `bench-checked` table (B7); the equal flag set; the efficiency core.

**"Look again": not a stop, but not yet a pass.** I want to see the tables, and for (a) and (b) a second run of that kernel with 72 rounds (`make bench KERNELS=<name> ROUNDS=72`, both compilers):

- (a) a layout median of a judged kernel **above 1.20** (in practice: the resampler). Pass if the second run also has every layout at or below 1.25. If the two runs lie on both sides of 1.25, the reviewers decide, and I will ask for one emitter look at the resampler's per-frame tests before K3a.
- (b) an **upper quartile above 1.25** in any layout of a judged kernel, or a kernel whose six starts differ (G0.md reports this for `pcm_float_to_s24` and `_s32` with GCC under K2: 0.8 to 1.6 between starts). Then also the median of each start, from the raw series.
- (c) the mean of T4 **between 1.10 and 1.15**: the reviewers decide (B6). I accept if every kernel meets T3 and (d) holds.
- (d) the like-for-like mean (the six `mix_*` and `resample_loop_outer`) **above 1.10**. Indicative: 1.03 and 1.02.
- (e) a judged kernel **more than 0.10 above its K2b value** (`k2b/ratios.json`, `shipped`, `after`), even if below 1.25: K2c then cost speed, and the report says where.
- (f) a checked copy above 8 times the C for the resampler or above 5 for another kernel on the performance core: the bound I accepted in section 4 has moved.

Indicative values to compare with (K2b, median over layouts, GCC / Clang): `source_fade` 0.38 / 0.45; PCM to float 0.67, 0.93, 0.95, 0.49 / 1.06, 1.02, 0.98, 0.72; PCM from float 0.70, 0.70, 0.79, 0.80 / 0.62, 0.71, 0.62, 0.58; `mix_add` 1.00 / 1.01; `mix_add_ramp` 1.05 / 1.00; `mix_set` 1.01 / 1.00; `mix_set_ramp` 1.02 / 1.01; `mix_scale` 1.00 / 1.00; `mix_scale_ramp` 1.00 / 0.99; `resample_loop_outer` 1.15 / 1.18.

## 6. Conditions per package

None changes a decision of the plan. Each is checked by the review of its package.

| ID | Package | Condition |
|---|---|---|
| K2c-G0 | K2c | Besides the language reviewer's fixes: the C that the fixed compiler writes for BreadMix's five `.ok` files (three in `src/`, two in `tests/bench/ok/`) compiles without a warning with BreadMix's warning set, `-O3` and `-O1` with sanitizers, GCC and Clang; and the table "What is vectorised" has the same rows with 0 checks left as with K2b, or the report says what changed |
| P3a-R1 | the refresh that vendors K2c (P3a's owner, P0-1) | `ok.c`, `VERSION`, `SHA256SUMS`, `NOTICE.md` from the accepted commit. `pcm_convert_loops.ok` in the `\|` and `<<` form of `k2b/pcm_convert_loops.ok`, and the stale comment at `pcm_convert_loops.ok:8-9` gone |
| P3a-R2 | same | T1 of section 5, both compilers |
| P3a-R3 | same | The tables say, for every program start, whether the wait ended quiet, with the busy share measured after the wait; a file with a start that was not quiet is marked, and its kernels read "not judged" in "In short" (D1). Until then the full stderr of `make bench-g0` is handed in with the tables and has no "not quiet after" line |
| P3a-R4 | same | `bench-checked` fails if the `sed` of `bench.mk:134` replaced nothing in a file that has loops, or fewer guards than the file declares (D2) |
| P3a-R5 | same | `resample_loop` is class `extra` in `kernels.def:32` (or left out of the mean in another way), a kernel whose floor is off is not in the mean, and the report adds the like-for-like mean (D3) |
| P3a-R6 | same | Evidence, with the vendored compiler, that no checked copy of `source_fade_mix` or `pcm_convert_loops` runs in the `cmp` units and the tests (coverage, as I did, is enough until P3b-G0-4) |
| P3a-R7 | same | `G0.md` rewritten for the deciding run; it says that the benchmark's resampler output is one buffer while the real one is planar, and gives the like-for-like mean |
| K3a-G0 | K3a | BreadMix's idiom is in the tests: a loop bound and a ramp index copied from a state field of each storage type into a `let` (`let n = c.len;`), fast copy taken, both emitters, clean under UBSan at the ends of each type. It is the pattern of the language reviewer's G0-L2 |
| K3b-G0 | K3b | A buffer field passed as an argument gives the callee the same fast copies as a buffer parameter: a test compares the checks left in the loop (none) for both |
| K3d-G0 | K3d, with a small benchmark-only package in BreadMix's lane | **Before K4a starts,** at the joint review of K3a-K3d: the G0 method on kernels reached the way P7 and P5 will reach them, with the K3d compiler, as files under `tests/bench/` only: the six mixer kernels called with buffer fields of a state; the resampler loop with its position in a state; the mixer's meter loop; one filter. Each <= 1.25 in every layout, like-for-like mean <= 1.10, both compilers. A look (`QUIET=`) is enough to go on; a value above 1.25 goes to the emitter before K4a |
| K4c-G0-1 | K4b or K4c | A test build can count entries into checked loop copies of `rt fn`s (for example a macro in units that is empty by default). Its form is the language reviewer's to decide; if it is refused, BreadMix does it with coverage |
| K4c-G0-2 | K4a, K4c | A unit includes only the C headers it uses: today `<stdio.h>` and `<inttypes.h>` are included without a `main` (D8). `ok unit --report` keeps "arrays declared in loops" and adds loops whose preflight is tested again on each outer pass |
| P3b-G0-1 | P3b | With `ok unit` the trap value goes to the hook unchanged; `MODULE` at `source_fade.c:15` and `pcm_convert.c:16` is deleted |
| P3b-G0-2 | P3b | A8 gets its rows for `bm_fade_mix` and `bm_pcm_to_float` / `_from_float` (silence for the block, counted, no latch, why; a silent block in a take). `bm_fault.h:12-14`, `bm_source_fade.h:66-68` and `pcm_convert.h` say the same (comments only; no declaration changes) (D4) |
| P3b-G0-3 | P3b | After the switch to `ok unit` and the v0.8 refresh: `make bench-g0` again, T2 to T4 of section 5 again; a judged kernel more than 0.05 above its value of the deciding run is explained. This is the first measurement of the trap location (L20) by the real compiler |
| P3b-G0-4 | P3b | The count of K4c-G0-1 is in the test and sanitizer builds; the `cmp` units and the soak tests fail if it is not 0. `make lint` runs the checksum of `third_party/oklang/` (D5). The `cmp` units get the inputs of D7 |
| RT-B | P4, P6, P5, P7a, P7b | Each runs `make bench` for its own kernels in its gate, with both compilers, as a look, and reports the table. A kernel above 1.25 is reported to the coordinator at once, not at G1 |
| P5-G0 | P5 | The coefficient array is declared before the loop. Before porting, P5 says how the planar output is reached (a contiguous scratch buffer copied out in C, or buffer fields) and measures it. The real `resampler` kernel is <= 1.25 in every layout with both compilers at P5's own gate, with a look at 1, 2 and 8 channels. The lengths handed over are stated so that no preflight can fail |
| P7-G0-1 | P7a, P7b | The six kernels are functions with buffer parameters in the shapes measured at G0, called with buffer fields as arguments; no buffer field is indexed in a loop; fields are copied to `let` before a loop. Another shape (for example `copy` for `k_set` at gain 1) is measured first |
| P7b-G0-2 | P7b, P7c | B7 for the block: `bench_block` with every preflight failing, in µs against the period, reported at G1. `test_mixer_soak` fails on a non-zero count of K4c-G0-1 |
| P10b-G0 | P10b | The engine's C driver goes on calling `bm_fade_mix` by its C name. A test makes the fade trap in every block: the take goes on and is complete, other tracks sound, the fade ends, the engine is not latched, the count is right |
| REC-1 | a C-only fix, before P11a | The recorder gap (a kill between creating a track file and writing its header) is not caused by the port and is not part of G0. Find out whether it is on `main`. If so, fix it on `main` and bring it over (A9.4); if only on `oklang-port`, it is a regression of P2b and is fixed before G1. P11b's `test_recover_crash` covers it |

## 7. Defects and small findings

No defect in `src/`. All of these are in the measurement, the tests or the prose.

| ID | Where | What |
|---|---|---|
| D1 | `tests/bench/quiet.sh:18`, `tests/bench/g0.sh:74`, `tests/bench/run.sh:49` and `:61` | A wait that times out is reported on stderr only; the tables always say "waited for a quiet machine"; the busy share in the header is sampled before the wait and once per six starts |
| D2 | `tests/bench/bench.mk:134` | The `sed` that forces the checked copies is not checked to have matched |
| D3 | `tests/bench/report.awk:125`, `tests/bench/kernels.def:32`, `tests/bench/g0.sh:56-62` | The mean includes the excluded resampler shape and kernels whose floor is off; the excluded shape is printed as STOP |
| D4 | `include/breadmix/bm_fault.h:12-14`, `include/breadmix/bm_source_fade.h:66-68`, `src/os/linux/audio/pcm_convert.h` | The prose says that every trap on the audio thread latches, and the two headers do not say what a trap gives (`bm_fade_mix` returns true with a silent buffer) |
| D5 | `Makefile:279-282` | `ok.c` is compiled without its checksum being verified by any target |
| D6 | `tests/bench/G0.md:201-202` | The planar output of the real resampler is not named among what G0 leaves out |
| D7 | `tests/cmp/units_audio.c:36-37`, `:67-68` | Inputs the C defines and the units never try: a fade step that is negative, NaN or infinite; a NaN gain with such a step; a byte stride below the sample size or 0; a float stride of 0. I tried them: equal |
| D8 | `third_party/oklang/ok.c` (generated `source_fade_mix.c:4,7`) | `<inttypes.h>` and `<stdio.h>` are included although no `main` is emitted. Harmless; for `ok unit` |
| D9 | `src/transport/source_fade_mix.ok:16-17` | The comment says that the ramp is clamped; it should also say what an input outside the C's domain gives (a NaN gain stays NaN) |
| D10 | `src/os/linux/audio/pcm_convert_loops.ok:8-9` | "Put together with + and *" will be untrue after the refresh |
| D11 | `tools/test/macos/types.sh:28` | Note, not a defect: the glue in `src/os/linux/` is outside the macOS type check |

## 8. The worker's notes

| Note | Judgement |
|---|---|
| Stateless kernels: silence, counted, nothing latches; the engine cannot learn of a fade trap | Accepted, and the better choice (section 1). Documented in P3b, tested in P10b |
| Only the status is known on a trap until `ok unit` | Accepted for one package (P3b-G0-1) |
| `source_fade` defined where the C was undefined | Accepted. Verified: no trap, no stray write. D9 |
| P3a-1 taken by the coordinator on the owner's standing order, reported to the owner; the move is `0f91fcc` | Accepted. The refresh changes the same file again under the same word |
| The recorder gap | Not G0's; REC-1 |
