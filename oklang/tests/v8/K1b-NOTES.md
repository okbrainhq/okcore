# K1b: `F32`, `F64` and float constants

Item L1 and the float constants of L8, for `ok` and `ok-opt`. The guide describes all of it ("Floats"). `src/ok.c` went from 3,463 to 3,977 lines.

## What was added

| Syntax | Meaning |
|---|---|
| `F32`, `F64` | parameters, results, `let`, `var`, record fields, parameters and results of host functions. In C: `float`, `double` |
| `0.5`, `1e-10`, `-2.5e3`, `const FLOOR = 1e-10;` | literals without a type of their own; what they are used with decides, else `F64` |
| `+ - * /`, prefix `-`, `== != < <= > >=` | IEEE 754, never a trap |
| `f32 f64 trunc round_even round_sat f32_bits f32_from_bits` | conversions |
| `abs min max sqrt floor ceil round sin cos tan tanh exp exp2 expm1 log log1p log2 log10 pow copysign is_nan is_finite` | `abs`, `min` and `max` also for `Int` |

**Status codes:** 9 `OK_CONVERT`, "float has no Int value": `trunc` and `round_even`. `f32_from_bits` gives 4 and `abs` of the smallest `Int` gives 1, as L1 says.

**In the C only if the program needs it:** `<float.h>` and the guards (`#error`, and `FP_CONTRACT` for Clang) as soon as something has a float type; `<math.h>` only for functions of the C library, `isnan` and `isfinite`; the helpers `ok_to_int`, `ok_round_even`, `ok_round_sat`, `ok_f32_bits`, `ok_f32_from_bits`, `ok_abs`, `ok_max`, `ok_max32`, `ok_min_f32` and so on. An unused float constant leaves no trace. A header has only the types.

**Literals** are rounded by a long division of whole numbers in `float_text`, straight to 24 or 53 bits, and written like `%a`: `0x1.99999ap-4f`. The compiler itself has no `float` or `double`. 800 digits count; the rest only says whether the value is a little larger, which is enough, because a number in the middle between two `F64` has at most 768.

**C.** Each operation is a statement of its own. The conversions need no library function: `ok_to_int` compares before it casts, and rounding to even adds 2^52, where a `double` has no fraction, and subtracts it again. So a loop with `round_sat` is vectorized by GCC and Clang.

**Ranges.** `round_sat` gives `lo..hi`, `f32_bits` a signed 32-bit number, `max` and `abs` of `Int` what their operands allow. Floats have none. A preflight covers the indexes inside float expressions; it takes only the static ranges from the new functions, as from `wrap_add`.

## Where the text was open, and what I chose

The stricter reading each time, as in K1a. To allow more later is easy.

1. **Form of a literal:** only a small `e`, and no `+` after it. L1 shows `1e-10` and `2.5e3`. No suffix `f`.
2. **`f32` of an `F32`, `f64` of an `F64`** are errors: L1 says "of an `Int` or of the other float type". `f64(0.1)` is allowed, because the literal has no type yet, and L1 speaks of the argument of `f64(…)`.
3. **A float constant** is one literal with or without a `-`: no parentheses, no other constant, no operators.
4. **A constant that is too large or too small for `F64`** is an error where it is declared, one that is so only for `F32` where it is used as one.
5. **`lo` and `hi` of `round_sat`** are what an `Int` constant can be (literals, constants, operators), not a `let` with a known value. `lo > hi` and more than 2^51 are compile errors.
6. **`f32_bits(0.1)`** takes the literal as an `F32`, because that is the type of the parameter. For `trunc`, `round_even`, `round_sat`, `is_nan` and `is_finite` nothing decides, so a literal is `F64`.
7. **A function with one argument** passes an expected type on: in `let x: F32 = sqrt(2.0);` it is `sqrtf(2.0f)`. L1 names "the arguments of a math function that must agree".
8. **`clamp` stays for `Int`,** and constants cannot use `max` or `abs`: L1 and L3 do not list them.
9. **Types of buffer elements** come with K2, those of state fields with K3a.
10. **Command-line program:** none if a parameter or the result of the last function is a float. A function that only uses floats inside has one, and then needs `-lm` if it calls the library.
11. **`F32` as a record of a module that the file does not name:** `F32` is then the built-in type (L24.3), while `F32 { … }` still says which module has the record.
12. **Status 4 in a function without buffers** can only come from `f32_from_bits`. Its text in the C and in the command-line program names both reasons, if the program has that function.

## What C does not promise

Two things are undefined in plain C11 and defined by IEEE 754 (Annex F), on which L1 builds: a division by zero, and `(float)x` for a `double` that is too large. No check of `-fsanitize=undefined` or `-fsanitize=float-cast-overflow` of GCC 16 and Clang 23 reports them. Everything that is a cast from a float to an integer is behind a comparison.

The duties of the build that no file can check are in the guide, "Floats in C": `-ffp-contract=off` for GCC, the default rounding mode, no flush to zero. `floats.py` compiles with fused multiply-add too, if the machine has it: GCC with `-ffp-contract=off`, Clang also without. *Measured:* with `-ffp-contract=fast`, Clang 23.1.5 fuses across statements in spite of the pragma, so A2 has to refuse that option for both compilers.

