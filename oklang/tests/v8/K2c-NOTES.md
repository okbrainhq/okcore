# K2c: the tests that go before the loop around

What the language review of gate G0 asked for (G0-L1, G0-L2, G0-L3 of `review-astra-G0.md`), for `ok` and `ok-opt`. No change of the language and no new optimization.
`src/ok.c` went from 5,056 to 5,078 lines. The C of the four kernels of G0, and of `buffers.ok` and `kernels.ok`, is byte for byte that of K2b (`c893e5d`), from both compilers; so nothing that B6 times has changed.

## What was wrong, and what the C is now

### G0-L1: a guard that nobody defined

`for i in 0..2 { for j in 0..12 { x[i * i + j] = 12; } }`: nothing of this preflight can go before the loop around, but its first test was still the name of a guard from there.

```c
bool ok_f3 = ok_g3;                     // K2b: there is no ok_g3
bool ok_f3 = INT64_C(0) < ok_t2;        // now: the test of K2, next to the loop
```

One question decides now (`guarded` in `try_preflight`): is something computed before the loop around? If so, `ok_g` is defined there and `ok_f` starts with it, together with the local test if start and end are not both from outside.
If not, there is no `ok_g`, and `ok_f` starts with `start < end`. The proofs in the loop stay as they were.

### G0-L2 and G0-L3: `end - 1` in 32 bits, and a comparison that is always true

`let stop = z[0];` with an `I32[]` is an `int32_t` in C.

```c
bool ok_g4 = ok_v_a < ok_v_stop;                      // K2b; a warning if ok_v_a is a constant such as -2147483649
const int64_t ok_h4 = ok_g4 ? ok_v_stop - 1 : 0;      // INT32_MIN - 1, in int

const int64_t ok_t5 = ok_v_stop;                      // now
bool ok_g4 = ok_v_a < ok_t5;
const int64_t ok_h4 = ok_g4 ? ok_t5 - 1 : 0;
```

- Start and end each get such a temporary if the name is an `int32_t` (`wide_bound`), and the guard, the subtraction and all ranges that start with them use it. A name that is an `int64_t` anyway stays, so the C of most loops is the same.
- **Total, also if the loop around has no pass:** the guard `start < end` excludes `INT64_MIN` as an end, and in 64 bits that is the only end for which `end - 1` does not fit. The subtraction stays behind it. Everything else before the loop around is a function that wraps around or
  tests first (`ok_add_range`, …, `ok_least`, `ok_end`, `ok_last`), a comparison, or a copy.
- Whether a `let` is an `int32_t` is noted where its declaration is written (`Sym.small` in `gen_let`), and not computed again from its range: in a preflight the closer ranges count, and the declaration may have been written without them.
- For loops inside the one that the preflight is for, the end is still computed with `ok_sub` or `ok_last`, as before.

### The older case under `-Wno-type-limits`

`len(T[0..(0 + 0)]) <= -2147483649`: the length of a slice from the first element on is its end, and that can be an `int32_t`, while the checker knows no range of it. Now such a length is copied to an `int64_t` (`gen_view`, only for `len`, one line). So this is
repaired at the source, for comparisons and also for `u[0] = len(b[0..n])` into a `U32[]`, `fill` and `f32_from_bits`, which had the same warning. **The exemption in `random_buffers.py` is gone.** For Clang, whose exemption `-Wno-tautological-compare` is for `x == x`, the part of it that is the same warning is on again.
Checked with 40,000 random programs of the old generator, only for warnings: the C of K2b had 4 and 6 programs that GCC and Clang refuse or warn about (the undefined `ok_g`, and this one), the new one none.

## Audit: narrow names as text in arithmetic

An `Int` is an `int32_t` in C if it is a `let` with a known range, or a temporary of an operation, element, conversion or `if` that fits. Parameters, fields, lengths, indexes of loops and each `var` are `int64_t`. All places in the emitter that put an operand into C with an operator:

| Place | What it writes | |
|---|---|---|
| `try_preflight`, before the loop around | `start < end`, `end - 1` | **wrong: G0-L2, G0-L3** |
| `try_preflight`, in the loop | `l->start < l->end`, `l->end - 1`, the last index with a step | right: the end, the count and the step are `int64_t` or `uint64_t` temporaries |
| `gen_view`, length of a slice from 0 | the end as it is, for `len` | right number, **wrong type for who compares it** (above) |
| `gen_view`, other slices | `(int64_t)to - from`, `p + from`, `from > 0` | right: the cast is on the left operand, and so for both |
| `gen_arith` | `(int64_t)a op (int64_t)b`, or `(int32_t)` for both if everything fits | right |
| `gen_bits` | casts to `uint64_t` or `uint32_t`; a count | right: a sign is extended by the cast; `uint32_t` only for operands that fit |
| `gen_call`: `abs`, `wrap_add`, `wrap_mul` | `-(type)a`, `(uint64_t)a + (uint64_t)b` | right |
| `element` | `p + ((int64_t)index + first)`, `p + index` | right |
| `combine`, `plain`, `put_limit`, `preflight_inner` | arguments of helpers | right: the parameters are `int64_t` |
| `prove_index`, `put_fits`, limits | `lo >= 0`, `hi < length`, `>= INT32_MIN`, `>= ok_a` | right: only comparisons, with variables or with numbers of 32 bits |
| `put_narrow`, `f32_from_bits` | comparison with the ends of a type | right number; the warning came only from `len` |
| comparisons in `gen_expr` | `widen` next to a literal | right, now that no operand is narrower than its range says |
| `gen_move`, `gen_loop`, `gen_for` | comparisons, casts, the counter behind a cast | right |

