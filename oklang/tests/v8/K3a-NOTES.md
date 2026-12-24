# K3a: states, without buffer fields and `ref`

Item L4 of the proposal except buffer fields and `ref` (K3b), with local states (L5) and `copy` of states (L21), for `ok` and `ok-opt`. The guide describes it ("States", and "Embedding" for the C side). `src/ok.c` went from 5,078 to 5,530 lines.
The C of the four kernels of G0 is byte for byte that of `9601f06`, from both compilers. A program without a state gets the same C and the same messages as before, but for two warnings that are repaired (W1 and W2 below).

## What was added

| Syntax | Meaning |
|---|---|
| `state S { x: F32, n: U8[4], f: Bool, c: Coef[8][2] }` | a struct in memory. Fields: `U8` to `F64`, `Bool`, states above, arrays of these with 1 to 3 dimensions |
| `s: S`, `s: mut S` | a parameter: read-only, or it can be changed. By reference: `const ok_st_S *ok_p_s`, `ok_st_S *ok_p_s` |
| `x: S[]`, `x: mut S[]` | a buffer of states: a pointer and a length, as for all buffers |
| `m.trk[i].send[k][0].target` | a path, to read, to assign, and as an argument if a state or an array is there |
| `f(m.trk[i].gain[a..b])`, `len(m.trk)` | arrays on a path are like other buffers |
| `to = from;` | copies a state. Both are places: parameters, variables, paths |
| `clear(place);` | 0 in every field |
| `copy(to, from);` | also for buffers and arrays of states |
| `var c: Coef;`, `var c: Coef[4];` | local ones, all 0 each time the declaration runs |

**Status codes:** none is new; 3 is an index in a path, 4 a value that does not fit a field. **In the C only if a state is declared:** the structs, `<stddef.h>`, `OK_LAYOUT`, and `ok_clear_S` for the states that are cleared and those in them. `clear` is a built-in name only in such a program, so the messages of others are what they were.

**Limits:** 256 fields, 16 steps in a path, 2,147,483,647 bytes for a state; 256 records and states in a file and 1,024 in a program together; 64 KiB for the arrays and states of a function, padding included.

## The layout

`typedef struct ok_st_S { …; } ok_st_S;` with the fields in their order as `f_NAME`, arrays with the sizes in the order of the source, and the padding that C gives them. A guard with a hash of all fields, as for records; two headers with one state agree or stop the C compiler, also if only a state inside differs.

`ok` computes size, alignment and offsets itself, because the 64 KiB of L5 need them: a field starts at the next multiple of its alignment, which for numbers and `Bool` is their size, for an array that of its elements, and for a state the largest one in it, of which the size is also a multiple. **`OK_LAYOUT` (`_Static_assert`, `static_assert` in C++) compares the size of each state and the offset of each field with that**, in the C and in the header. So `-fpack-struct`, or a target with another alignment of 64-bit numbers (32-bit x86), stops the C compiler instead of giving two layouts.

## The C of a path

```c
if (ok_v_i < 0 || ok_v_i >= INT64_C(64)) return OK_INDEX;
if (ok_v_k < 0 || ok_v_k >= INT64_C(8)) return OK_INDEX;
const float ok_t3 = ok_p_m->f_trk[ok_v_i].f_send[ok_v_k][INT64_C(0)].f_target;
```

- `gen_steps` computes the indexes from left to right, `put_steps` tests them from the root on, `step_text` writes the member access. For an assignment the value is computed between the first two, and for a slice its ends, so the order is that of L22. No address is formed before the tests. An index that is certainly valid, or proven by a preflight, has no test.
- **Every read of a number or a `Bool` goes to a temporary (`load`)**, so nothing that comes later in the expression can change it. It is an `int32_t` if the type of the field fits, else an `int64_t`.
- A state is copied through `const S *const ok_t = &from; to = *ok_t;`: `x = x` directly would be a warning of Clang.
- `ok_clear_S` stores a typed zero in each field, in loops for arrays. No `memset`, so the padding stays as it is.
- There is no `restrict` and no copy of a state that the program did not ask for.

## Loops

A field has the range of its type and nothing more, in both analyses. Nothing about its value goes into a test before a loop: `is_path` is asked in `preflight_expr`, `varies`, `is_same` and `group_element`, and `field_range`, `is_outside` and `outer_bound` never see one. What *is* proven is that an index of a path is valid, because that is about the index and a constant.

The idiom of L4, with the numbers in names before the loop:

```ok
fn f(m: mut Mixer, t: Int) {
    let start = m.ramp.start; let step = m.ramp.step; let k = m.ramp.pos; let n = m.count;
    for i in 0..n { m.mix[i] = m.mix[i] + m.trk[t][i] * (start + step * f32(k + i)); }
}
```

