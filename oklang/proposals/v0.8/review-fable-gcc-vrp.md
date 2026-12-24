# Review: the GCC error in K3b's gate (GCC PR 126313) — Fable

Read-only review, 2026-12-24. Nothing in the repository was changed, committed or pushed. All work was in `/var/tmp/fable-vrp/`, which is removed.
Machine: Core Ultra 9 275HX, GCC 16.2.1 20260810, Clang 23.1.5, x86-64. The machine is shared: **every timing below is indicative only**.

Each statement is marked **[T]** tested by me here, **[R]** reasoned (from reading source or from other results), or **[C]** taken from the K3b chat and not repeated.

## Verdict

| | |
|---|---|
| Plain C reproduced | **yes** [T] |
| OkLang reproduced, compiler built from a clean export of `oklang-v08` (`0c5997e`) | **yes**, `ok` and `ok-opt` [T]; also with the compiler of K2 (`c2b8628`) [T] |
| The plain C is well defined | **yes** [R], and no sanitizer report at `-O0` [T] |
| What it is | **GCC PR tree-optimization/126313**, fixed on GCC's trunk on 2026-08-01 (commit `8adc3726fe0c`), in no release. GCC 14.1 to 16.2 give the wrong result, 10.5 to 13.4 and trunk the right one [T]. Today's head of the `releases/gcc-16` branch still has the faulty code [T, read] |
| Scope | Two tests that leave to the same place, with only arithmetic between them, where the second compares the same value with something that is 0 or 1 **only if the first test holds**. In OkLang: a test that only says "the buffer is not empty", then an index like `min(1, len(x) - 1)`. `clamp` is not needed. 99 of 7,484 shapes I generated are wrong with `ok`, 54 with `ok-opt`; no loop, no preflight, none of the G0 kernels [T] |
| Decision | **c + a, not b.** `-fwrapv -fwrapv-pointer` for GCC: the emitters write it into every emitted `.c` as `#pragma GCC optimize ("wrapv", "wrapv-pointer")` for GCC 14 to 16, and BreadMix also passes both flags to GCC for all its C |
| Merge K3b before the repair | **no** |
| K3c may start meanwhile | **yes**, on K3b's branch |
| G0 timings again | **yes, for GCC only** (the kernels' machine code changes); Clang's stays byte for byte [T] |

Two corrections to the K3b notes, neither changes its conclusion: the pass that drops the test is `ifcombine`, not VRP (VRP only supplies the range that `ifcombine` misuses), and the error is not one of GCC 16.2.1 alone but of every GCC 14, 15 and 16 released so far.

## 1. Reproduction

### 1.1 Plain C

I typed the function from the listing in `K3b-NOTES.md` into a file of my own (`r1.c`) and did not use the chat's scratch files.

```c
__attribute__((noinline)) int f(int64_t n) {
    if (1 > n) return 3;
    int64_t hi = n - 1;
    int64_t i = 1 > hi ? hi : 1;
    if (i < 0 || i >= n) return 3;
    return 0;
}   /* main: volatile int64_t n = 0; f(n) must be 3 */
```

| Build | GCC 16.2.1 | Clang 23.1.5 |
|---|---|---|
| `-O0`, `-O1`, `-Og` | 3 | 3 |
| `-O2`, `-O3`, `-Os`, `-Oz` | **0, wrong** | 3 |
| `-O1 -ftree-vrp` | **0, wrong** | — |
| `-O2`/`-O3`/`-Os` with `-fwrapv` | 3 | 3 |
| `-O2`/`-O3`/`-Os` with `-fno-tree-vrp` | 3 | (Clang does not know the flag) |
| `-O2 -fno-strict-overflow`, `-O2 -ftrapv` | 3 | 3 |
| `-O2 -fsanitize=undefined` | **0, wrong, and no report** | 3 |
| `-O0 -fsanitize=address,undefined` | 3, no report | 3, no report |

All [T]. The chat's table is confirmed.

**Is the C well defined? Yes.** [R] For `n < 1` the function returns before any arithmetic. For `n >= 1`, `n - 1` is in 0 … 2^63−2, so it cannot overflow; the rest is comparisons and a choice between two values. There is no pointer, no shift, no division, no uninitialised value, and `main` only reads a `volatile`. So `f(0)` is 3 by the C standard. [T] agrees: UBSan and ASan at `-O0` report nothing.

**What GCC does.** [T] The machine code of `f` at `-O2` is `return n <= min(n - 1, 1) ? 3 : 0;` — the test `1 > n` is gone, so `f(0)` computes `0 <= -1` and returns 0. The dump (`-fdump-tree-ifcombine-all`) shows the pass and the steps:

```
before ifcombine:   if (n <= 0) goto exit3;
                    # RANGE [0, 9223372036854775806]   hi = n + -1;        <- ranges that VRP stored; true only below the first test
                    # RANGE [0, 1]                     i  = MIN_EXPR <hi, 1>;
                    if (n <= i) goto exit3;
ifcombine:          Applying pattern match.pd:9860   (X > a and X > b  ->  X > max(a, b))
                    Applying pattern match.pd:9868   (max of two values that are 0 or 1  ->  a | b)
                    Applying pattern match.pd:239    (x | 0  ->  x)
                    optimizing two comparisons to n > i
```

`n > 0 && n > i` became `n > max(0, i)`, then `n > (0 | i)`, then `n > i`, because the stored range says that `i` is 0 or 1. That range is only true where `n > 0` holds, and the merged test is evaluated where it does not.

- `-fdisable-tree-ifcombine` gives 3 [T]. Disabling `evrp` alone or `vrp1` alone still gives 0; disabling both gives 3 [T]. So VRP is the supplier and `ifcombine` the place of the error. GCC has no `-fno-…` option for `ifcombine` [T: none in `--help=optimizers`], and `-fdisable-tree-ifcombine` is a developer's option that prints a note for every file, so it is no candidate.
- **The cause in GCC's source** [T, read from the mirror]: `follow_outer_ssa_edges` in `gimple-fold.cc` is meant to clear such a range for the time of the fold. In GCC 13, 14, 15 and 16 it returns early, *before* clearing, when the type of the value has undefined overflow (signed integers without `-fwrapv`, pointers without `-fwrapv-pointer`). Trunk swapped the two steps: *"gimple-fold: fix follow_outer_ssa_edges for undefined overflow cases [PR126313]"*, 2026-08-01. Its message describes the same chain with `min` in the place of `max`, and names the pattern that made it reachable (`r14-868`, new in GCC 14).
- **Which versions** [T, Compiler Explorer, x86-64, `-O2`]: wrong with 14.1, 14.2, 14.3, 14.4, 15.1, 15.2, 15.3, 16.1, 16.2; right with 10.5, 11.5, 12.4, 12.5, 13.1, 13.3, 13.4 and trunk. With `-fwrapv`, with `-fno-tree-vrp` and at `-O1`: right with 14.4, 15.3, 16.2.
- **Not backported** [T]: the files of `releases/gcc-14`, `gcc-15` and `gcc-16` fetched today all have the old order, and the history of `gimple-fold.cc` on `releases/gcc-16` has no such commit.

### 1.2 OkLang

Compiler: `git archive oklang-v08` (`0c5997e`) into a scratch directory, `make ok ok-opt CC=clang`. Program: my own (`p.ok`, six functions), and then the text of the chat's `gcc-vrp-q.ok`. A C harness of mine calls each function with a buffer of 0 to 3 elements that lies in the middle of 64 bytes, and looks at the status and at the bytes around it. The reference is the same C built with `clang -O0`.

| Function | GCC `-O1` | GCC `-O2`, `-O3` | GCC `-Os` | with `-fwrapv` or `-fno-tree-vrp` | Clang, all levels |
|---|---|---|---|---|---|
| `sink(x[1..len(x)]); x[clamp(1, 0, len(x) - 1)] = 9;` | right | **status 0, writes in front of the empty buffer** (`ok` and `ok-opt`) | **wrong** with `ok`, right with `ok-opt` | right | right |
| `sink(x[1..len(x)]); x[min(1, len(x) - 1)] = 9;` | right | **wrong** with `ok`, right with `ok-opt` | right | right | right |
| the same with `clamp(i, 0, len(x) - 1)`, `max(0, len(x) - 1)`, `len(x) - 1`; and `x[0] = 8;` first | right | right | right | right | right |
| the chat's `first` | right | **wrong** (`ok`, `ok-opt`) | **wrong** with `ok` | right | right |
| the chat's `pick`, `bare` | right | right | right | right | right |

All [T]. The same with the compiler of K2 (`c2b8628`): `first` is wrong at `-O2` and `-O3` with both emitters [T]. So the error is older than K3b, as the chat says.

`CC=gcc python3 tests/v8/toolchain.py` at `0c5997e` says "not affected" [T]: it does not know this error.

**K3b's failing step** [T], on a scratch export of `330b0bf`, `random_fields.py --programs 300 --cases 100 --seed 1`:

| | emitter `ok` | emitter `ok-opt` |
|---|---|---|
| `CC=gcc` | **fails**: the `-O3` form ends with a non-zero status and no output; the five other forms pass | passes |
| `CC="gcc -fwrapv"` | passes, all six forms, the same counts as the other forms | passes |
| `CC=gcc`, and a scratch `ok.c` that writes `#pragma GCC optimize ("wrapv")` | passes, all six forms | passes |

I did not look up that it is program 272 [C]; the step and the form are the ones the chat names.

## 2. How far it reaches

### 2.1 What GCC needs (the mechanism) [R from the source and the dumps, each part seen in a test]

1. **Two tests that leave to the same place.** In emitted C: two `return OK_INDEX;`, or two parts of one preflight flag.
2. **Between them only arithmetic** that GCC may move in front of the first test: no load from a buffer, no store, no call that is left after inlining, at most six statements. A store or a load that is used blocks it [T: the prefixes `x[0] = 8;` and a used `x[0]` give no wrong function].
3. **Both tests compare the same value in the same direction**, the first with 0 or 1: `X > 0` (that is `X >= 1`, `!(X < 1)`) and then `X > t`.
4. **`t` is a signed value computed between the tests, and VRP has stored for it that it is 0 or 1** — which is true only where the first test holds.
5. `-O2` or more (or `-O1 -ftree-vrp`), signed overflow undefined.

Then GCC 14 to 16 replace `X > 0 && X > t` by `X > t`. Where the first test fails, `t` is outside 0..1 (here −1), and the merged test passes.

In OkLang: `X` is a length. The first test is one whose only content is "not empty": `x[1..len(x)]`, `x[0..1]`, or `x[0]` whose value is not used. `t` is an index that is 0 or 1 for a buffer that is not empty and −1 for an empty one. The second test is the index test of `x[t]`. Result for an empty buffer: status 0 instead of 3, and a read or a write at `x[-1]`.

Other folds of the same kind may exist: the faulty code clears no range of *any* signed value below the first test, and I did not read all of `match.pd` for patterns that use one. The tests below found only this family. [R]

### 2.2 Is `clamp` needed? No. [T]

Any value that is 0 or 1 behind the first test will do. Wrong with `ok` at `-O2` and `-O3`, for each of the three first tests above and for a store, a load, and a `let` that is used as an index:

`clamp(1, 0, len(x) - 1)`, `min(1, len(x) - 1)`, `min(len(x) - 1, 1)`, `min(len(x), 2) - 1`, `clamp(len(x) - 1, 0, 1)`, `min(1, len(x) - 1) + 0`, `min(len(x) - 1, 1) * 1`, `1 - min(len(x) - 1, 1)`, `max(min(len(x) - 1, 1), 0)`, `min(max(len(x) - 1, 0), 1)`.

So it is not "any `a > b ? b : a` next to a range test" either. `min(2, len(x) - 1)` behind `x[2..len(x)]`, `clamp(i, 0, len(x) - 1)`, `min(i, len(x) - 1)`, `len(x) - 1` and `len(x) / 2` were all right: either VRP proves the second test and removes it (nothing is left to merge), or the range is not 0..1. In plain C, of 820 functions `if (n < A) return 3; t = …; if (t < 0 || t >= n) return 3;` with `min`, `max`, shifts, masks, a second variable and the form of a preflight, exactly 3 are wrong, all with `n < 1` and `min(n - 1, 1)`; the same 3 with GCC 14.1, 14.4, 15.3, 16.1 and 16.2, none with 11.5, 12.5, 13.4 and trunk [T].

### 2.3 The shapes that the emitters write [T unless marked]

I generated OkLang functions `fn f(x: mut U8[], y: U8[], i: Int, j: Int) -> Int`, emitted them with `ok` and `ok-opt` of `0c5997e`, and called each 500 times (lengths 0 to 4, `i` and `j` from −3 to 6), comparing status, result and all memory around the buffer with the same C built by `clang -O0`.

- Set 1: 18 first statements × 33 indexes × 6 uses (less 270 that use the second buffer without a test of it), and 18 × 32 loops: 3,870 functions.
- Set 2: 13 first statements × 24 indexes that are 0 or 1 × 11 uses (5 of them loops), and 13 × 14 loops: 3,614 functions.

| Build of the emitted C | wrong, `ok` | wrong, `ok-opt` |
|---|--:|--:|
| Clang `-O2`, `-O3` | 0 | 0 |
| GCC `-O1`, `-Os` | 0 | 0 |
| **GCC `-O2`, `-O3`** | **99** (36 + 63) | **54** (18 + 36) |
| GCC `-O2`/`-O3`/`-Os` `-fwrapv` | 0 | 0 |
| GCC `-O2`/`-O3`/`-Os` `-fno-tree-vrp` | 0 | 0 |
| GCC `-O2`/`-O3` `-fno-strict-overflow` | 0 | 0 |
| GCC `-O2`/`-O3` `-fdisable-tree-ifcombine` | 0 | 0 |
| GCC `-O2` with ASan and UBSan | 0 | 0 |

The 99 are: the three first statements `sink(x[1..len(x)]);`, `sink(x[0..1]);` and `let p = x[0];` (not used), each with the ten indexes of 2.2, each as a store, a load, and through a `let` (36 = 3 × 3 × 4 in set 1, 63 = 3 × 7 × 3 in set 2). The 54 of `ok-opt` are among them. The list is in `plan/gcc-vrp/shapes-wrong.txt`.

By kind of emitted C:

| Shape | As the first test | As the second test |
|---|---|---|
| **Index test** (`ok_get_*`, `ok_put_*`: `i < 0 \|\| i >= n`) | affected, if the index is the constant 0 and the element is not used | **affected** — every wrong function has it |
| **Slice test** (`ok_slice`: `from < 0 \|\| from > to \|\| to > n`) | **affected**: `1..len(x)`, `0..1` | not seen wrong alone (`x[t..len(x)]`, `x[0..t]`); wrong only together with an index |
| **`clamp`** | its own test returns status 7, another place: never merged with an index test [R] | supplies `t` |
| **`min`, `max`** | no test | supply `t` |
| **Loop preflight** (`ok_f = lo < hi; if (ok_f) { h = hi - 1; ok_f &= lo >= 0 && h < n; }`) | has the form, and `ifcombine` does merge such pairs (up to 31 in a kernel file), but as a plain `a & b` without the fold | none of 2,318 functions with a loop is wrong |
| **A test of the program itself** (`if len(x) < 1 { return -1; }`) | another place to leave to: not merged, no wrong function | |

For preflights I can only say this much: none was wrong, and where the first half of a preflight is false, the loop it guards runs zero times, so a wrongly chosen fast copy does nothing. For a nest whose outer preflight covers inner loops I have no such argument. [R]

`-Os` gave no wrong function in the sets, but the six-function file of 1.2 and the plain C are wrong with it: it depends on what is inlined. [T]

**Sanitizers do not protect.** The plain C is wrong with `-O2 -fsanitize=undefined`, without a report [T]. That the sets pass with ASan and UBSan at `-O2` is the instrumentation getting in the way, not a guarantee [R]. The tests of this repository use `-O1` for sanitizers, and `-O1` has no VRP: right in every test here [T].

### 2.4 The G0 kernels and what else is merged

I read five files of BreadMix's branch `oklang-port` (`e0466b0`) and nothing else there: `source_fade_mix.ok`, `pcm_convert_loops.ok`, `mixer_kernels.ok`, `resample_loop.ok`, `ws_code.ok`, `third_party/oklang/VERSION`, and the flag lines of `Makefile` and `tests/bench/bench.mk`.

- **None of the four kernels, nor `ws_code.ok`, has the shape.** [T] Emitted with `ok-opt` and with `ok` of `0c5997e`, built with GCC at `-O2` and `-O3` and `-fdump-tree-ifcombine-folding`: the pattern that starts the wrong fold (the `max`/`min` merge, `match.pd:9860` in this GCC) is applied 0 times in all five files. What `ifcombine` merges there is `a & b` of two preflight parts and range tests on one value. As a control, the same scan on one file of set 1 names exactly the six functions in it that are wrong, and no other of its 250.
- [R] It fits the sources: no `clamp`; the `min` and `max` of `source_fade` are on floats; every index is a loop counter or linear in one.
- [C] G0's comparison units (476,000 cases equal to the C, GCC `-O3`) saw no difference either.
- **The repository's own random programs at `0c5997e`, GCC:** `make fuzz` with seed 1 passed in K3a's gate [C]. I ran steps 1 to 9 of `make fuzz` with seeds 2 and 3: no wrong result, but two steps of each fail for other reasons (section 8) [T]. K3b's new generator met the error in one of 300 programs, with `ok` only [T]. So it is rare in random code. It is not rare in code that picks "the second element, or the only one".
- **BreadMix's hand-written C: not looked at.** The error is one of plain C, so it can be there. See section 5.

### 2.5 Not tested

Other targets than x86-64 (the pass is not target-specific [R]); GCC 13 and older with other shapes than my 820 (the faulty code is in 13 too, the pattern that reaches it is not [T, read]); other element types than `U8`; states and buffer fields beyond K3b's one failing step.

## 3. Decision: c + a, with `-fwrapv -fwrapv-pointer`, for GCC only. Not b.

### 3.1 (b) another GCC version: no

Every release of GCC 14, 15 and 16 has the error [T]; the fix is on trunk only [T]. GCC 13 would be the newest unaffected release, and nobody's system compiler will be GCC 17 for months. BreadMix is built with the user's GCC. A version cannot be required; the error has to be closed for the versions people have.

### 3.2 (a) which flag

| | `-fwrapv` (with `-fwrapv-pointer`) | `-fno-tree-vrp` |
|---|---|---|
| Removes the wrong results | all 153, the plain C, K3b's step [T] | all 153, the plain C [T]; K3b's step [C] |
| Why it is the cause and not this case | In GCC 14 to 16 the function that is to clear the range does so for a type that wraps and returns too early for one that does not. With these two flags every integer and every pointer wraps, so the range is always cleared: GCC then does for every value what the fix of PR 126313 does [R, read in the source of 14, 15, 16 and trunk] | VRP is the pass that stores ranges which hold only below a test; without it nothing is there to misuse. Shown for this case by disabling `evrp` and `vrp1` [T]. That no other pass stores such a range, I cannot show [R] |
| What it changes in the four kernels' machine code, GCC `-O3` | 8 to 570 lines of assembly: the order of operands of comparisons, other registers [T] | 736 to 5,779 lines [T] |
| Speed of the kernels (indicative, 3.4) | no difference beyond the noise of 1 % | up to 1.09 in a fast copy, up to 1.44 in a checked one |
| Known to Clang | yes | no: a warning, an error with `-Werror` [T] |
| UBSan's check of signed overflow under GCC | **off** [T] | stays |
| Used widely | yes (`-fno-strict-overflow` is these two flags) | hardly |

`-fwrapv-pointer` changes nothing in the kernels: the assembly with both flags is that with `-fwrapv` alone, byte for byte [T]. It is there because the faulty code skips pointers in the same way. No emitted C that I know compares a pointer that is computed between two tests [R], so it is the cautious half.

**`-fwrapv -fwrapv-pointer` it is.** It closes the place of the error, costs the least, and one flag pair can go to every compiler that knows GCC's options.

### 3.3 (c) why the emitters have to write it into the C

A flag on a command line protects the builds that have it. Emitted C is also built by the tests of this repository, by BreadMix, and by whoever gets the compiler from `make release`. What is lost here is a bounds test, without a message, with the default compiler of nearly every Linux system. So the protection has to travel with the file.

The emitted C already does this for another compiler: `#ifdef __clang__` / `#pragma STDC FP_CONTRACT OFF`. For GCC:

```c
#if defined(__GNUC__) && !defined(__clang__) && !defined(__INTEL_COMPILER) && __GNUC__ >= 14 && __GNUC__ <= 16 && !defined(OK_NO_GCC_WRAPV)
#pragma GCC optimize ("wrapv", "wrapv-pointer") /* GCC PR 126313: these versions can drop a bounds test otherwise */
#endif
```

directly after the `#include` lines of every emitted `.c`, never in a header (there it would reach the C that includes it).

What I tested of it, in scratch copies only:

- The plain C with this block in front: 3 at `-O1`, `-O2`, `-O3`, `-Os` here, and with GCC 14.1, 14.4, 15.3, 16.2 on Compiler Explorer; nothing happens with 13.4, trunk and Clang; no warning with `-Wall -Wextra -Wpedantic -Werror` [T].
- A scratch `ok.c` of `0c5997e` that writes it: none of the 7,484 functions of 2.3 is wrong, with either emitter, in any build of that table, plain `gcc -O2`, `-O3` and `-Os` included. With `-DOK_NO_GCC_WRAPV` exactly the 99 and 54 of the unchanged compiler are wrong again. The emitted C differs from that of `0c5997e` by these three lines and an empty one, and the headers not at all [T].
- K3b's failing step passes with a scratch `ok.c` of `330b0bf` that writes the one-option form (table in 1.2) [T].
- For the four kernels the assembly with the block is that of `gcc -fwrapv -fwrapv-pointer`, byte for byte; so `-ffp-contract=off` and the rest of the command line stay in force [T]. Also seen: `-fno-tree-vectorize` and `-ffp-contract=fast` keep their effect below the pragma [T, GCC 16.2.1 only]. In front of the `#include` lines it gives the same code for the kernels [T]; behind them is where every other test here had it.
- It builds with `-D_FORTIFY_SOURCE=3`, `-flto`, ASan and UBSan, `-Og` and `-O0`, with `-Wall -Wextra -Wpedantic -Werror` [T].
- **Clang's machine code for the four kernels is byte for byte the same with and without the block** [T].

**The reason for (a) on top of (c):** the GCC manual says of the `optimize` attribute, which the pragma is: *"Not every optimization option that starts with the -f prefix specified by the attribute necessarily has an effect on the function. The optimize attribute should be used for debugging purposes only. It is not suitable in production code."* [T, read today]. For these two options it has the effect, as far as the tests above go. A build that we control should not rest on that alone, and BreadMix's own C is not emitted. So BreadMix passes the flags too (section 5), and `make toolchain` shows on each machine whether the emitted C is right (section 4).

### 3.4 What it costs

**Speed: nothing that I can measure.** Indicative only: a harness of mine, not `bench-g0`; GCC `-O3 -ffp-contract=off`, the C of `ok-opt`, blocks of 256 frames, one performance core, the best of 5 rounds of 25 runs in changing order. "Again" is the unchanged build measured a second time, so it shows the noise. The pragma gives the machine code of the flags, so it is the same column.

| Kernel | Fast copy, ns | again | `-fwrapv` | `-fno-tree-vrp` | Checked copy, ns | again | `-fwrapv` | `-fno-tree-vrp` |
|---|--:|--:|--:|--:|--:|--:|--:|--:|
| `mix_add` | 19.5 | 0.886 | 1.006 | 1.012 | 56.8 | 1.000 | 1.000 | 0.983 |
| `mix_add_ramp` | 34.0 | 0.999 | 1.000 | 0.997 | 108.2 | 1.009 | 0.998 | 1.017 |
| `mix_set` | 16.8 | 1.000 | 1.000 | 1.004 | 59.1 | 1.000 | 1.000 | 0.961 |
| `mix_set_ramp` | 28.2 | 1.000 | 1.000 | 1.002 | 95.8 | 1.001 | 1.001 | 1.012 |
| `mix_scale` | 210.6 | 1.000 | 1.001 | 1.000 | 233.1 | 1.010 | 1.001 | 1.000 |
| `mix_scale_ramp` | 27.7 | 1.000 | 1.000 | 1.000 | 95.7 | 0.999 | 1.012 | 0.991 |
| `source_fade` | 23.8 | 0.994 | 0.991 | 1.000 | (no checked copy ran) | | | |
| `pcm_s16_to_float` | 97.8 | 1.000 | 1.004 | 1.000 | 197.2 | 1.004 | 1.001 | **1.111** |
| `pcm_s24_3_to_float` | 109.3 | 1.005 | 1.001 | 0.992 | 243.8 | 1.001 | 1.000 | **1.193** |
| `pcm_s32_to_float` | 69.4 | 1.005 | 1.000 | 1.008 | 301.0 | 0.999 | 0.999 | **1.225** |
| `pcm_float_to_s16` | 211.2 | 1.005 | 1.004 | 1.022 | 301.8 | 1.000 | 1.000 | **1.090** |
| `pcm_float_to_s32` | 256.4 | 1.007 | 1.003 | **1.085** | 443.9 | 0.992 | 0.998 | **1.441** |
| `resample_loop_outer` | 2279.9 | 0.997 | 0.996 | 0.999 | 2285.4 | 1.004 | 1.001 | 1.006 |
| `resample_loop` | 2756.9 | 0.997 | 0.998 | 0.997 | 2759.8 | 1.002 | 1.001 | 0.996 |

`-fwrapv` stays within 1.2 % of the unchanged build everywhere, which is the noise. `-fno-tree-vrp` costs up to 9 % in a fast copy and up to 44 % in a checked one. A first attempt at this table, while my other tests ran, was useless (ratios from 0.6 to 1.4 between builds, also between two Clang builds that should not differ); these numbers are from the machine after they had ended, with a load of about 1. [T, indicative]

**Byte identity of emitted C.** Three lines more in every emitted `.c`; headers do not change. Everything else is byte for byte what it was, the kernels included. The comparisons with older compilers (`make test-v7`, `test-v6`, `test-v5`, and the stored hash of `v5.ok`) have to take exactly this block out of the new C first. That is the one cost of (c) that (a) alone would not have.

**Portability.** Only GCC 14 to 16 see the pragma. Clang, MSVC and others skip it. `-fwrapv` defines what was undefined, so it cannot make right C wrong.

**Tests.** With GCC 14 to 16, UBSan no longer reports a signed overflow in emitted C [T]. Clang's UBSan still does, and the gate runs both. `-DOK_NO_GCC_WRAPV` switches the block off for a test that wants GCC's report, or wants to see the error.

**When it can go.** When no supported GCC is 14 to 16 any more. A point release that gets the fix still gets the pragma; that costs nothing but the above.

## 4. What `make toolchain` (`toolchain.py`) must do

It already shows one error of Clang and does not fail for it. For this error it must do more, because here the emitted C claims to protect itself:

1. **A second table**, for the bounds test: the eight lines of plain C, and three OkLang functions (slice and `clamp` and a store; slice and `min` and a load; an unused `x[0]` and `min(len(x), 2) - 1` and a store), each called with an empty buffer that lies inside a larger one. Modes: those it has, and `-Os`. For `ok` and `ok-opt`. Each OkLang function twice: as emitted, and with `-DOK_NO_GCC_WRAPV`.
2. **Right** is status 3 and no byte changed. **Wrong in the known way** is status 0.
3. **Exit status:**
   - an emitted function **as emitted** is wrong: `toolchain: FAILED: this C compiler drops a bounds test in the C of ok`, status 1, with and without `--strict`. This is the difference to the float error: it is not "an error of the C compiler that ok does not get around" any more, it is the protection not working.
   - only the plain C or the functions with `-DOK_NO_GCC_WRAPV` are wrong: `toolchain: AFFECTED (GCC PR 126313): this C compiler drops a bounds test in plain C. The C of ok is protected. Build other C with -fwrapv -fwrapv-pointer.` Status 0, also with `--strict`: otherwise the freeze of v0.8 could not be made with any GCC of today.
   - the plain C is right and a function with `-DOK_NO_GCC_WRAPV` is wrong, or a result is wrong in another way: FAILED, as the float part does for what it does not know.
   - nothing wrong: `not affected`.
4. The float part stays as it is. The status of the program is the worse of the two parts.
5. **`--scan`** (for section 5): `toolchain.py --scan FLAGS… -- FILE.c…` builds the plain C with `-fdump-tree-ifcombine-folding`, takes from its dump the pattern that begins the wrong fold (the last `Applying pattern` before `optimizing two comparisons`), builds each file the same way and names the functions in which `ifcombine` applies that pattern. It prints "nothing to scan" for a compiler whose plain C is right. I did this by hand (2.4); it found all six wrong functions of a file and no other.

Until the repair is merged, `toolchain.py` says "not affected" for GCC, which is wrong; nobody should read it as a statement about this error.

## 5. What BreadMix must do

Requirements only; I did not read its C or its build beyond the lines named in 2.4.

1. **Vendor the repaired compiler** (the emitted C then has the block), with new `SHA256SUMS`.
2. **Flags: `-fwrapv -fwrapv-pointer` for all C that GCC builds, hand-written and emitted**, at every level above `-O1`. Not for Clang (its numbers and its code then stay as they are). Reasons for *all* C: the eight lines are plain C; the C that stays C checks the lengths it hands to OkLang (L23), so a lost test there breaks the same promise from the other side; and one rule is less to get wrong than two. A sanitizer build at `-O1` or `-O0` may leave the flags out, so that GCC's UBSan keeps its check of signed overflow: without VRP the error cannot happen [T for all my cases at `-O1`].
3. **A probe when it is built**, as `fp-bits-ok.passed` is one: the eight lines of C, built with `$(CC)` and exactly the flags of the C (`ALL_CFLAGS`) and again with those of the emitted C (`OK_CFLAGS`), run with `n = 0`; and one emitted function of the three, through the vendored `ok`. Anything but 3 stops the build with a message that names PR 126313. Where the build cannot run what it builds (cross-compiling), it says so and goes on; the flags are there anyway.
4. **A scan of the existing C, once now and again when GCC changes:** `toolchain.py --scan` with BreadMix's flags *without* the two new ones over every `.c`, hand-written and emitted. Each function it names is looked at. This says whether anything that was tested or measured before was built wrongly. For the four kernels and `ws_code.ok` the answer is no [T].
5. **G0 again for GCC:** `make bench-g0` on a quiet machine with the new flags and the repaired compiler, against the same thresholds. The kernels' machine code under GCC is not what was measured (3.2), and the C side changes too if it gets the flags. **Clang's numbers stand**: its code does not change [T]. From my timings I expect no threshold to be crossed, but they are not G0 [R].
6. `tests/bench/G0.md`, "What stays open": one line that GCC 14 to 16 need the flags, next to the line about Clang's float error.

## 6. K3b and K3c

**K3b waits for the repair. K3c may start now.**

- The failure is not K3b's: it is in plain C, in `0c5997e` and in K2's compiler [T]. With the flag, and with a scratch emitter that writes the pragma, K3b's failing step passes [T]. So I have no doubt about K3b from this.
- But a merge now would put a red step into `oklang-v08` for GCC. `make fuzz` stops at its first failing line, so the step behind it would not run in anybody's gate until the repair.
- The repair is small, touches nothing K3b touched but one line's neighbourhood in `ok.c`, and K3c does not need K3b to be merged, only to exist. So waiting costs K3c nothing.
- Order: (1) the repair below on `oklang-v08`; (2) K3b takes `oklang-v08` in, runs its whole gate with both compilers, and its `make fuzz` with GCC is then green — that is the proof by the gate itself that the one failure was this error; its notes get the new gate table; (3) K3b is merged; (4) K3c, started on K3b's branch, takes `oklang-v08` in.

I checked the claim about the failure, not K3b as a package.

## 7. The repair as a package: K2d, "GCC 14 to 16 drop a bounds test (PR 126313)"

Base: `oklang-v08` at `0c5997e`. For `ok` and `ok-opt`.

### Changes

1. **`src/ok.c`, the start of `ok emit`** (the `printf` of `#include <inttypes.h>` … `#include <string.h>`, line 5449 at `0c5997e`): after it, for every program, the three lines of 3.3 and an empty line. Nothing in `ok header`. A comment in `ok.c` that says what it is for and why it is not in headers. My scratch patch is `plan/gcc-vrp/ok-pragma-scratch.diff`; it is a sketch, not the change.
2. **`tests/v8/toolchain.py`**: section 4, with `--scan`.
3. **A new test in `make test`**, `tests/v8/gcc_bounds.py`:
   - the functions of `plan/gcc-vrp/shapes-wrong.txt` (99) and as many of their neighbours that are right, both emitters, with the builtin and the portable helpers (`-DOK_NO_BUILTINS`), at `-O0`, `-O1`, `-O2`, `-O3`, `-Os` and with sanitizers, with the default flags of the tests and **without** `-fwrapv`: status, result and memory against a model, for lengths 0 to 4;
   - the same with `-DOK_NO_GCC_WRAPV`: wrong at `-O2` and `-O3` if and only if the plain C is wrong with this compiler. So the test shows on each machine that it can see the error;
   - text: every emitted `.c` has the block exactly once, before the first definition; no header has it; nothing else in the C differs from what the compiler without the change gives.
4. **The comparisons with older compilers** (`tests/v8/compare.py`, `tests/records/run.py --old`, the hash `V5_SHA256`): take exactly this block, these bytes, out of the new C before comparing, and fail if it is not there exactly once. Nothing else is taken out.
5. **`GUIDE.md`**, next to "Floats in C": GCC 14 to 16, what the emitted C does about it, that other C needs `-fwrapv -fwrapv-pointer`, `-DOK_NO_GCC_WRAPV`, and that GCC's UBSan then does not report signed overflow in emitted C.
6. **`tests/v8/K2d-NOTES.md`**: the error, the PR, the versions, what was chosen and what it costs, the expectations that changed.
7. **Optional, in `make fuzz`:** the two generators `plan/gcc-vrp/gen.py` and `gen2.py` with `drive.py` (7,484 functions, two minutes on this machine with 12 processes).

### Tests that must fail before and pass after (GCC 14 to 16; with Clang they pass before and after)

| Test | Before | After |
|---|---|---|
| `gcc_bounds.py`, as emitted | 99 functions wrong with `ok`, 54 with `ok-opt`, at `-O2` and `-O3` | none |
| `gcc_bounds.py`, `-DOK_NO_GCC_WRAPV` | (the macro does nothing) | the same 99 and 54 are wrong |
| `make toolchain CC=gcc` | "not affected" | "AFFECTED (GCC PR 126313) … The C of ok is protected", status 0 |
| `make toolchain` with an `ok.c` that leaves the block out (a planted fault) | — | FAILED, status 1 |
| The plain C | wrong | wrong: it is GCC's, and stays the control |
| After K3b has taken the change in: `make fuzz CC=gcc`, `random_fields.py`, seed 1 | fails in the `-O3` form | passes |

### Gate

With GCC 16.2.1 and Clang 23.1.5, for `ok` and `ok-opt`: `make test`, `make test-v5 test-v6 test-v7`, `make fuzz`, `make toolchain`. And, in the notes:

- the C of the four G0 kernels and of every `.ok` file under `tests/` differs from that of `0c5997e` by the block only;
- Clang's assembly of the four kernels is the same with and without the block;
- the planted fault above.

### Then, as their own packages

- **K3b**: takes `oklang-v08` in, whole gate with both compilers, notes.
- **BreadMix** (after the next vendoring): section 5, items 1 to 6.

## 8. Found on the way, not part of the claim

Both at `0c5997e`, both in files that K3b did not change, both seen because I ran `make fuzz` with other seeds than 1. Neither is a wrong result. [T]

1. **`make fuzz SEED=2 CC=gcc` fails in its first two steps** (`tests/fuzz.py`, both emitters): GCC stops at program 119 with `-Werror=aggressive-loop-optimizations` ("iteration 9223372036854775807 invokes undefined behavior") for a fast copy in code that cannot be reached (`if n != n`). It is a warning, at `-O2` and `-O3`; it is not this error (it stays with `-fdisable-tree-ifcombine` and with `-fwrapv`, and goes with `-fno-tree-vrp`); Clang builds the file. `random_buffers.py` and K3b's `random_fields.py` already pass `-Wno-aggressive-loop-optimizations`; `tests/fuzz.py` does not.
2. **`make fuzz SEED=3` fails in steps 4 and 5** (`tests/v8/random_loops.py`) before any C compiler runs: the generator writes a statement behind an `if` whose two branches both end in `break`, and `ok` refuses program 176 ("unreachable statement").

All other steps up to step 9 passed with both seeds. I stopped the runs after step 9 to free the machine, so steps 10 to 14 did not run.

## 9. What I ran, and what is left

- Scratch: `/var/tmp/fable-vrp/`, removed. Nothing was written to `/tmp` by me but what the harness of this chat itself puts there.
- From outside: GCC's sources and history from its public mirror; the GCC manual; Compiler Explorer, to which I sent only the plain C (the eight lines, and my 820 functions), nothing of the project.
- For the package (session files, temporary): `plan/gcc-vrp/shapes-wrong.txt`, `gen.py`, `gen2.py`, `drive.py`, `ok-pragma-scratch.diff`.
- Not done: a run of `bench-g0`; a look at BreadMix's C; other targets; the program number 272; steps 10 to 14 of `make fuzz` with seeds 2 and 3.
