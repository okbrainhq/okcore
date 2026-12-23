# K2b: faster C for the loops of G0

What the first look at gate G0 found, fixed in the emitter, for `ok` and `ok-opt`. The language, every result, status and message stay as they are.
Only the C of loops with a fast copy is another text (and of a loop around one: the third point). `src/ok.c` went from 4,575 to 5,056 lines.

## What the C looks like now

### 1. The narrow copy counts in 32 bits, too

```c
int32_t ok_i4 = (int32_t)INT64_C(0);
if (ok_f2 && ok_w2) {
    for (int64_t ok_v_i = INT64_C(0); ok_v_i < ok_t1; ok_v_i++, ok_i4++) {
        const float ok_t5 = ok_v_s[ok_v_i];
        const int32_t ok_t6 = (int32_t)ok_v_k + ok_counter(ok_v_i, ok_i4);      // was (int32_t)ok_v_i
```

- **When:** the index of a loop, without a step or with `step 1`, is itself what `f32` or `f64` converts, or an operand of a `+ - *` in it that is
  computed in `int32_t`. Then the test asks `start >= INT32_MIN && end <= INT32_MAX`, as part of `ok_w`; where a loop has no `ok_w`, of `ok_f`.
  For a loop inside another one it asks that of the *ranges* of start and end, both limits of both: where such a loop does not run, its
  start can be more than its end, and more than 32 bits.
- **The end, not the last index:** the counter reaches the end, and would overflow from 2^31 - 1. So a loop whose end is exactly 2^31 takes the wide copy now, or the
  checked one if there is no wide one (`f32(i)`, 2^31 passes).
- **Not the way that G0.md tried:** with `for (int32_t i …)` GCC gets what it needs, but Clang widens the index to 64 bits and the sum with it:
  `mix_add_ramp` went from 1.00 to 1.56, `mix_set_ramp` and `mix_scale_ramp` to 1.34. A second counter next to the index is right for GCC, and for Clang where
  the sum is `k + i`; with `i + 1` Clang takes it for the next index (`source_fade` 0.44 to 0.52). So **`ok_counter` takes one of the two numbers,
  by compiler**: `(int32_t)i` for Clang, which is what K2 wrote, and the counter for all others. It is the only text in the C that depends on the
  compiler besides the builtins, and both ways give the same number; the tests run both with each compiler.

### 2. Neighbours are behind one pointer

```c
const uint8_t *const ok_t13 = ok_v_card + ok_v_at;
const int32_t ok_t14 = ok_t13[0];                                               // was ok_v_card[ok_v_at]
const uint8_t *const ok_t15 = ok_v_card + ok_v_at;
const int32_t ok_t16 = ok_t15[1];                                               // was ok_v_card[ok_v_at + 1]
```

- **When,** in a narrow or wide copy: at least two elements of one buffer, array or table whose indexes are the same expression plus different numbers, and none of the two needs a
  test. "The same" is a tree of the same names, fields, numbers and operators; numbers up to 32 bits, on either side of a `+` or behind a `-`. Loads and stores are in one group.
- **The pointer is that of the element with the smallest number,** and not that of the part that changes: in `b[i + 3]` with `i` from -3 on, `b + i` would not be a pointer
  into the buffer, which C forbids even if nobody reads it. That the first element is valid follows from the proof for *its* index, which holds for every
  value that the names can have in the loop. So it does not matter that a pass, or a branch, never comes to it.
- Each access has its own pointer. C compilers see that they are equal, and nothing has to be declared earlier than it is computed.
- Programs that v0.7 accepts keep their C: the new form needs a buffer type of v0.8, or a bit operator, somewhere in the program.

### 3. Closer ranges for `& | ^ << >>`

Each `Int` has a second range (`low..high` in `Expr` and `Sym`, "closer ranges" in `ok.c`). It follows the rules of the first one, and better ones for the bit operators:

| | Range |
|---|---|
| `a & b` | 0 to the upper end of whichever side is never negative (before: only of a constant) |
| `a \| b`, `a ^ b` | as before, but now with the ranges of shifts below them: 0 to 2^k - 1 if neither side can be negative |
| `a << n` | from the ends of `a` and `n`, if the shift cannot trap |
| `a >> n` | the same, always if `n` is 0 to 63 |