```c
    if (ok_f6 && ok_w6) {
        for (int64_t ok_v_i = INT64_C(0); ok_v_i < ok_t5; ok_v_i++, ok_i8++) {
            const float ok_t9 = ok_p_m->f_mix[ok_v_i];
            const float ok_t10 = ok_p_m->f_trk[ok_v_t][ok_v_i];
            const int32_t ok_t11 = (int32_t)ok_v_k + ok_counter(ok_v_i, ok_i8);
            const float ok_t12 = (float)(int32_t)ok_t11;
            const float ok_t13 = ok_v_step * ok_t12;
            const float ok_t14 = ok_v_start + ok_t13;
            const float ok_t15 = ok_t10 * ok_t14;
            const float ok_t16 = ok_t9 + ok_t15;
            ok_p_m->f_mix[ok_v_i] = (float)ok_t16;
        }
    } else if (ok_f6) {
```

**GCC 16.2.1 and Clang 23.1.5 both vectorize it** at `-O3` (4 floats, for plain x86-64), over arrays in the state as over buffers, and also where the arrays are passed to a function. With an `I32` or `U16` for `pos` and `count`, the second fast copy (sums in 64 bits) can never run, and both compilers drop it; with an `I64` it is there, and both vectorize it, too. `vectorized` in `states.py` tests that.
There are no timings here: the machine is shared.

**What is slow, by design:** a field in an index or a conversion inside the loop, such as `x[s.pos + i]` or `f32(s.pos + i)`. The end of a loop is no problem, since it is read once.

## Where the text was open, and what I chose

1. **`Int` as the type of a field** is an error that names `I64`: L4.1 lists storage types. So are records, `Text`, `Bytes`, `File` and `Host`.
2. **A buffer as a field** (`mut F32[]`, `F32[]`) has the message of a wrong type, or asks for a size. Nothing is reserved for K3b.
3. **A step** is a field or an index, and also the slice at the end. 16 are allowed, the root not counted.
4. **The largest state** has 2^31 - 1 bytes. L4 asks for sizes that do not overflow; this one is an object on every target, also with a 32-bit `ptrdiff_t`.
5. **Dimensions** are Int constants of 1 or more, as for arrays in K2. `T[8][2]` is 8 rows of 2, as in C.
6. **An array with several dimensions is no argument, except of `len`** (`len(c.send)` is 8). No parameter has such a type, and a view stays in its row (L22.6). There is no slice of rows either.
7. **An array of `Bool`** can be a field; its elements are read and assigned, and `len` works. It cannot be passed on, copied or filled as a whole: L2 has no `Bool[]`, and K2-1 wants numbers.
8. **`clear` and `=` are for a state, not for an array of states.** L4.9 says "plain states". `copy` does the second for arrays; for the first a loop. The message says so.
9. **`fill` never takes states:** there is no value of a state.
10. **`to = from;` takes places only,** no `if … then … else …` with states: a state is no value.
11. **`var c: Coef = other;`** is an error with a hint. L5 has only the form without a value.
12. **A local array has one dimension,** as K2 chose, but its elements can be plain states now. `var b: Bool[8];` stays an error.
13. **The order in `to = from;`:** indexes of `to`, indexes of `from`, tests of `from`, tests of `to`, copy: that of every assignment (L22.3). `copy(to, from)` resolves `to` first, as K2 chose for arguments.
14. **`len` of a path** computes and tests the indexes in it, although the result is a constant, as `len(x[a..b])` tests the slice.
15. **The names of states** are with those of records: unique in a program together, not for a parameter or variable where they are visible, and first when a type is looked up (L24.2). `NAME {` with a state is an error.
16. **States as parameters of a `host fn`** are allowed. L4.3 speaks of parameters without an exception.
17. **The padding** after a copy is not specified; C says so. `clear` leaves it, and the tests check that.
18. **Old programs with an error** keep the message to the byte: paths with more than one step are only parsed if the program has a state, and `clear` is only known then.
19. **Whether a state is plain** is a flag that is always true in K3a, since nothing else can be a field yet. All five places ask it. `-DOKLANG_NOT_PLAIN="Opaque"` builds a compiler, for tests only, which takes states by the start of their names for ones that are not.

Nothing in L4 was found to be contradictory.

## The conditions