So one place computed with a wrong width, and one gave a wrong type. This is also a test now: `raw_arithmetic` in `guarded.py` looks for the name of an `int32_t` next to an operator without a cast on either side, in the C of every program of `run.py`'s tables, `buffers.py`, `hoist.py` and `random_buffers.py`. It finds the line of G0-L2 in the C of K2b, and nothing now.

## References without anything before the loop around

`-DOKLANG_PREFLIGHT=1` builds `src/ok.c` as a compiler that puts nothing before the loop around, and `0` one that has no preflight at all: each loop once, with all checks. For tests only; without it, the compiler is what it was. The tests check the text of both: no `ok_g`, `ok_a`, `ok_b`, and with 0 no `ok_f`.

**`hoist.py`** (new, in `make test` and `make fuzz`):

- The programs of the review and their neighbours, with results from Python: 15 programs, 6,975 calls. Five indexes (a product, non-affine ones, a sum) × 13, 12, 14, 11 and 0 elements × skipped, left and empty inner loops × other work before the loop around; and ten pairs of bounds, with `int32_t` names on
  either side of names and constants inside and outside of 32 bits, × a short `for`, a `while` with a `Host` and 0, 1 or 3 passes, `break` and `continue` before the inner loop × reversed and equal bounds, `INT64_MIN` among them.
- **Everything with everything:** 1,134 loops in a loop × 164 rows of numbers = 185,976 calls. Seven loops around (a short `for`, one with 0 to 3 passes, `continue`, `break`, `while` with a `Host`, the same with `continue`, and one with its own preflight as a control) × nine starts × eight ends (constants
  inside and outside of 32 bits, `Int` parameters, `let` as `int64_t` and as `int32_t`, fields, `len`, names that change, expressions), and each loop around × ten bodies (nothing but `j`, only a product of the loop around, affine, with a base, mixed, with other work, a conversion, three with one more loop) × a base that changes before or after the inner loop, or not.
  Status, result slot (77 before), and all elements must be those of both references, which run in the same process. Buffers have their exact size, or are NULL. 68,270 calls end with an error, 13,412 of them after a store.
- `places` reads the C: for each loop around, the test must be found before it, in the loop, and in both, and "before" with all nine pairs of constant, `int64_t` and `int32_t`. So the table cannot become empty without a failure.
- Warnings are errors here without any exemption: `-Wall -Wextra -Wpedantic -Wshadow -Werror`.

**`random_buffers.py`** has both references as two more builds ("near" and "plain") with sanitizers, for the same calls and the same model of all memory, and a new kind of statement: a short loop around another one, with bounds of 32 and 64 bits and a base that changes before or after. It has no `while`, because its functions have no `Host`.

## What else the review advised

- **Done:** every use of `ok_counter` tests `(int64_t)n == i` in the builds with sanitizers (`guarded.counting`), in `run.py`'s tables, `buffers.py`, `hoist.py` and `random_buffers.py`.
- **Done:** no exemption from `-Wtype-limits` (above).
- **Done:** `guarded.without_fast` and `not_narrow` are now the only way to force another copy in `run.py`, `buffers.py`, `hoist.py` and `random_buffers.py`, and they count: as many changes as there are comments, tests of a preflight, and copies. `guarded.guarded` counts, too: as many tested pointers as
  there are elements behind one. `random_buffers.py` fails if 60 programs or more have no test before the loop around, no group or no counter.
  `tests/run.sh` counts the changes in the second of its two forced variants now, as it did in the first.

## Planted faults

24 in the changed lines, one at a time, with `hoist.py` for one build and with sanitizers: all 24 were found. Among them: the condition of K2b for `ok_g`; a guard that is always true, or `<=`; the local test lost, with a guard and without; only start or only end in 64 bits, for GCC and for Clang; the temporary as an `int32_t`; `end - 1` without
its guard; a `len` that is not widened; references that do have a preflight; a counter that does not count; a limit that is not tested; a name that changes taken for one that does not. A few of them only change the text or make a loop slow, and are found by the tests of the text.

## Expectations that changed

None. No expected result, status, message or text of an older test is another one. Three changes make tests stricter: the counted substitutions (also in one test of `run.sh`), the assertion in `ok_counter`, and the two warnings that are errors again. The random programs of `random_buffers.py` are others for the same seed, because of the new statement.
`Tests.table` in `run.py` compiles its calls once for each mode, and not once for each copy; the same calls run.

## Found on the way: a wrong result of Clang

`random_buffers.py --seed 3 --programs 300 --cases 100` fails with Clang 23.1.5 at `-O3`, in one build of six and in four calls: a NaN is 0. It is not from this package (the C of one of the two functions is the same as that of K2b) and not from OkLang. Plain C shows it:

```c
float one(int64_t n) { return 0.0f / (float)n * 0.1f; }   // one(0): NaN with GCC and clang -O0; 0 with clang -O1 and up
```

With `-O1` and more, Clang takes 0 divided by a converted integer, times something, for 0, although the integer can be 0. `0.0f / (float)n` alone is right. In a loop it needs a first pass that Clang computes on its own, as in `x[i] = f32(i) / f32(n) * 0.1`. The C of OkLang has nothing undefined there, so I changed nothing, neither in the emitter nor in the test.
`make fuzz` can meet it with Clang and another `SEED`; the coordinator should know, because "same bits" (A9) does not hold for such an expression with this Clang, in C neither.

## Gate

`make test test-v5 test-v6 test-v7 fuzz` with GCC 16.2.1 and with Clang 23.1.5, each for `ok` and `ok-opt`: all pass. The compilers and the generated programs run with AddressSanitizer and UBSan, changed programs included, and the C of `ok-opt` with the builtin and the portable helpers. `hoist.py` adds some minutes to `make test`.
Another 10,000 random programs with the new statement, for each compiler: no warning from GCC or Clang.