- **It is used only by a preflight and in the fast copies.** Everywhere else the C stays what it was, because these ranges decide about types and checks in all C.
- So `f32((u ^ 0x8000) - 0x8000)` of two bytes is computed in `int32_t` from the bytes on, without a mask; and `T[b[i] >> 3]` is an index with a known range.
- They are known when the program is compiled. There is no range computed at run time for a bit operator: a test before the loop that fails, for example since `k ^ i` can be
  negative, would make a loop slow that is fast today.
- `(v >> 8) & 255` for a `v` that fits in 32 bits, a shift of 1 to 31, and a mask without the bits that come from the sign, is `(uint32_t)v >> 8` in a fast copy. `ok_shift_down` has a
  branch for negative numbers, and the four stores of `pcm_float_to_s32` got in its way: 0.79 instead of 0.92 to 1.04, which varied from run to run.

### 4. A loop in a loop: most of the test goes before the outer one

`resample_loop_outer` ran two whole preflights for each output frame. Now:

```c
bool ok_g141 = INT64_C(0) < ok_v_channels; /* the part of ok_f141 that is the same in each pass */
...                                                                             // all sums and products of channels, cap, taps, n
ok_a143 = ok_least(ok_l146, INT64_C(0), ok_a143);
ok_b143 = ok_end(ok_h146, ok_n_work, ok_b143);
for (int64_t ok_v_i = INT64_C(0); ok_v_i < ok_t110; ok_v_i++) {
    ...
    bool ok_f141 = ok_g141;
    if (ok_f141) {
        ok_f141 &= ok_v_rd >= ok_a143 && ok_v_rd < ok_b143;                     // was: 2 products, 5 sums of ranges, ok_last, 3 pairs of comparisons
        ok_f141 &= ok_v_i >= ok_a149 && ok_v_i < ok_b149;
    }
```

- **When:** a preflight that is inside a loop which has no fast copy itself (also a `while`), in a program that is not one of v0.7. What it computes only from constants, lengths, and names that are defined before the
  loop around and not assigned in it, goes there. A name that does change can be the base of a range: `name + lo..name + hi`, with `lo` and `hi` from outside. Adding or subtracting something from
  outside keeps that form. For an index of that form, and for each sum on the way to it, the condition is solved for the name: `ok_a <= name < ok_b`.
  Everything else (a product with such a name, two of them, `f32` of one) is computed in the loop, as before.
- **Nothing is weaker.** `ok_least` and `ok_end` are exact, also where the difference does not fit in 64 bits (tested against 128 bits). The only values that are refused and need not be:
  a sum that is exactly the largest `Int`, and ranges from outside that overflow among themselves although the name would bring them back, as in `x[v + big + big]` with `v` near `-big * 2`. The checked copy runs then.
- Moving the invariant parts alone did not help: 1.24 with GCC and 1.26 with Clang, instead of 1.26 and 1.23. Two pairs of comparisons are what brings it down, to 1.15 and 1.18. Without any test, but with the checked copies still there, it would be 1.08 and 1.05:
  that is what is left of finding 3, and the four checked operations for each frame.

## Measured

OkLang/C before (K2, `c2b8628`) and after, shipped flags, medians over three layouts of 36 rounds, with the floor (C copy/C, over both runs and all layouts). Both runs were made one after the other with `QUIET= make bench-g0`
on a shared machine, so they are indicative; the gated run is made elsewhere. All bits equal, 476,000 random cases for each compiler. "Before" has the sums of `pcm_convert_loops.ok` as they are in BreadMix, "after" the shape with `|` and `<<`.

