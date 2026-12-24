# K2d: GCC 14 to 16 drop a bounds test (GCC PR 126313)

A repair that both reviewers of the plan decided, for `ok` and `ok-opt`, on top of K3a (`0c5997e`). The language, results, statuses and messages are as they were. `src/ok.c` went from 5,530 to 5,543 lines.

## The error

```c
int plain(int64_t n) {               /* plain(0) must be 3 */
    if (1 > n) return 3;
    int64_t hi = n - 1;
    int64_t i = 1 > hi ? hi : 1;
    if (i < 0 || i >= n) return 3;
    return 0;                        /* GCC 16.2.1 with -O2, -O3 or -Os comes here */
}
```

- This C is well defined. GCC makes one test of the two, `n > max(0, i)`, and takes `i` for the maximum, because it knows that `i` is 0 or 1. It knows that only behind the first test, which is gone then.
- The place is the pass `ifcombine`; the range comes from VRP. The cause is in `follow_outer_ssa_edges` (`gimple-fold.cc`), which should forget such ranges for the time of the fold, and returns too early for a type whose overflow is undefined.
- It is GCC PR tree-optimization/126313, repaired on GCC's trunk on 2026-08-01 and in no release. The review found 14.1 to 16.2 wrong, and 10.5 to 13.4 and trunk right. Clang does not have it.
- **In OkLang:** a test that only says "the buffer is not empty" (`x[1..len(x)]`, `x[0..1]`, an unused `x[0]`), then an index that is 0 or 1 if that holds, such as `min(1, len(x) - 1)` or `clamp(1, 0, len(x) - 1)`. For an empty buffer the function returned 0 and not 3, and read or wrote in front of it.
  Of 7,484 functions around such tests GCC 16.2.1 built 99 wrongly from the C of `ok` and 54 from that of `ok-opt`, all with `-O2` and `-O3`. It is older than K2. None of the kernels of G0 has it.

## What the C is now

Every emitted `.c` has this once, behind its `#include` lines, from both emitters and with `emit-v1`, too (`print_gcc_wrapv`):

```c
#if defined(__GNUC__) && !defined(__clang__) && !defined(__INTEL_COMPILER) && __GNUC__ >= 14 && __GNUC__ <= 16 && !defined(OK_NO_GCC_WRAPV)
#pragma GCC optimize ("wrapv", "wrapv-pointer") /* GCC PR 126313: these versions can drop a bounds test otherwise */
#endif

```

- **Why these two options:** with arithmetic that wraps, `follow_outer_ssa_edges` forgets the range always, which is what the repair of GCC does. `-fno-tree-vrp` also helps, but only takes away the pass that supplies the range here, and made checked loops slower in the review.
- **Why in the C:** who builds it may not know of the error, and what is lost is a test, without a message. A flag protects only the builds that have it.
- **Why not in a header:** it would reach the C that includes it.
- **Why the flags as well:** GCC's manual calls the `optimize` attribute, which this pragma is, a means for debugging. So a build that we control gives both options, too. C that is not emitted needs them anyway.
- **Inline functions in front of the block** are one more reason for the flags: GCC does not inline a `static inline` function that stands before the pragma into one behind it, unless the options on the command line are the same. Seen with GCC 16.2.1, `-O2` and `-O3`: a header with an accessor included before the block, called in a loop behind it, leaves a call; with both flags, with the header behind the block, or with `always_inline` it is inlined. Such a function is not protected by the block either.
  Nothing that `ok` emits today is hit: every function in the C is defined behind the block, and the block alone gives the machine code of the flags for the four kernels of G0. It matters once a program can name headers of its own (K3c).
- `-DOK_NO_GCC_WRAPV` switches it off, for tests and sanitizers. It is no way to build a program.

**What it costs.** With GCC 14 to 16 the machine code changes: that of the four kernels is the one of the two options on the old C, with `-O2` and `-O3` and from both emitters. So GCC's numbers of G0 have to be taken again; Clang's stay. And GCC's UBSan reports no signed overflow below the block (see "Sanitizers").

