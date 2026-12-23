# K2: buffers of all types, slices, arrays, tables, and fast loops with floats

Items L2, L11, L21, the local arrays of L5, the tables of L8 and L22 as far as it concerns buffers, for `ok` and `ok-opt`. All of it is done, L11 and L21 included. The guide describes it ("Buffers", "Tables of constants"). `src/ok.c` went from 3,977 to 4,575 lines.

## What was added

| Syntax | Meaning |
|---|---|
| `x: F32[]`, `x: mut F32[]` | a read-only buffer and one that can be changed; elements `U8 I8 U16 I16 U32 I32 U64 I64 F32 F64`. In C: `const float *`, `float *`, and an `int64_t` length in elements |
| `Bytes`, `Samples` | the same as `mut U8[]` and `mut I16[]`, with their old names in signatures and messages |
| `f(x[from..to])` | a slice, as an argument for a buffer, also of a built-in function |
| `f(bytes(t))` | a `Text` as a `U8[]` |
| `text_len(b)`, `text_is(b, t)` | L2 |
| `copy(to, from);`, `fill(buf, value);` | L21, statements |
| `var w: U32[80];` | an array, all 0 each time the declaration runs |
| `const Q: F32[4] = [0.5, …];` | a table |

**Status codes:** none is new. 3 is also a slice that is not inside, a `copy` between different lengths, and a missing 0; 4 also a `fill` with a value that does not fit. The text of status 3 in the C says so, but only in a program that has one of these.

**In the C only if the program needs it:** the access helpers of each type (`ok_get_f32`, `ok_put_u32`, …), `ok_slice`, `ok_copy`, `ok_text_len`, `ok_text_is`, `static const` tables that a function really uses, and `ok_w…` before loops.

**Limits:** 64 KiB of arrays in a function (all declarations added up, also those in different blocks), 4,096 elements in a table.

**Ranges.** An element has the range of its type; that of an `I64` or `U64` is unknown. `len` of an array or a table is a constant. An index into them that is certainly valid (`table[v & 63]`, a loop from 0 to its size) is not tested in any copy, also outside of loops. A preflight computes ranges of `max` and `abs` now, as it did for `min` and `clamp`.

**Older C.** A v0.7 program gives the same bytes. The C of some programs of K1a and K1b is other text with the same results: `max` and `abs` in indexes can be proven now, and `f32(i)` and `f64(i)` convert from `int32_t` where the value is known to fit, or a preflight asks.

## Conversions in a loop (L11)

Before such a loop, the preflight computes the range of the operand of each `f32(…)` and `f64(…)` of an `Int` that changes in the loop. There can be three copies then:

| Copy | When | `f32(k + i)` is |
|---|---|---|
| narrow | all indexes are valid, every converted value fits in 32 bits (`ok_f`), and so do both operands of every `+ - *` in it that changes in the loop (`ok_w`) | `(float)((int32_t)k + (int32_t)i)` |
| wide | only `ok_f` | `(float)(int32_t)((int64_t)k + (int64_t)i)` |
| checked | else | `ok_add`, then a conversion from `int64_t` |

- L11 says that an operation that is not proven to fit "stays in 64 bits and only its result is narrowed". Whether it fits is known when the program runs, but one text of a loop is either narrow or not; so there are two.
- **Only `+`, `-`, `*` and a prefix `-` are ever narrow.** For `/`, `%` and `<<` it is not enough that both operands and the result fit (`-2147483648 % -1`, `0 << 32`), and they go through the same helpers as ever.
- **A part of the operand that does not change in the loop stays in 64 bits,** and only its value is cast: C compilers compute it once, before the loop. So `f32((k + big) - big + i)` runs in the narrow copy, although `k + big` does not fit (condition K2-2), and `f32((i + big) - big + k)` in the wide one.
- A conversion whose operand does not change in the loop asks nothing: `f32(n)` with a very large `n` does not make a loop slow.
- If the range of an operand cannot be computed (it comes from an `I64[]`, a `trunc`, a `var` that the loop assigns), it is converted from `int64_t`, in an otherwise fast copy.