| Condition | Where it is met |
|---|---|
| **Astra v2, K3a:** snapshots of state reads | `load` in `ok.c`; `TWINS` in `state_cases.py` (the first 12), with `Int`, `F32`, `Bool` and `U64`; `random_states.py` |
| recursively plain locals, copy and clear only, with arrays and L21 | `need_plain`, `Record.plain`; `not_plain` in `states.py` |
| checked byte products and sizes | `parse_field_type`, `parse_state`; `ERRORS` and `limits` |
| self-copy | `s = s;`, `s.trk[i] = s.trk[i];` and aliased parameters in `TWINS`; random |
| old locals do not count | `limits`: 900 records next to 64 KiB; `large-locals` in `compare.py` |
| **Fable K3a-1:** `copy` only for plain states: a handle, a buffer field, an extern state | `NOT_PLAIN`: 21 refused statements, for `=`, `clear`, `copy`, `var`, `var […]`, with the state itself, inside others, in arrays with two dimensions. These three kinds of fields do not exist before K3b to K3d, so a build with `OKLANG_NOT_PLAIN` stands in for them, and the same statements are valid without it. **K3b, K3c and K3d have to clear `plain`, and each needs one real refused program** |
| **Astra G0:** paths and captured values are resolved separately | `gen_steps`, `put_steps`, `step_text` against `load` |
| each index once | `slot` in `TWINS` writes a log of the order |
| target tested after the right side | `s.a[slot(s, i)] = slot(s, v)` and three more in `TWINS` |
| each link checked before an address | `put_steps` comes before every `step_text`; sanitizers |
| rows stay distinct | choice 6; `cube`, `send[1][k]` in `TWINS` |
| both places resolved before copying | `gen_path_assign`; the twin with `slot` on both sides |
| sizes with padding against the shared budget | `limits`: `Pair` has 9 bytes and counts 16 |
| `is_number` stays closed | unchanged; `fill(t.d[1], 0.0)`, `fill(t.c.b, true)` are refused |
| no reuse of `field_range`, of `is_same`'s fields, of `e->a->sym` | `is_path` in `preflight_expr`, `is_record` in `is_same`, `is_path` in `group_element`; `compiled_text` (elements next to each other) |
| only the storage range, in both analyses; every path and index visited | `check_step`, the `E_FIELD` case; `edges` (152 functions at the ends of all types), `compiled_text` (12 loops in which a path must be covered) |
| `s.x + bump(s)`, aliases, equal dynamic indexes, normal and forced copies | `TWINS`: every call as it is, without fast copies and without narrow ones |
| dimension products, padding | above |
| **Astra K2c, W1:** a wide literal as a length | `gen_view`, one comparison; `test`, `rev`, `stores`, `more`, `fits` in `hoist.py`, `-Wall -Wextra -Wpedantic -Wshadow -Werror` |
| **W2:** `a..a` and `len(x)..len(x)` | `wide_bound(…, again)`: a temporary for the end if it is the same operand; `self`, `lengths`, `same32` in `hoist.py`. A third one of this kind was there, `x[len(x)]` in a loop: `prove_index` takes it for what it is, never valid; `past` in `hoist.py` |
| actual C width for fields and function results | "Widths" below; the five programs with `stop` in `hoist.py`, `warn` in `states.py` |
| live `ok_counter` in the sanitized variants | "Counters" below |
| the Clang error pinned as a visible diagnostic | `toolchain.py`, at the end of `make test`, and `make toolchain`; below |
| **Fable K3a-G0:** a bound and a ramp index from a field of each type | `fields_to_loops` in `states.py`: ramp, bounds, and bounds of a loop in a loop, for `U8` to `I64`: 34,457 calls at the ends of each type and of 32 bits; 1,936 of them run with every checked copy taken out |

**Widths.** The emitter decides by ranges how to compare, and an operand must not be an `int32_t` in C if its range does not say that it fits one. For fields this holds because the temporary and the range come from the same type (`load` and `check_step`); the result of a function is always an `int64_t` temporary, and a `let` of it is an `int32_t` only where `ok-opt` knows a range. The other way round, a constant that does not fit must be an `E_INT` for the comparison to see it. The length of a slice was the only operand that broke either rule, in K2c the first and now the second.

**Counters.** The claim in `K2c-NOTES.md` was too broad. `ok_counter` tests its two numbers now in *every* sanitized variant of `run.py`'s tables, `buffers.py`, `hoist.py`, `random_buffers.py`, `random_states.py` and `states.py`, also without fast and without narrow copies, and with less of a preflight, wherever the C has the helper. Not instrumented: `random_loops.py`, whose sanitized and optimized builds share one file, and the C programs that go with an `.ok` file, such as `buffers.c` and `states.c`.

**The Clang error.** `toolchain.py` compiles plain C and the C of both emitters for `0 / n * 0.1` at `-O0` to `-O3` and with sanitizers, prints a table, and says `AFFECTED` with the version of the compiler. GCC 16.2.1: all 75 results right. Clang 23.1.5: 44 wrong, among them `trunc`, which gives 0 instead of status 9, and the loop to 12, while the loop to `len(x)` is right.
That is exit status 0, since `ok` cannot repair it. It is 1 if plain C is right and the C of `ok` is not, or if a result is wrong in another way; and with `--strict`, for the freeze (K4c). The emitter is unchanged.