**When it can go:** when no supported GCC is one of 14 to 16.

## The builds that give both options

`okcore/Makefile` is the only one here that builds emitted C for use (`app`, `inventory`). It now gives both options to GCC 14 and later for all C that it builds, so also for `platform/ok_platform.c`, `okcore_platform.c`, `main.c` and its own tests, whatever `CFLAGS` says.
Not changed: `platform/test.sh`, `demo/test.sh`, `bench/` and `systems/` build emitted C only to test or measure it, and have the block. The root `Makefile` and `tools/release.sh` build the SDK and the compiler, which are C written by hand; a release has no emitted C in it.
`toolchain.py --scan -O2` names no function in `src/ok.c`, `platform/ok_platform.c` and the C of the SDK (`src/*.c`).

## `toolchain.py`

The part about floats is as it was. The second table has the C above and three functions (slice, `clamp`, store; slice, `min`, load; unused `x[0]`, `min`, store) with an empty buffer inside a larger one, at the levels of the first table and `-Os`, for both emitters: as emitted, and with `-DOK_NO_GCC_WRAPV` ("unprotected"). The controls that are known to be wrong have rows of their own.

| What is wrong | Last line | Exit status |
|---|---|---|
| the C as it is emitted | `FAILED: this C compiler drops a bounds test in the C of ok` | 1 |
| plain C with both options, too | `FAILED: …, also with -fwrapv -fwrapv-pointer` | 1 |
| only the C without the block, or something in another way | `FAILED: …` | 1 |
| plain C, and the C without the block | `AFFECTED (GCC PR 126313): … The C of ok is protected. …` | 0, also with `--strict` |
| nothing | `not affected` | 0 |

If `$CC` has one of the options, the emitted C is built without them as well: the block alone must do. The status of the program is the worse of the two parts, so `--strict` still fails with Clang 23.1.5, for the floats.

`--scan FLAGS... -- FILE.c...` takes the step that begins the wrong fold from GCC's own dump of the plain C, and names the functions of other C with the same step. The exit status is 1 if there are any.

## Tests

- **`gcc_bounds.py`** (`make test`): the 99 functions, 138 neighbours that were right, 81 others (nested `min` and `max`, a conditional, `-max(…)`, short loops and loops in a loop that need an element, the first of two errors, an invalid `clamp` alone, which gives 7, overflow, which gives 1, and `first`, `pick` and `bare` of the chat that found the error). Each with 0 to 4 elements against a model in Python: status, result, all memory.
  Both emitters, builtin and portable helpers, `-O0`, `-O1`, `-O2`, `-O3`, `-Os` and sanitizers, in three ways that must be right (the block alone, the two flags alone, both), and with neither. Then it must be wrong with `-O2` and `-O3` if plain C is wrong with this compiler, and right if not. So the test shows on each machine that it can see the error.
  Also: the block is in all C once and in no header, and nothing else is new, against a compiler that does not write it; `toolchain.py` fails with that compiler; and the sanitizers of the tests report a signed overflow.
- **`shapes.py`** (`make fuzz`): the 7,484 functions of the review, 500 calls each, 30 builds.
- **`wrapv.py`** has the block as the tests know it. `compare.py` (v0.7), `tests/records/run.py` (the stored hash of `v5.ok`, and `--old` for v0.5 and v0.6) and `tests/v7/run.py` (v0.6) check that it is there once and right behind the includes, take these bytes out, and compare the rest as before.

| Test, GCC 16.2.1 | Before (`ok.c` of `0c5997e`) | After |
|---|---|---|
| as emitted, `-O2` and `-O3` | 99 functions wrong with `ok`, 54 with `ok-opt` | none |
| with `-DOK_NO_GCC_WRAPV` | the macro does nothing | the same 99 and 54 |
| `make toolchain` | "not affected" (the old `toolchain.py`) | AFFECTED, protected, status 0 |
| `make toolchain`, `ok.c` without the call of `print_gcc_wrapv` | — | FAILED, status 1 |
| plain C | wrong | wrong: it is the control |