## For the authors of the kernels of G0

**Loops with a fast copy, which GCC 16 and Clang 23 vectorize at `-O3`** (`vectorized` in `buffers.py` tests the first four):

| Shape | Note |
|---|---|
| `d[i] = d[i] + s[i] * g;` | |
| `d[i] = d[i] + s[i] * (start + step * f32(k + i));` | in the narrow and in the wide copy |
| `f32(i)`, and `f32(a - b + i)` with what stays the same first | not `f32(a + i - b)` if `a` and `b` are large: that is the wide copy |
| `d[i] = round_sat(s[i] * S24, -8388608, 8388607);` into an `I32[]`, the same into an `I16[]`, `f32(s[i])` from an `I32[]` or `I16[]` | no check is left |
| `h[j] = bank[a + j] + (bank[b + j] - bank[a + j]) * t;` | `a` and `b` are `let` values or parameters |
| `left[i] = s[2 * i]; right[i] = s[2 * i + 1];` and the other way round | |

*Measured* with `python3 tests/v8/buffers.py --time` on this machine (one pinned core), the emitted C at `-O3` against the two loops of `mixer.c:166-180` with `restrict` at `-O2`, 256 and 4,096 samples, both emitters: ramp 1.11 to 1.18 times the time of the C with GCC and 0.99 to 1.00 with Clang; plain gain 1.02 to 1.11 with GCC, and 0.95 to 1.06 with Clang for 4,096 samples. A call of the gain with 256 samples takes 10 to 18 ns with Clang, on both sides and depending on where the loop lies, so it says nothing.

*The three copies* of the ramp, 4,096 samples: with GCC narrow 626 ns, wide 626 ns, checked 1.8 to 2.0 µs; with Clang narrow 510 ns, wide 690 ns, checked 1.7 µs. So a preflight that fails costs a factor of about 3 here (B7).

**What keeps a check, or the whole checked copy:**

- **An index from an element** (`b[order[i]]`), a float (`x[trunc(at)]`), a shift, `wrap_add`, a call, or a `var` that the loop assigns stays checked on every pass. In a nest this makes the outer loop checked; the inner loops are tried on their own. So compute the position in the outer loop into a `let`, and let an inner loop go through `x[k + j]`: that is how `kb_resample` in `buffers.ok` works.
- **The end of the loop decides, not `break`.** `for i in 0..n { if … { break; } … }` with an `n` beyond the buffer runs checked.
- **A trap that depends on a value stays:** a store of an `Int` whose range is not known to fit the element. `round_sat`, `clamp`, `& mask` and reading from the same or a smaller type leave none. Integer sums from `var` are checked too.
- **A call of a function in the loop** is one call and one test for each pass, unless the C compiler inlines it. A call of a host function: no fast copy at all.
- **Fewer than 8 passes** (as far as the compiler sees): no preflight. For an array or table that needs none.
- **Sums of floats are not vectorized,** in C neither: the order of additions is fixed. For lanes, write several `var`.
- **A `var` with an `Int` is 64 bits.** `peak = max(peak, f32_bits(x[i]) & 0x7FFFFFFF)` is right and Clang vectorizes it; GCC 16 does not, although `f32_bits` itself is 32 bits. L1 expects that the meter "stays in `int32_t`"; it does so only up to the `var`. The meter is no kernel of G0, but B1 lists one. A change for it would belong to the ranges of a `var`, which no package has. `max` of `F32` values in a `var` is vectorized by neither, because of its rule for a NaN: use the bits.
- **Declare an array before the loop,** as L5 says. `kb_resample` does.
- **Overlap:** the C has no `restrict`. Both compilers test before the loop whether the buffers overlap, and vectorize if not.
- 3-byte samples have a fast copy without checks, but for SSE2 GCC vectorizes neither packing (`d[3 * i + 1] = …`) nor unpacking, and Clang only packing.