Clang 23.1.5 reads a literal with an exponent beyond 24000 as 0, for example 0.000…12345e110001 with 110,000 zeros; GCC and `ok` give 1.2345. `floats.py` compares such literals with C in a shorter form.

C compilers compute calls such as `sinf(0.5f)` with literal arguments themselves, and that can give another last bit than the library does when the program runs. The same call in C has the same effect, so the promise of L1 (equal to C on the same platform) holds. The tests of the library use arguments that the compiler does not know.

Nothing in the plan was found to be wrong or impossible.

## Compatibility

- `make test-v7` is strict as before for everything that v0.7 accepts, and for `check-v1` and `emit-v1`. `NEW` in `compare.py` has the float literals, the two types and the names of the new functions; `EXCEPTIONS` has programs on both sides of each line.
- **Errors with other words** (`REWORDED`): the list of the new functions after "unknown function", "; F32 and F64 are types too" after "expected a type", "a field must be Int, Bool, F32 or F64", "a field is a number or a Bool", "a 'var' cannot hold a record".
- **Old negative tests** went to `legacy.py`: 3 of `../run.sh`, whose first one is still there for `check-v1`, 4 of `../records/run.py` and 1 of `../v7/run.py`.
- `../fuzz.py` calls its functions `p0`, `p1` and so on now, because `f32` and `f64` are built-in functions. Programs with functions of those names are still in `compare.py`.

## Tests

`make test` and `make fuzz` run them for both emitters, with the builtin and the portable helpers, with sanitizers (GCC now also with `-fsanitize=float-cast-overflow`), `-O2`, `-O3`, and where possible with fused multiply-add.

- `floats.py` with the tables of `float_cases.py`: programs that are refused, calls with status and result, literals, vectors, the C library, the interface (`floats.c` with `v8floats.ok`), the C text, the flags that must be refused, kernels, random and changed programs.
- `float_model.py` is the reference. It rounds exact fractions, and never a rounded number again. A NaN is only "a NaN" there; a program that would show its bits is left out.
- `kernels.ok` and `kernels.c`: ten loops of audio programs in both languages; every result must have the same bits. `python3 tests/v8/floats.py --kernels` prints only that table.
- `random_floats.py` (records, host functions, modules) and `random_loops.py` (loops with a preflight) have random programs with floats.
- To see that they notice something, I planted 81 faults in the new parts of `ok.c`, one at a time. They found 74 at once, one of them only as a warning of Clang. The other seven were wrong ranges of `f32_bits` and `round_sat`, exponents with many digits, and the pragma. There are tests for them now, and all 81 are found.
- Once, and not in `make test`: `trunc`, `round_even`, `round`, `f32_bits`, `f32_from_bits` and `round_sat` for all 2^32 patterns of an `F32`, against C (`truncf`, `llrintf`, `roundf`, and the formulas of `bm_types.h:260-279` and `pcm_convert.c:74-80`), with GCC and Clang. No difference.

## What K2 can rely on

- **Storage types:** `ty_f32` and `ty_f64` are the types of values. For elements add two `TK_STORED` types with `.value = &ty_f32` or `&ty_f64`; a load is one move and a store needs no check of the value, so `GET` and `PUT` (with `int64_t *r` and a range) do not fit them, and `gen_expr` writes `const int32_t` for an element in a fast copy.
- **Literals:** `check_as(e, type)` checks an expression where a type is expected, and settles its literals. Use it for each new place that expects one: elements, `fill`, `+=`. `check_expr` is the same without an expectation, so an open expression becomes `F64`. `check_open` is only for operands that decide for each other, followed by `adapt`.
- **Constant tables:** `float_text(e, type)` gives the C text of a literal and reports what does not fit; `Const.value` of a float constant is an `E_FLOAT` that still has its digits, so copy it before `settle`.
- **All zero (`fill`):** the C text of `0.0` is `0x0p+0` or `0x0p+0f`; `ival` is 1 for `-0.0`, which is not all zero bits.
- **L11:** `f32` and `f64` of an `Int` are written in `gen_float_call`, `case B_F32`. The operand can be `int32_t` or `int64_t`, and the cast rounds once from both. `preflight_expr` treats these calls like every function from `B_NEW` on: it has to ask for the range of the argument there (`wanted`), and mark the call as proven.
- **Preflight of `max` and `abs`:** none, so `b[max(i - 1, 0)]` stays checked. `H_MAX_RANGE` exists; a case next to the one of `B_MIN` is all that `max` needs.
- **Guards:** `used.floats` is set by `gen_expr`, signatures and records. A new kind of place with a float type that no expression reads has to set it too.
- **Tests:** `caller` in `run.py` takes `F32` and `F64` as arguments and results; buffers of them need a case there. `kernels.ok` reads and writes `F32` as 4 bytes of a `Bytes`; with `F32[]` these two helpers can go.