With `-DOK_NO_BUILTINS` the C of `ok-opt` has the same 99 wrong functions as that of `ok`. With Clang nothing is wrong in any of these.

**The C against `0c5997e`:** that of the four kernels of G0, of every `.ok` file under `tests/`, and of all others in `oklang/` differs by the block only; no header differs. Clang's assembly of the kernels is the same with and without the block (`-O2`, `-O3`, both emitters).

## Sanitizers

Below the block GCC's UBSan reports no signed overflow, with any level. The tests rely on that report, so their builds with sanitizers have `-DOK_NO_GCC_WRAPV`. All of these are `-O0` or `-O1`, where GCC does not have the error.

- They still report it, with GCC and with Clang: `run.sh` (`$REPORT`, `$ASAN`), `records/run.py` (`SANITIZE`, also for `v7/run.py`, `v8/run.py`, `floats.py`, `buffers.py`, `hoist.py`, `states.py`), `fuzz.py` with `random_loops.py`, and `random_buffers.py` with `random_states.py`. `gcc_bounds.py` tests that, with a function whose test for overflow was taken out.
- With Clang only: the C as it is emitted, as in the sanitized builds of `toolchain.py`, `gcc_bounds.py` and `shapes.py`.
- `run.sh` built `calls` with `-O2` and UBSan. It still does, and now runs the same calls with `-O1 -DOK_NO_GCC_WRAPV` as well, because `-O2` without the block would have the error.

## Expectations that changed

1. `compare.py`, `tests/records/run.py` and `tests/v7/run.py`: the C of today is compared without the block, after a check that the block is there once and in its place. No other byte is taken out, and `V5_SHA256` is the old one.
2. The builds with sanitizers have one more macro, see above.
3. `run.sh` runs the calls of `calls` twice, so it counts more passes than before.
4. `make toolchain` can fail for the C of `ok`, also without `--strict`.

No status, result or message that a test expected is another one.

## Not done here

- Buffer fields (K3b) are not on this branch, so there is no test of an effective empty buffer from a field. K3b's own `random_fields.py`, seed 1, is that test, once it has taken this in.
- BreadMix: vendoring, its flags, a probe, the scan of its C, and G0 with GCC.

## Found on the way

Both are in tests, at `0c5997e`, with other seeds than 1, and neither is a wrong result.

1. `make fuzz SEED=2 CC=gcc` failed in `tests/fuzz.py`, with both emitters: `-Werror=aggressive-loop-optimizations` for a fast copy that cannot be reached. It passes `-Wno-aggressive-loop-optimizations` now, as `random_buffers.py` and `random_states.py` do.
2. `make fuzz SEED=3` failed in `tests/v8/random_loops.py`, with both emitters: the generator put a jump at the end of both branches of an `if` and more statements behind it, which `ok` refuses. It leaves the second jump out now. The random numbers are used as before, so the programs that were valid stay the same but for that jump.

## Gate

On `5ddd207`, from clean copies, each target on its own, for `ok` and `ok-opt`. What came after it changes this file and one paragraph of `GUIDE.md`; `run.sh` and the tests of records and of v0.7, which read the guide, ran again on that with GCC and pass.

| Target | GCC 16.2.1 | Clang 23.1.5 |
|---|---|---|
| `make test` | 0 | 0 |
| `make test-v5`, `test-v6`, `test-v7` | 0, 0, 0 | 0, 0, 0 |
| `make fuzz` | 0 | 0 |
| `make toolchain` | 0: AFFECTED (GCC PR 126313), protected | 0: AFFECTED by the error with floats |
| `make toolchain STRICT=--strict` | 0 | not 0, for the floats, as before |

The first run of `make fuzz` with GCC was cut off before its last steps by the time limit of the shell it ran in, without a failure until then. The one in the table is a new, whole run.
Also: `okcore/` with `app`, `inventory` and `test`, and `platform/test.sh`, with both compilers. In a scratch copy of K3b (`330b0bf`), `random_fields.py --programs 300 --cases 100 --seed 1` with GCC ended with status 1 for `ok`; with this change to `ok.c` it passes for `ok` and `ok-opt`.