| Kernel | GCC before | after | floor | Clang before | after | floor |
|---|--:|--:|---|--:|--:|---|
| `source_fade` | 0.42 | 0.38 | 1.00-1.00 | 0.44 | 0.45 | 1.00-1.00 |
| `pcm_s16_to_float` | **1.46** | 0.67 | 1.00-1.00 | 1.05 | 1.06 | 1.00-1.00 |
| `pcm_s24_3_to_float` | 1.24 | 0.93 | 0.99-1.00 | 1.01 | 1.02 | 1.00-1.00 |
| `pcm_s24_to_float` | **1.35** | 0.95 | 1.00-1.01 | 0.98 | 0.98 | 0.99-1.01 |
| `pcm_s32_to_float` | 1.05 | 0.49 | 0.99-1.00 | 0.72 | 0.72 | 1.00-1.01 |
| `pcm_float_to_s16` | 0.83 | 0.70 | 1.00-1.01 | 0.61 | 0.62 | 1.00-1.00 |
| `pcm_float_to_s24_3` | 0.73 | 0.70 | 0.99-1.00 | 0.71 | 0.71 | 0.99-1.00 |
| `pcm_float_to_s24` | 0.97 | 0.79 | 0.99-1.01 | 0.61 | 0.62 | 0.99-1.00 |
| `pcm_float_to_s32` | 0.82 | 0.80 | 1.00-1.01 | 0.58 | 0.58 | 0.99-1.00 |
| `mix_add` | 1.01 | 1.00 | 0.99-1.01 | 1.01 | 1.01 | 0.99-1.00 |
| `mix_add_ramp` | 1.17 | 1.05 | 0.97-1.02 | 1.00 | 1.00 | 1.00-1.00 |
| `mix_set` | 1.02 | 1.01 | 1.00-1.01 | 1.00 | 1.00 | 0.99-1.00 |
| `mix_set_ramp` | **1.29** | 1.02 | 0.99-1.00 | 1.01 | 1.00 | 0.99-1.00 |
| `mix_scale` | 0.94 | 1.00 | 1.00-1.01 | 0.99 | 1.00 | 1.00-1.00 |
| `mix_scale_ramp` | **1.31** | 1.00 | 0.99-1.00 | 0.99 | 0.98 | 0.99-1.00 |
| `resample_loop` | **1.47** | **1.37** | 0.99-1.01 | **1.38** | **1.29** | 1.00-1.01 |
| `resample_loop_outer` | 1.24 | 1.15 | 0.99-1.01 | 1.22 | 1.18 | 1.00-1.01 |
| geometric mean | 1.04 | 0.85 | | 0.87 | 0.86 | |

`resample_loop` is the shape that the guide advises against. On an efficiency core the means went from 1.05 to 0.86 (GCC) and from 0.87 to 0.85 (Clang).

**The checked copy (B7)** is the same text as before, but for the loops from bytes to floats, whose source is another one. The machine code of the checked resampler with Clang is the same, instruction for instruction. Times against the C, one layout:

| Kernel | GCC before | after | Clang before | after |
|---|--:|--:|--:|--:|
| `source_fade` | 0.88 | 0.89 | 1.21 | 1.20 |
| `pcm_s16_to_float` | 2.67 | 2.92 | 3.57 | 3.57 |
| `pcm_s24_3_to_float` | 2.26 | 2.29 | 2.62 | 2.62 |
| `pcm_s24_to_float` | 2.28 | 2.34 | 2.50 | 2.48 |
| `pcm_s32_to_float` | 3.67 | 3.91 | 3.78 | 4.09 |
| `pcm_float_to_s16` | 1.27 | 1.29 | 0.80 | 0.81 |
| `pcm_float_to_s24_3` | 2.20 | 1.95 | 0.88 | 0.90 |
| `pcm_float_to_s24` | 1.83 | 1.76 | 1.01 | 1.03 |
| `pcm_float_to_s32` | 1.68 | 1.68 | 0.96 | 0.96 |
| `mix_add` | 3.59 | 3.07 | 1.07 | 1.07 |
| `mix_add_ramp` | 3.24 | 3.24 | 3.89 | 3.90 |
| `mix_set` | 3.34 | 3.31 | 1.05 | 1.04 |
| `mix_set_ramp` | 3.47 | 3.38 | 4.15 | 4.60 |
| `mix_scale` | 2.79 | 2.75 | 1.02 | 1.00 |
| `mix_scale_ramp` | 3.40 | 3.47 | 4.22 | 4.14 |
| `resample_loop` | 7.06 | 6.73 | 4.80 | 6.04 |
| `resample_loop_outer` | 6.24 | 6.98 | 4.97 | 5.90 |