## Tests

`make test` and `make fuzz` run them for both emitters, with GCC and Clang, with sanitizers, `-O2` and `-O3`, with the builtin and the portable helpers.

- **`states.py`** with `state_cases.py`: 176 refused programs, for every rule of L4, and the 21 above; 17 valid ones, with the new words as names; the layout of 82 states against structs written by hand and against the model, with `_Alignof`, `_Generic` for each field, and `-fpack-struct` as a counterexample; 46 functions written twice; `edges`; `fields_to_loops`; limits, each with one more; two and more headers in one C file; C++.
- **`state_model.py`** is the reference: it lays out states and does everything on bytes. It knows nothing of the compiler. It also writes the C program that makes the calls: status, result (untouched after an error) and every byte of all memory, padding included, unless a state was copied there. Each parameter has memory of its exact size, or they share some.
- **`random_states.py`:** random nested states (up to 4 levels, arrays with up to 3 dimensions), as parameters, buffers and local variables, with helpers that change them in the middle of an expression. In half of the calls parameters are the same state, one inside another, or an array in one. Six forms of each program, as in `random_buffers.py`, among them one compiler without any preflight.
- **`states.ok` with `states.c`:** a small mixer in the shape of `mixer.c` against the same in C, all bytes equal after 400 blocks; states for a host function.

**Planted faults:** 76 in the new parts of `ok.c`, one at a time, against `states.py`, the directed part of `hoist.py`, `random_states.py`, and a comparison of 682 older programs with the compiler of `9601f06`. The tests found 64. Of the other 12, 8 were gaps, and there are tests for them now: a float or a `Bool` that is read too late,
the lower end of the range of an `I32`, the offsets in `OK_LAYOUT`, elements in one group although their index is a field, and four that only make a loop slow (an index of a path in a slice, in a `len`, before a field, and a `U8` field as an index). So 72 are found.
The last 4 change no result: the tests of a path from right to left (they all give status 3), `varies` and `group_element` without their question about paths (both are only more careful than needed today), and one list instead of 1,024 for the types of arrays, which is slower.

## Expectations that changed

1. `tests/run.sh` counts 15 examples in `GUIDE.md`, not 13: there are two more.
2. `malformed.py` has tokens for states, so the changed programs for a seed are others than before.
3. `compare.py`: `state` at the start of a declaration is in `NEW`, the list of what v0.7 refuses and a later version need not; nine more programs on both sides of that line.

No result, status, message or text that a test expected is another one.

## What K3b to K4a can rely on

**Types.** `TK_STATE` with `record` and `writable`: `Record.type` is the read-only one and stands for a state as a field or element, `Record.changing` is `mut S`. `type_in(stored, writable)` is what a place is used as; `Expr.stored` what is in memory. `is_alike` and `accepts` are the rules for arguments. `Type.bytes` and `.align` are there for all that can be in memory.

**Buffer fields (K3b)** need: a case in `parse_field_type` with the length, and `plain = false`; in `type_in` their own `mut`, whatever the root is; `put_steps` and `length()` for an index behind one, with the pointer and the length read there each time; `gen_view`, which is still the only way from a buffer argument to a pointer and a length. `is_path` is already true for every element behind a path, so no preflight will take its value, group it or put its length before a loop: `outer_bound` accepts only a parameter's length and a constant one. The sizes of `print_state` and `OK_LAYOUT` then depend on the size of a pointer.
Protected lengths: a mark on the `Member`, asked in `check_assign`, `check_clear`, `check_move` and `accepts`; all writes go through these four.

**`ref` (K3b):** a name with a state type whose C is a pointer. `step_text` and `pointer_to` ask for `K_PARAM`, and that condition becomes "is a pointer". `check_place` gives it a type; the authority is in the type.

**Views of C structs (K3c):** a `Record` with `state`, without `print_state`, with another C name in `Type.c` and in `step_text` (`f_`), and `plain = false`.

**`extern fn` (K3d):** `gen_arg` passes states already. Nothing is assumed about fields over any call.

**Units (K4a):** the structs are guarded and can be in several files; `ok_clear_S` is `static` and only in the C that uses it. `MAX_RECORDS` and `MAX_ALL_RECORDS` count both kinds, as L12 has it. The guard of a header has a hash of all states.

**`PATH += e` (L18):** `gen_path_assign` has the parts: `put_steps`, then `load`, the value, `put_narrow`, the store.

## Gate

`make test test-v5 test-v6 test-v7 fuzz` with GCC 16.2.1 and with Clang 23.1.5, each for `ok` and `ok-opt`: all pass. Another 1,920 random programs with states (four more seeds, both emitters, both C compilers): no difference, no warning.
682 programs of the older tables, valid and not: output, messages and status of `check`, `emit` and `header` are those of `9601f06`, for both emitters.