## Where the text was open, and what I chose

The stricter reading each time, as in K1a and K1b.

1. **`write_at` with a read-only buffer** is an error, although it only reads: its parameter is a `Bytes`, and "a read-only view never satisfies" one.
2. **Slices are arguments for built-in functions too:** `len`, `read_at`, `write_at`, `text_len`, `text_is`, `copy`, `fill`. All have "a buffer parameter". `len(x[a..b])` tests the slice, too.
3. **Both ends of a slice must be there** (no `x[a..]`), and there is no slice of a slice or of `bytes(t)`.
4. **An array has one dimension.** L5 shows only `U32[80]`; the three dimensions of L4 are those of fields. K3a has to make paths of several steps anyway. Its elements are those of buffers, so no `Bool[8]` yet.
5. **The 64 KiB** are the sum of all arrays that the function declares, also if two of them can never exist at once. A C compiler may give them separate places.
6. **A size** is what an `Int` constant can be, with operators, as for `round_sat` in K1b.
7. **An element of a table** is what a constant can be: a computed `Int`, or *one* float literal with or without a `-`, and so not the name of a float constant. No comma after the last one. The number of elements is always given and must be right.
8. **A constant cannot use a table** (`const N = LEN[0];`), nor `len` of one.
9. **`mut` before anything but `T[]`** is an error, also before `Bytes`.
10. **`U8` alone** is an error with its own message: it is the type of an element and not of a value.
11. **`fill(buf, value)`** resolves the buffer first, then computes the value, then tests whether it fits. `copy` resolves both, then compares the lengths.
12. **`memset`** only for a literal 0, or 0.0 (also as a constant). `-0.0` and everything else is a loop, so the sign stays.
13. **K2-1:** `copy` and `fill` ask for elements that are numbers (`is_number`), and not for "no state". So whatever type of elements comes later is refused until somebody allows it, also one that is not `TK_STORED`.
14. **L11 with two fast copies,** as described above. The text asks for a proof for each operation, and says what happens to one without; with only one fast copy, such an operation would make the whole loop slow, or be narrow without a proof. The third copy is written only if there is something to ask: not for `f32(i)`.
15. **L11 where the range of an operand cannot be computed:** the text says that the checked copy runs "if the proof fails". That is what happens if a range is known when the program runs and does not fit. If there is no range to test (`f32(q[i])` of an `I64[]`), there is nothing that could fail: the conversion stays one from `int64_t`, as in K1b, and the rest of the loop is as fast as it can be. The other reading would make every loop with such a conversion slow, and change no result. The same goes for an operand that does not change in the loop.
16. **A negative length** from C is against the rules (L22.6), as before. Nothing is read then: every index and every slice is an error, `copy` and `fill` do nothing.

Nothing in the plan was found to be wrong or impossible.

## Tests

`make test` and `make fuzz` run them for both emitters.