So the differences here, 4.97 and 5.90 for `resample_loop_outer` with Clang among them, say how much depends on where the code lies, and not that something has changed.

## For the authors of kernels

- **Bytes to numbers with `|` and `<<`, not `+` and `*`:** GCC joins the loads only for these, in the new C too. `pcm_convert_loops.ok` with sums stays at 1.46, 1.24, 1.36 and 1.09.
- No mask is needed any more: `f32((u ^ 0x8000) - 0x8000)`.
- In a loop that has short loops inside, put what changes into one `let` or `var`: `x[start + i]`. `x[a + b + i]` with two names that change is tested in each pass as before.
- An array that is declared in a loop is still set to 0 in each pass (`resample_loop`).

## Tests

All in `buffers.py` (`make test`, `make fuzz`), for both emitters, with the builtin and the portable helpers, with sanitizers and without.

- `counters`: ten loops with starts and ends around ±2^31, 2^32 and ±2^63, each of which stops after five passes, so that ends such as 2^31 and the largest `Int` really run; also loops in a loop that start beyond 32 bits and do not
  run, and a nest in one fast copy. 70,905 calls against exact numbers, in every copy, and with the counter of the other C compiler.
- `neighbours`: 23 loops, 12,558 calls: loads, stores, both, dependent stores, overlapping views, NULL, too short buffers, negative numbers, arrays and tables. `guarded.py` adds a test to the C that each pointer is an element of its buffer; no sanitizer looks at that.
  `random_buffers.py` runs with it too, and has loops over groups of neighbours now.
- `inner_loops`: 16 shapes, 337,440 calls with numbers at the ends of 64 bits; `ok_least` and `ok_end` against 128 bits.
- `closer_ranges`: 686 pairs of operands, 362,894 calls: a range that is too small loses bits. `range_ends`: 700 results plus a number that takes the true end of their range just out of 32 bits, so that a range that is too small by one shows.
- `vectorized` has the four bytes of a sample; `joined` asks GCC for the joined load, the joined store, and a ramp without vectors of `int64_t`. `fast_copies` has twelve more loops, `compiled_text` the new forms, and that they are not in the checked copy, outside loops and in v0.7 programs.
- To see that they notice something, I planted 79 faults in the new parts of `ok.c`, one at a time. The tests found 51. Of the other 28, 18 were gaps (a counter of an inner loop that starts at 0, `b[7 - i]` in a group, ends of ranges off
  by one, a sum that overflows on the way to a valid index, and others), and there are tests for them now; one showed code that was not needed, which is gone; and 9 change no result: two choose other C with the same effect
  (`low` or `high` alone outside of fast copies), one puts a test before a loop further out, one drops a condition that the operand of a masked shift does not need, one is about a case that cannot happen, and four concern a cast of a number that
  does not fit, which C leaves to the compiler and which does not matter there.

**Expectations that changed:**

1. `compiled_text` in `buffers.py`, "what is computed in int32_t": the narrow sum is `(int32_t)… + ok_counter(ok_v_i, ok_i…)` and no longer `… + (int32_t)ok_v_i`. It still has to be the only one.
2. `random_buffers.py` compiles with `-Wno-type-limits` (GCC), as with `-Wno-tautological-compare` (Clang) before. The new random programs met a warning that the C of K2 gives as well, and that I left as it is, because no loop is involved: `if len(T[0..(0 + 0)]) <= -2147483649`.
3. The functions of `operator_file` in `run.py` are called `op0`, `op1` now, because the new test uses `f64` in the same file. Nothing else about them changed.

## For the next packages

- `low(e)`, `high(e)` and `is_safe(e)` are the ranges to ask in the emitter, not `e->lo`, `e->hi` and `e->safe`: they know whether a fast copy is written. A new kind of expression with a range needs a line in `range_closer`.
- `element()` is the only place that writes a valid element, and `gen_index()` what it needs of the index.
- `is_same` returns false for what it does not know, so new kinds of places are in no group until somebody adds them. For a field of a state that is right: a store may change it.
- `is_outside` takes a name with one value from before the loop around to its end. The same warning: a field of a state is no such name.
- `put_before` writes before the loop around; everything there must be free of traps and of reads from memory.