- **`buffers.py`** with the tables of `buffer_cases.py`: 212 programs that are refused (among them the `text(b)` counterexample of the reviews, and `numbers_only`, which is **K2-1**), calls with status, result and every element, all pairs of element types at all edges, and the bits of signalling NaNs. NULL, one-past empty, reversed and overlapping views, and the order of arguments with functions that write a log.
- **`conversions` in `buffers.py` is L11 with K2-2:** 39 operands of `f32` and of `f64` in a loop, among them `(k + m) - m + i`, `(i + m) - m + k`, `(k + i) % m` and `(k & 0) << (i + 30)`, at the ends of 32 and 64 bits, ±1: 21,204 calls against exact numbers. Each call is made three times, with sanitizers and without: as the preflight decides, with a preflight that fails, and with an `ok_w` that says no. So the checked copy runs for every call, the wide one wherever `ok_f` holds, and the narrow one only where it is proven. The test counts how often the preflight itself takes the narrow and the wide one.
- **`fast_copies` in `buffers.py`** says for 25 loops and arguments which copy must run, and `vectorized` which copies the C compiler must vectorize.
- **`buffers.ok` with `buffers.c`:** the types in C, what a host function gets, and twelve loops against C. Every result must have the same bits, also with fused multiply-add. SHA-1 with an array of 80 `U32` and a table is one of them.
- **`random_buffers.py`:** random programs with 14 buffers of all types against a model of all memory. Overlapping buffers, NULL for empty ones, slices as arguments, arrays, tables, `copy`, `fill`. Each runs in four forms: as it is with sanitizers and at `-O3`, with every preflight failing, and with every `ok_w` false.
- The harness of `run.py` takes buffers of all types, `NULL`, and `Part(of, start, length)` for a view of another argument. `Tests.table` also runs the wide copies.
- `compare.py`: `NEW` has the new types, `mut`, slices and the new functions; `EXCEPTIONS` has 33 more programs on both sides of these lines. Four messages of v0.7 name buffers now (`REWORDED`). Two expectations in `float_cases.py` that give a message to its end have the longer text.
- One old negative test is valid syntax now: `return b[0..2];` of `run.sh` is in `legacy.py`.
- To see that they notice something, I planted 92 faults in the new parts of `ok.c`, one at a time. They found 73. Of the other 19, 12 were real gaps (wrong ranges of `len` of an array and of a slice, a narrow operation under one that is not, and copies that are only slow), and there are tests for them now; two showed code that was not needed; and 5 change no result.

## What K3a can rely on

**Types**

- `Type` for buffers: `elem`, `writable`, `size` (0 for a parameter, else that of an array or a table). `buffer_type(elem, writable, size)` finds or makes one, so addresses still compare. `accepts(want, got)` is the rule for arguments: the same elements, and `mut` only from `mut`.
- `stored_types[]`, `ty_u8`, `ty_i16`: with `STORED(…)` a new one is a line, plus the two access helpers. `is_number` is what `copy` and `fill` accept; a plain state needs a case of its own there.
- `find_stored` looks a name up after the visible records; states must come first in the same way.

**Places and views**

- `E_SLICE` is `a[b..c]`, and `a` is any place for the checker (`check_buffer`). The parser still allows only a name before `[`.
- `check_place` accepts what is only an argument (names of buffers, slices, `bytes`), and `check_open` refuses it. Every new kind of argument belongs into the first.
- **`gen_view(e, pointer, in)` is the only way from a buffer argument to a pointer and a length.** It writes the ends and the test of a slice before it returns, so calling it once for each argument, in order, is L22.2. For a buffer field, load the pointer and the length there (L23).
- `is_valid_index(e)`, `length(e)` and `put_narrow(elem, e, value, in)` are shared by reads, stores and `fill`. `length` gives a constant for everything with a size, and `Expr.safe` of an `E_INDEX` says that the index is certainly valid. Fixed arrays in a state get both for free if their type has a `size`.
- Arrays are `S_VAR` without a value (`Stmt.e` is NULL; `s->type` has the size), and `Fn.arrays` counts the bytes. Local states add theirs there; so do several dimensions.
- `place()` writes the C name of a table and marks it as used. Do not call it for something that is not written: `gen_view` without `pointer` is for `len`.

**Preflight**

- `varies(e)` says whether an expression can change from pass to pass. It returns true for every element and every call. A field of a state has to be there too.
- An index that comes from an element of a wide type, or that is certainly too large, counts as open (`ends_above`). That is only so if the program has a buffer type of v0.8 (`typed_buffers`), because in a v0.7 program it would change the C.
- What `f32` and `f64` need is in `preflight_operand` and `preflight_conversion`; the names of `let` values in them are marked by `check_call`.
- `insert()` puts text before what has been written; `ok_w` is declared that way.

**For K4a:** a table is `ok_c<number>_NAME` in C, with the number of the constant in the program. It is `static const`, so units need not agree. Constants of other modules still have no name in a header.
