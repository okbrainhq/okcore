# OkLang v0.8 / v0.9 and the BreadMix port: proposal v2

For review by Fable (expert) and Astra (language). **No compiler change starts before both approve.** Nothing in either repository was changed to write this. This file replaces v1 and stands on its own.

**How to review.** Every decision has an ID: `L` language, `X` left out of the language, `A` architecture, `B` benchmarks, `G` gates. Section 6 lists them all; approve or reject by ID. IDs keep their v1 numbers. New ones are L21-L24, A14-A19, B8, B9, G0, G1b and G3. L19 is withdrawn. **Marks:** `(v2: F-R1, A-R4)` at the end of a paragraph, row or heading means that this text is new or changed, and which required change of Fable (F) or Astra (A) caused it. `F-S` and `A-S` are suggestions; `owner` is a decision of the project owner. A mark on a heading covers the section below it.

**Sources.** BreadMix commit `ce99fa9`; OkLang v0.7, `oklang/src/ok.c`, 2,861 lines, sha256 `9353800be9de552b63d88e5a06464219d4ea45e1f796baa6d3c603ab12674eb3`; `plan/breadmix-inventory.md` ("the inventory"). "Code lines" exclude comments and blank lines. *Measured* means a scratch run under `/tmp` with GCC 16.2.1 and Clang 23.1.5; everything else is an estimate and says so.

## 0. Summary

- **The goal is stated by function, not as a percentage** (owner decision). The realtime path, the codecs, the parsers and the state machines move to OkLang. The control plane (`app.c`, `commands.c`) is decided at gate G2 from the evidence, and G2 starts from "no". The ALSA and CoreAudio backends, threads, atomics and memory ownership stay in C. (v2: owner)
- **What is missing in the language is small in kind:** floating point, mutable structs that live across calls, bit operators, and a cheap way to call C and be called by it.
- **Two stages.** v0.8 is compute, state, calling C, separate compilation, realtime rules and trap locations. v0.9 is exported C functions and `defer`. Formatted text (`fmt`) is withdrawn; messages keep their format strings in C (A19). (v2: F-R9, F-R15, A-R12)
- **One rule carries memory safety across the C boundary (L23):** what C hands to an OkLang call stays put until that call returns. The compiler checks everything else. (v2: F-R1, A-R4)
- **Honest share.** I now expect **about 34% of `src/` code lines** (10,800 of 32,089; likely 28 to 40%) to move without the control plane, and **about 46%** (likely 38 to 50%) with it. v1 said 58%. For the realtime path alone it is about 72%. Section 5.1 explains the drop. (v2: F-R10, F-S10, owner)
- **Speed looks acceptable but is not proven.** Seven kernels, hand-written in the C that v0.8 would emit, gave the same bits as today's C and took 0.71x to 1.23x its time with GCC and 0.71x to 1.25x with Clang. The resampler with Clang sits at the limit. Gate G0 repeats this with the real compiler before the large language items are built. (v2: F-R15, F-R17)
- **Size.** 13 compiler packages and 49 BreadMix packages, 6 of them only if G2 says yes (section 3.4). (v2: F-R13, F-R14)

## 1. Gap analysis

Counts are pattern matches over the portable `.c` files (`src/` without `src/os/`).

| # | What BreadMix does | Where | v0.7 | Closed by |
|---|---|---|---|---|
| 1 | f32 audio, f64 filter design and control loops; 66 of the 104 portable files use floats | `src/mixer/mixer.c`, `src/fx/*`, `src/resample/*`, `include/breadmix/bm_types.h` | none | L1, L2 |
| 2 | libm: `sin cos tan exp exp2 expm1 log log1p log2 log10 pow sqrt tanh floor ceil round fabs copysign lrint isnan isfinite` | `fx/fxrack.c`, `fx/filter.c`, `resample.c:48-90`, `core/model.c:494` | none | L1 |
| 3 | State across calls, edited in place, with nested fixed arrays: `coef send[8][2]` in `track` in `bm_mixer` | `mixer.c:395-500`, `engine.c:60-125`, `fx_private.h`, `bm_model.h` | records are immutable, flat, `Int`/`Bool` only | L4 |
| 4 | Local arrays: `uint32_t w[80]`, `float h[128]`, `int32_t pk[8]` | `sha1.c:14`, `resample.c:237`, `mixer.c:333` | none | L5 |
| 5 | Bit operators and shifts, about 400 lines | `sha1.c`, `base64.c`, `ws.c:184`, `pcm_convert.c`, `rf64.c:84-160`, live masks in `mixer.c` | lexer error | L3 |
| 6 | Wrapping arithmetic: u32 in SHA-1, hashes and noise; u64 with logical shifts in two hashes | `autolog.c:166`, `export_wav.c:30`, `dummy_audio.c:101-112`, `app.c:1131-1141` | traps | L3 (the second stays in C) |
| 7 | Float bits read as integers | `mixer.c:282`, `fx_private.h:150,164`, `autolog_format.h` | none | L1 |
| 8 | 239 `break;` (many inside `switch`), 147 `continue;` | everywhere | none | L6 |
| 9 | 153 `while` | parsers, `mixer.c:1561` | only with a `Host` | L6, L16 |
| 10 | Calls for their effect only | 863 lines use `bm_json_` | each needs `let NEWNAME =` | L7 |
| 11 | Named constants and tables | `bm_types.h`, `filter.c:59`, `base64.c:4` | functions that return a constant | L8 |
| 12 | Bytes and text: scanning, building JSON and HTTP; 116 lines with `strcmp`, 70 of them against a literal | `src/json/`, `src/server/`, `src/session/` | `Text` has only `==` | L2, L5 |
| 13 | About 430 formatted messages, 249 of them with conversions (`%s`, `%u`, `%.1f`, `%04u`, …) | section 3.3 | none | stay in C: A19 |
| 14 | File-private helpers; about 1,420 functions; `app.c` alone has 258 | everywhere | all exported; 256 per file, 1,024 per program, one C file per program | L9, L12 |
| 15 | C structs shared with tests and C code: `bm_model`, `bm_ctl_msg`, `bm_mix_io` | `include/breadmix/` | generated structs only | L10 |
| 16 | 464 public C declarations with natural signatures; calls into `bm_file_*`, `bm_ctlq_*` | `include/breadmix/`, `bm_platform.h` | a C wrapper by hand for each, both ways | L13, L14 |
| 17 | Locks around logic: 203 lock/unlock lines in `app.c` | `app.c:3850` | a trap returns early and would leave the lock held | L15 |
| 18 | Realtime rules: no lock, allocation or blocking call in the callback | ARCHITECTURE.md §2 rule 3 | no way to state it | A8, L17 |
| 19 | Memory that grows: 15 `realloc` in 10 portable files, none on the audio thread | `json_write.c:65`, `ws.c:111`, `autoindex.c:135-246`, `app.c:826` | none | stays in C, between calls: L23 |
| 20 | Forward calls and recursion | recursion only in JSON (`json_read.c:265,330,482`, depth 32) | none | not needed: X5 |
| 21 | Function pointers: effect vtables, command table, sinks | `bm_insert.h:68`, `commands.c:1558` | none | not needed: X3, A6 |
| 22 | Atomics (11 files), threads, `malloc` (40 files) | `ring.c`, `ctl.c`, `recorder.c`, `playback.c` | none | stay in C: X4, X6 |

**What a trap means in the audio callback.** A trap returns early, with state and output partly written. In C the same bug is undefined behaviour. In OkLang every access stays checked, so running again on that state is *memory safe*, but nothing says that the state still makes sense. The callback therefore turns a trap into silence, a counter and a visible fault that latches; it never goes on as if nothing had happened, and never crashes (A8). (v2: F-R11, A-R4)

## 2. Language changes

### 2.0 Ground rules

- **Compatibility.** Every v0.2-v0.7 program stays valid and gives the same C text and header, from `ok` and from `ok-opt`. L24 says how names are resolved; L12 tests it.
- **Trap rule unchanged.** An operation traps, or it is defined for every input. Nothing is silently undefined, provided C keeps the duties of L23.
- **Numbers in computation.** `Int` stays the only integer type in expressions. Narrow types exist only where values are stored or passed to C.
- **Status codes added:** 9 `OK_CONVERT` (float has no `Int` value), 10 `OK_SHIFT` (shift count not 0..63), 11 `OK_LIMIT` (L16), 12 `OK_NULL` (C passed `NULL` for a state or a non-empty buffer of an exported function). Status 8 keeps its meaning, "the C side did not do what it promised", and now also covers a NULL `Text` result and a null handle where one is needed. (v2: F-R6, A-R10)

What it looks like, from `mixer.c:150-215`:

```ok
const COEF_FLOOR = 1e-10;
state Coef { target: F32, start: F32, step: F32, pos: I32, len: I32 }

inline rt fn coef_now(c: Coef) -> F32 {
    return if c.pos >= c.len then c.target else c.start + c.step * f32(c.pos);
}

rt fn coef_set(c: mut Coef, target: F32, frames: Int) -> Bool {
    if target == c.target { return c.pos < c.len; }
    let was = coef_now(c);
    let now = if was < COEF_FLOOR then 0.0 else was;
    c.target = target;
    c.pos = 0;
    c.len = 0;
    if now == target or frames <= 0 { return false; }
    c.start = now;
    c.step = (target - now) / f32(frames);
    c.len = frames;
    return true;
}

private rt fn add_ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) {
    for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); }
}
```

#### L22. Evaluation order and snapshots — must-have, new (v2: A-R6)

One model for every expression that uses a new construct. Expressions made only of v0.7 constructs keep their v0.7 lowering; there the two models cannot be told apart, because no v0.7 expression can change a scalar that another part of it reads.

1. **A scalar is read when evaluation reaches it, and the value is kept.** In `s.x + bump(s)` the left operand is the old `x`. The same holds for arguments, loop bounds and record fields.
2. **A place is resolved once.** For a read, a `ref` or an argument: its index expressions and slice ends are evaluated left to right, once each. Then every link of the path is checked from the root outwards, and no pointer is formed before the check that allows it. All of this happens before the next argument is looked at.
3. **`PATH = e;`** evaluates the target's index expressions, then `e`, then resolves and checks the target from the root outwards, then checks that the value fits, then stores. This is the v0.7 order for buffers.
4. **`PATH += e;`** (L18) resolves and checks the place once, reads the old value, then evaluates `e`, then does the checked operation, the fit check and the store to the same place.
5. **Nothing is read or addressed early,** also not on a path that is about to fail.
6. **Lengths** are element counts, 0 or more. An empty view may have a NULL pointer; then no arithmetic is done on the pointer and it is not given to a library function. `[a][b]` arrays are never flattened: a view stays inside its own row.

#### L23. What C owes a running call — must-have, new; replaces L4.7 (v2: F-R1, A-R4)

This is the one rule that makes views safe. OkLang itself cannot free, move or resize memory, so only C can break a view.

> **What C hands to an OkLang call stays put until that call returns.**

In detail:

1. **"Hands"** covers everything the call can reach: states passed as parameters, all states and arrays inside them, the memory behind their buffer fields, the pointers and lengths in those fields, buffers, texts, handles, and a handle that an `extern fn` returns to the running call.
2. **"Stays put"** means: until the OkLang function that C called has returned, no C code frees, moves, shrinks, unmaps or retargets any of it, or changes a length that describes it. It does not matter how the C code got there: through a state argument, a `Host`, a handle, a pointer it kept, another thread, or a second call into OkLang. It also holds after a trap and during cleanup. If C calls OkLang again from inside a call, the inner call has the same promise for what *it* was handed, until it returns; what the outer call was handed stays put all the time. Nothing can outlive the inner call, because OkLang has no global variables and cannot store or return a view.
3. **Contents may change.** C may write elements and fields that the call was given as `mut`. OkLang sees such writes in program order. What C writes must be valid for the declared type (a `Bool` is 0 or 1), also when the C function fails; and behind every buffer there are as many aligned elements as its length says.
4. **C keeps nothing.** A pointer that OkLang passed to C is not used after that C function returns.
5. **Memory that OkLang has no view of is C's own business.** The JSON writer grows its buffer behind the handle `bm_json_out` while OkLang builds a message; that is fine, because no OkLang code can see that buffer.
6. **Threads.** While a call runs, no other thread writes memory that the call can reach. Fields shared between threads are atomics and are reached through C accessors only. (v2: F-S5)
7. **C passes no writable alias** of a pointer or length field, a constant table, a `Text`, hidden control fields, or `ok_out`. Ordinary data may alias (L4.8).

*So growing happens in C, between calls.* Where C grows memory in the middle of the work today, the work is cut into two calls. I looked at all 15 `realloc` sites: none runs on the audio thread, and three modules need such a cut (`ws.c:111`, `autoindex.c:135-246`, `take_edits.c:206`).

*The counterexamples of both reviews:*

| Case | Answer |
|---|---|
| `fn f(a: mut Mixer, b: mut Mixer) { g(a.mem[0..n], b); }`, where `g` calls the C function `reserve(b)`, and `a` and `b` are the same mixer | Legal OkLang, and safe: `reserve` may not move the memory while `f` runs. Such a function must not be bound; A15 refuses it by name |
| `work(a.items[i], b)`, equal dynamic indexes, two owners that share storage | The same answer. No comparison of paths or types is involved |
| C reaches the object through a `Host`, a handle or a re-entrant call | Covered by point 2 |
| Pointer and length read last, but the callee is already running | Reading order is not the safety argument any more |

- **Checked by the compiler:** nothing in this rule, exactly as v0.7 trusts the lengths C passes. v1's comparison of paths is gone. Fable's R1 (a rule by type, plus a duty of C for the routes the compiler cannot see) is sound too. But once C promises never to move the memory during the call, by any route, the type part refuses only programs that are safe, such as `chain_run(m, m.bsum[k], …)` (`mixer.c:1440`). So v2 keeps the one promise and drops the type rule.
- **Second line of defence:** the pointer and length of a buffer field are read from the state at every access and at every call that passes it, and are never kept across a statement. So if C breaks the rule, the window is as small as it can be, and AddressSanitizer sees the access. (v2: F-R1)
- **Checked by the build:** A15.

#### L24. Names and compatibility — must-have, new (v2: A-R1)

1. **Reserved words stay those of v0.7.** All new words (`state const extern export private inline rt include mut ref drop defer break continue handle nullable …`) are recognised by position only. The operator precedences and the rule for a file with one function stay as they are.
2. **A name that a program declares wins over a new built-in.** New type names (`F32`, `U8`, …) are looked up after the visible records of the user; new built-in functions after the visible functions of the user. This happens before the number of arguments or the types are looked at. If the user's function does not fit the call, that is an error; there is no second try with the built-in. The seven built-ins of v0.7 keep their v0.7 rules.
3. **Only visible declarations count.** A function `max` in a module that the file does not `use`, or further down in the file, changes nothing: `max(…)` is then the built-in. (v2: F-S9)
4. **By position:** `mut` is a modifier only before a type. `ref`, `drop` and `defer` need their full form (`ref NAME =`, `drop NAME(`, `defer NAME(`). `break` and `continue` need the `;`. If the token after a name continues an assignment or a path (`=`, `[`, `.`), it is that, whatever the name is.
5. **A call statement** is `NAME ( … ) ;`. The parser finds the matching `)` first. If `;` follows, it is a call; otherwise the old reading applies, so `while (a) and b {` stays a loop.
6. **Modifiers** have one order: `[private | inline | export | extern] [rt] fn`.
7. **Constants** follow the visibility rules of functions (declared above, or in a module that the file itself names), are unique among visible values, and cannot be hidden by a parameter or variable.
8. **Everything new in the C text appears only if the program uses it:** includes, guards, status names, helpers, `#error` lines. "Uses" means the construct, not the spelling of a word. A program whose last function has a new kind of parameter or no result gets no command-line `main`; all others keep the v0.7 choice.
9. **Unchanged readings:** `0..n` is a range, because a decimal point needs a digit on both sides; `-9223372036854775808` stays a valid literal; `NAME {` is looked ahead as today to tell a record literal from a block. A name is looked up by position: type, call, value or record literal; records and functions keep their separate name spaces.
10. `check-v1` and `emit-v1` do not change.

Tests include a file that uses `F32`, `mut`, `state`, `while`, `max` and `break` as ordinary names; v0.7 accepts it today (Astra checked this).

### 2.1 v0.8: compute, state and calls into C

#### L1. `F32` and `F64` — must-have (v2: F-R7, A-R2)

- **Why.** Gaps 1, 2, 7. Tests compare bits (`test_mixer`, `test_automation_replay`), so `F32` arithmetic must be real single precision.
- **Types.** `F32` and `F64` can be parameters, results, `let`, `var`, record fields, buffer elements, state fields and constants. No `%`. No conversion happens by itself; `-Wdouble-promotion -Wfloat-conversion` over the portable code finds one site that relies on one (Fable measured this).
- **Literals.** `0.5`, `1e-10`, `2.5e3`, with digits on both sides of a point, optionally with `-`; `-0.0` keeps its sign.
  - A literal, or a constant defined by one, is *flexible* until something fixes its type. In an arithmetic operation, a comparison, the arguments of a math function that must agree, and the two arms of `if … then … else`, flexible operands take the type of the fixed ones, on either side: `0.5 * x`, `x * 0.5`, `if p then 0.0 else x`.
  - If all operands are flexible, the expected type decides: an annotation, parameter, result, stored element or field, or table. If there is none, it is `F64`. After `let` or `var` the type is fixed.
  - A comparison gives `Bool`, and that says nothing about its operands. The argument of `f32(…)` or `f64(…)` does not take its type from the result. An `F32` with an `F64` is an error, and an `Int` never adapts: write `x * 2.0`.
  - The text of the literal is rounded **directly** to binary32 or binary64, to nearest, ties to even, by integer arithmetic in the compiler: not through `double`, not dependent on the locale or on the precision of the machine that compiles. So `0.1` used as `F32` is C's `0.1f`, and `f32(0.1)` is C's `(float)0.1`; the two can differ in the last bit, and BreadMix uses both forms. Results below the normal range round to subnormals. A literal too large for the type, or a non-zero one that would become 0, is a compile error. The C shows the value as a hexadecimal float.
- **Arithmetic.** IEEE 754 binary32 and binary64, round to nearest, ties to even, with gradual underflow. It never traps: `0.0 / 0.0` is NaN; a non-zero finite value divided by zero is an infinity with the sign of both; an `F64` too large for `F32` becomes an infinity. NaN compares unequal to everything and is not ordered. *Which* NaN an operation returns is not specified.
- **What the C compiler must provide.** Plain C11 does not promise this. A file that uses floats stops with `#error` if `FLT_RADIX`, `FLT_MANT_DIG`, `DBL_MANT_DIG` or `FLT_EVAL_METHOD` is wrong, or if `__FAST_MATH__`, `__FINITE_MATH_ONLY__`, `__ASSOCIATIVE_MATH__`, `__RECIPROCAL_MATH__`, `__NO_SIGNED_ZEROS__` or `__ROUNDING_MATH__` is on. *Measured:* GCC defines all of these for the single flags; Clang defines only the first two, and neither compiler tells a file about `-ffp-contract`. So these remain duties of the build, and A2 checks them: no contraction, no reassociation, default rounding mode, no flush-to-zero, no trapping exceptions. The contraction pragma is written inside `#ifdef __clang__`, because GCC warns about it; for GCC nothing in the file can check contraction.
- **Conversions.**

| Call | Result |
|---|---|
| `f32(x)`, `f64(x)` | nearest value of an `Int` or of the other float type; `f64` of an `F32` is exact |
| `trunc(x)`, `round_even(x)` | `Int`. The rounded float `r` is computed first; if `-2^63 <= r < 2^63` it is converted, otherwise (also NaN) trap 9. The upper test is strict, because `(double)INT64_MAX` is 2^63 |
| `round_sat(x, lo, hi)` | `Int`, never traps. NaN and `x <= lo` give `lo`; `x >= hi` gives `hi`; the rest is rounded to nearest, ties to even. `lo <= hi` are constants within ±2^51, and the comparison is done in `F64`, where they are exact. The clamp comes before the cast |
| `f32_bits(x)` | the pattern of an `F32` as a signed 32-bit `Int` |
| `f32_from_bits(i)` | the `F32` with this pattern, for `-2^31 <= i < 2^32`, so both `f32_bits` and a `U32` field can be its source; otherwise trap 4 |

  `round_sat` equals `bm_float_to_s24`, `_s16` (`bm_types.h:260-279`) and `float_to_s32` (`pcm_convert.c:74-80`). The two bit functions copy the representation. All patterns, signalling NaNs included, survive loads, stores and these two functions on the supported targets (x86-64 with SSE2, AArch64).
- **Built-ins** on `F32` and `F64`: `abs min max sqrt floor ceil round sin cos tan exp exp2 expm1 log log1p log2 log10 pow tanh copysign is_finite is_nan`. `round` is C's `roundf`/`round`: half away from zero, result a float (`model.c:494`). `abs`, `min` and `max` also take `Int`; `abs` of the smallest `Int` traps 1.
- **`min(a, b)` is `b < a ? b : a`, and `max(a, b)` is `b > a ? b : a`.** On a tie, also of `0.0` and `-0.0`, and when one operand is NaN, the result is the first operand. So NaN in `b` gives `a`, and NaN in `a` gives NaN. The guide says: *put the value that can be NaN second.* That is one instruction, while C's `fminf` is a library call.
  - The C code has 13 `fmin`/`fmax` calls on 10 lines: `contour.c:34,61`, `contour_spectrum.h:44,46,47,98,102`, `fxrack.c:195,200,207`. Written with the constant or lower bound first, all 13 give what `fmin`/`fmax` give, for NaN too. Three need their operands swapped for that: `contour.c:34` (`min(0.45, x)`), `contour_spectrum.h:44`, `fxrack.c:200`. None can meet zeros of both signs in a way that reaches the output.
- **Library functions** are the C library's: `F32` calls `sinf`, `F64` calls `sin`, with the results and domain behaviour of that platform. Equal results are promised only against C on the same platform.
- **C.** `float` and `double`, one operation per C statement. No command-line `main` for functions with float parameters or results.
- **ok-opt.** No float ranges. `round_sat` gives `lo..hi`; `f32_bits` fits 32 bits, so the meter loops stay in `int32_t`.
- **Tests.** Direct rounding against exact rational arithmetic in Python (`fractions`), not `struct` after a `double`; halfway cases, subnormals, both zeros, NaN patterns, ±2^63 and its neighbours. `+ - * / sqrt` and conversions against the model; library functions against a C program that calls the same function.

#### L2. Typed buffers, `mut`, slices, bytes of text — must-have (v2: F-R3, A-R5)

- **Why.** Audio buffers; BreadMix passes `const` inputs everywhere; v0.7 cannot pass part of a buffer.
- **Syntax.** Parameter types `T[]` (read-only) and `mut T[]`. `T` is `U8 I8 U16 I16 U32 I32 U64 I64 F32 F64` or a state (L4). `Bytes` is `mut U8[]` and `Samples` is `mut I16[]`: the old spellings keep their signatures and messages, and a read-only view never satisfies them. New code uses the explicit forms; `ok unit --report` lists `Bytes` and `Samples` parameters that are never stored to; `ok check` itself prints what it prints today. (v2: F-S9)
- **Elements.** Integer elements read as `Int`; a store that does not fit traps 4. `U64` holds the 64 bits of the `Int`: a value of 2^63 or more reads as that value minus 2^64, and a store never traps. `BM_FRAME_NOW` (all ones) therefore reads as -1. `<`, `/`, `>>` and `f64()` treat such a value as negative; the guide says so, and BreadMix tests for `BM_FRAME_NOW` before it orders frames (`mixer.c:1205`, `engine.c:604,856`). This holds everywhere, also for arguments and results of C functions. No other type reinterprets, and lengths never do. (v2: A-R3)
- **Slices.** `b[from..to]` is allowed only as an argument for a buffer parameter. It traps 3 unless `0 <= from <= to <= len(b)`, tested before any pointer arithmetic. It is a view, not a copy.
- **A read-only buffer** cannot be stored to or passed as `mut`.
- **Text to bytes.** `bytes(t)` passes a `Text` as `U8[]` without its final 0.
- **Bytes to text: not possible.** v1's `text(b)` is removed in every position, because the callee, or a later argument, could overwrite the final 0 while somebody still reads the text. Two built-ins replace it. Both read only inside the view and trap 3 if it holds no 0:
  - `text_len(b)`: the number of elements before the first 0.
  - `text_is(b, t)`: whether the elements before the first 0 are exactly the bytes of the `Text` `t`. Both operands are evaluated first, then compared by length. `strcmp` is never used on a buffer.
  - *Can the port live with this?* Yes. 70 of the 116 lines with `strcmp` in portable code compare with a literal: that is `text_is`. Two buffers are compared by a six-line OkLang function in the shared module. Paths that are built and then opened stay in C together with the open call (A19). Strings that C passes in are `Text` parameters already.
- **A `Text` is immutable and ends with 0 for as long as anyone can hold it,** the C caller of a function that returns one included. A literal always is. A `Text` parameter is, because C promises it (L23). A `Text` result of an `extern fn` must be memory that never changes and is never freed (`bm_strerror`); NULL traps 8. Anything else, such as `bm_json_str` (20 calls outside `src/json`), is reached by an adapter that compares or copies into a buffer.
- **C.** `const float *ok_v_x, int64_t ok_n_x`; without `const` for `mut`.
- **Vectorisation.** The preflight of v0.7, with the limits given in L4.

#### L3. Bit operators — must-have (v2: A-R3)

- **Syntax.** `& | ^ << >>` and prefix `~` on `Int`; hexadecimal literals up to the largest `Int`; built-ins `wrap_add(a, b)` and `wrap_mul(a, b)`.
- **Precedence.** One level for the five binary operators, between comparison and `+`, left to right. Two *different* bit operators next to each other, or a bit and an arithmetic operator, need parentheses; otherwise it is a compile error. `a | b | c` is fine. The parser records parentheses for this check. `~` binds like the prefix `-`.
- **Semantics**, on 64-bit two's complement:
  - A shift count outside 0..63 traps 10, tested first.
  - `a << n` is `a * 2^n`, and traps 1 if that does not fit, also for negative `a` and for `n = 63`.
  - `a >> n` is `a / 2^n` rounded down, so it keeps the sign.
  - `wrap_add` and `wrap_mul` are modulo 2^64.
  - The emitted C uses unsigned operations and a defined mapping back. It never shifts a negative number or into the sign bit, and never relies on an out-of-range cast.
- **Constants** use the same rules when compiling. A constant that would trap is a compile error. An ordinary expression that would trap still traps at run time.
- **Idioms, in the guide and in a shared module `bits.ok`:**
  - 32-bit rotate, for `0 <= v <= 0xFFFFFFFF` and `0 <= n < 32`: `((v << n) | (v >> (32 - n))) & 0xFFFFFFFF`.
  - 32-bit product: `wrap_mul(a, b) & 0xFFFFFFFF`, because `0xFFFFFFFF * 0x9E3779B1` does not fit an `Int` (`autolog.c:166-169`). (v2: F-S2)
  - 64-bit value from two halves with bit 63 set: `wrap_mul(hi, 0x100000000) | lo` (`autolog_format.h:35-37`).
  - Logical shift: `if n == 0 then a else (a >> n) & (0x7FFFFFFFFFFFFFFF >> (n - 1))`, an `inline fn lsr`.
  - v1 said that u64 hashes need only `wrap_mul`. That was wrong: both also need logical shifts and constants above the largest `Int`. `make_uuid` (`app.c:1131`) mixes an address and stays in C.
- **Ranges.** `x & c` with a constant `c >= 0` is `0..c`; a table lookup still needs `c < len(table)`, so `alphabet[v & 63]` on 64 entries needs no check. `|` and `^` of non-negative operands are bounded by the smallest all-ones value that covers both upper bounds. Everything else is unknown.

#### L4. `state`: mutable structs — must-have (v2: F-R1, F-R2, F-R4, A-R4, A-R6, A-R7)

The central change. Gap 3.

```ok
state Track {
    channels: U8, moving: Bool,
    send_gain: F32[8],
    dir: Coef[2],
    send: Coef[8][2]
}
state Mixer {
    cfg: bm_mixer_config,                        // an extern state (L10)
    trk: Track[64],
    mem: mut F32[] len mem_len, mem_len: I64,
    bsum: mut F32[8][2][] len cfg.block_frames   // 16 pointers, one length
}
```

1. **Fields.** Storage types of L2, `Bool`, `F32`, `F64`, states and extern states declared above, fixed arrays of these with up to 3 dimensions, handles (L13), and *buffer fields*. Dimensions are positive constants; sizes are computed with overflow checks; a state cannot contain itself; a path has at most 16 steps. A `Text` cannot be a field. An extern state may be a field or an array element: `struct bm_mixer` embeds `bm_mixer_config`, `bm_insert_pool` and `bm_ctl_msg pend[]` (`mixer.c:432-456`). (v2: F-R4)
2. **Buffer fields** `name: [mut] T[] len L` are a C pointer whose length is `L`: a constant, a field of the same state, or a field of a state inside it (`len cfg.block_frames`). Several buffer fields may share one `L`. (v2: F-R4, A-R7)
   - Only C sets the pointer and `L`. **`L` is protected:** in every state that uses it, the field `L` and each state on the way to it can only be read. They cannot be assigned, passed as `mut`, cleared, copied over or named by a writable `ref`.
   - The length in use is 0 if the pointer is NULL or `L` is negative, else `L`. `is_null(place)` works on a buffer field. This is needed: `bm_mix_io.track_in[slot][ch]` is NULL while `nframes > 0` (`bm_mixer.h:107-112`).
3. **Parameters.** `m: mut Mixer` or `c: Coef` (read-only). Passed by reference. A state cannot be returned or put in a record.
4. **What can be written.** Below a `mut` root, all fields except protected ones. Below a read-only root nothing, with one exception: **a buffer field declared `mut T[]` allows stores to its elements even below a read-only root.** It never allows a store to the pointer or the length, and an unmarked buffer field never becomes writable. The exception is what the C says today: `bm_mixer_rt_process(bm_mixer *m, const bm_mix_io *io)` writes through `io->out_left`. (v2: F-R4, A-R4)
5. **Paths.** `m.trk[i].send[k][0].target` can be read and, where allowed, assigned. Any state, array or buffer on a path can be an argument.
6. **`ref t = m.trk[i];`** names a state inside a state for the rest of the block. The path is checked once. It goes through fields and fixed arrays only, never through a buffer field. It cannot be bound again, returned or stored, and it is writable only if the place it names is. (v2: A-R4)
7. **No dangling view:** L23. v1's rule about paths is removed. (v2: F-R1, A-R4)
8. **Aliasing.** Two parameters may name the same place, and slices of one element type may overlap; reads and writes happen in program order. Views of one memory with different element types are not allowed (a duty of C). The v0.7 guide tells C callers not to pass overlapping buffers; that sentence is replaced by this rule. Emitted C uses no `restrict` for states.
9. **Plain states.** A state is *plain* if it is declared with `state`, and all it contains is numbers, `Bool`, fixed arrays and plain states. Extern states, handles and buffer fields make it, and everything around it, not plain. **Only plain states** can be copied (`dst = src;`, same type, a state onto itself is fine), cleared (`clear(place);`) or declared as local variables. Both places are resolved and checked before the first byte is copied. On a `mut` parameter, `dst = src;` copies the content; it does not make the name refer to something else. `clear` writes a typed zero to every field, never `memset` over padding or hidden fields. For everything else C has a helper. (v2: F-R4, A-R7)

- **Traps.** Index 3; value that does not fit 4; order as in L22.
- **C.** `typedef struct ok_st_Coef { float f_target; … } ok_st_Coef;`, guarded like records, with `_Static_assert`s on sizes and offsets where C code shares the struct. A path is a plain C member access. Long paths are cut into checked temporaries, never truncated: today's operand buffer holds 160 bytes, sized for one field. (v2: A-R13)
- **Ranges.** A field has the range of its storage type. An index into a *fixed* array is compared with a constant, so `for i in 0..64 { … m.trk[i] … }` needs no check.
- **Preflight.** Inside a loop, a state field has only the range of its storage type, and an index into a buffer field stays checked on every pass. A fast copy of a loop is proved only from values that nothing can change while it runs: loop indexes, numeric parameters, `let` values, constants, and the lengths of buffer *parameters*, which are values of the function itself. Stores through aliases, `ref`, a call of any function (since L13 every function may reach C), `break`, `continue` and skipped expressions therefore cannot make a proof wrong, and never cause an early read. If a proof is not possible, the checked copy runs, with the same writes, order and status. (v2: F-R2, A-R6)
  *The idiom:* copy fields to `let` before the loop, and pass buffer fields to a function as arguments; there they are ordinary buffers with fast loops. The mixer already has this shape: `path_add(m->msum[s], m->tout[s], &t->to_mst, n)`.
- **Tests.** Random nested states against a Python model of all memory; aliases, equal dynamic indexes, `s.x + bump(s)`, protected lengths by every route, refused copies and clears; C layout against a hand-written struct; sanitizers.

#### L5. Local variables and arrays — must-have (v2: A-R7)

- `var` holds `Int`, `Bool`, `Text`, `F32` or `F64`.
- `var w: U32[80];` and `var d: DirectOuts;` declare a local array or a plain state, set to zero each time the statement runs. They follow L4 and can be passed on.
- At most 64 KiB of *new* local arrays and states per function; more is a compile error. Old programs are not limited: a v0.7 function with 132 record copies passes today and must keep passing.
- This is a limit in the source, not a proof about the stack: temporaries, call chains and C in between add up. A14 measures the real use of realtime entry points. Large state stays allocated by C (`app.c:1466`). There is no hidden move to the heap.
- **Declare an array before the loop, not in it.** `resample.c:237` declares `float h[128]` per output frame. With zeroing on every pass that shape takes 1.13 to 1.27 times the C; declared once before the loop, 0.89 to 1.08. The guide says so and `ok unit --report` lists arrays declared inside loops. (v2: F-S3)

#### L6. `break` and `continue` — must-have

- For the innermost loop. A statement after one of them in the same block is "unreachable", as after `return`: neither falls through. A loop may still run zero times, so the rule about a final `return` does not change.
- Every `for` still ends. A preflight must prove all passes, also those a `break` would skip; if it cannot, the checked copy runs.
- A `while` without a `Host` can be written as `for pass in 0..limit { if not cond { break; } … }`. That form ends silently when the limit is used up; L16 reports it.

#### L7. Functions without a result, call statements — must-have

- `fn reset(c: mut Coef) { … }` has no `->`. `return;` is allowed; the end of the body returns.
- `reset(c);` is a statement (L24.5). Calling a function *with* a result that way is an error; `drop f(x);` throws the result away on purpose. (`let _ = …` cannot be used: `_` is an ordinary name in v0.7.)
- C: `ok_fn_reset(ok_st_Coef *ok_p_c)` without `ok_out`. `host fn` may omit the result too.

#### L8. Constants — must-have (v2: A-R1, A-R2, A-R3, A-R7)

- `const LANES = 8;`, `const COEF_FLOOR = 1e-10;`, `const NAME = "x";` at file level. `Int` constants may use operators, `wrap_add` and `wrap_mul` on constants, with the checks of L3. A float constant is one literal, optionally negated, and stays flexible (L1).
- `const Q48: F32[4] = [0.50979558, 0.60134489, 0.89997622, 2.56291545];`: a table with a storage type and up to 4,096 elements, used like a read-only buffer. Every element is checked to fit when compiling.
- `Int` constants can be array dimensions. C: values inline, tables `static const`.

#### L9. Units, private and inline functions — must-have (v2: F-R8, A-R9)

- **Problem.** `ok emit` writes the whole program into one C file. Two BreadMix modules that share a helper would define it twice, and three test programs need one object per module.
- **`ok unit [-I DIR]… FILE.ok`** emits the functions of `FILE.ok`, plus what they need of others: prototypes, layouts, constants, assertions, and the bodies of `inline` functions, also of those that inline functions call. It never emits `main`.
- **`private fn`** is `static` in C, invisible to other files, and absent from `ok header`. Its C name contains the length and name of its module (`ok_p5_mixer_ramp`), so the same name in two modules never clashes, not even in one file from `ok emit`.
- **`inline fn`** is copied as `static inline` into every unit that uses it and has no external symbol. An inline function that other files can see may call only built-ins, public functions and other inline functions; using a private function or private constant in it is a compile error. (v2: A-R9)
- **One resolver** serves `check`, `deps`, `unit`, `header`, `emit` and `graph`, with the same `-I` list. The directory of the given file is searched like the others, and a module name found in two directories is an error. The v0.7 rules stay: regular files, no links, only what a file names itself is visible, no cycles.
- **`ok header FILE.ok`** works per unit: struct definitions (also those of `state … as`), prototypes, and guards. A guard carries a fingerprint of the full shape: field names, types, dimensions, qualifiers. Two headers that disagree stop the C compiler.
- **`ok deps`** prints all `.ok` files a unit depends on, also indirectly. C headers come from the C compiler's own dependency files.
- **`ok graph [-I DIR]… FILE.ok…`** gets all units of a program and refuses: two files for one module name; two definitions of a public function or of one exported C name; more than one declaration of a C type, C function or C handle in the program (each lives in one shared module); two modules with the same number in trap codes (L20). It prints the table from numbers to module names. `make lint` runs it. (v2: F-R5, A-R9)
- **What must hold for a linked program:** one file per module name, the same declarations and the same build flags in every unit, one object that defines each public function. `ok graph` checks the first two parts, one rule in the Makefile the flags, the linker the last. (v2: A-R9)
- **Ranges do not cross units.** `ok-opt` uses the range of a function's result only inside the unit that defines the function, and for `inline fn`. A call into another unit can give any value of the declared result type, whatever the other source says. Otherwise an object that was not rebuilt, or a function that a test replaces when linking, could make an unchecked store wrong. `ok emit` of a whole program keeps the v0.7 behaviour. (v2: F-R8, A-R9)
- **`ok unit --report`** lists, per `rt fn`, loops without a fast copy, checks that remain, arrays declared in loops, `Bytes` and `Samples` that are only read, and the size of new locals along the deepest chain of OkLang calls. (v2: F-S4)
- **Tests.** Several units compiled and linked: equal private names, chains of inline functions, missing and ambiguous modules, headers that disagree, replaced functions.

#### L10. Views of C declarations — must-have (v2: F-R5, A-R8)

```ok
include "breadmix/bm_ctl.h";
extern const BM_MAX_TRACKS = 64;
extern const BM_FRAME_NOW = -1;
extern state bm_ctl_msg {
    frame: U64, type: U16, strip: U16, strip_kind: U8, param: U8, index: U8, aux: U32
}
extern rt fn bm_ok_msg_value(m: bm_ctl_msg) -> U32;     // C accessor of the union
```

- **`include`** puts an `#include` into the emitted C and header. The path is relative, made of non-empty parts of letters, digits, `_`, `-` and `.`, separated by `/`; no part starts with `.`; nothing else is accepted, so it cannot carry other C.
- **`extern state NAME`** describes `struct NAME`, which C defines: any subset of its *direct* members, in any order, under their C names. **v1's `at` paths are removed.** A struct inside a struct gets its own view. So a union member has no type that fits it and cannot be named; `bm_ctl_msg.value` and `.data` (`bm_ctl.h:262-271`) are read by C accessors. A value that is a float or an integer travels as one `U32`, and OkLang uses `f32_from_bits`. Members of nested structs without a name (`extra_inserts` in `bm_model.h:216`, `in_map` in `bm_audio_backend.h:115`) also need an accessor.
- **Checks in the C, all as `_Static_assert`:**
  - *Exact type, by address:* `_Generic(&((struct T *)0)->field, FIELD_TYPE *: 1, default: 0)`, with every array dimension (`float (*)[8]`). By value, C drops `_Atomic`, `const`, `volatile` and array sizes; by address it rejects `_Atomic`, `volatile` and bit-fields. A `const` member matches only `const T *` and is then read-only in the view. A read-only buffer field accepts `T **` and `const T **`.
  - *No overlap:* for every pair of fields in a view, `offsetof` and `sizeof` show that they are apart. That also catches members of a union without a name. *Measured:* both compilers accept this for `bm_ctl_msg` and reject a pair of union members.
  - *Alignment:* the offset of each field is a multiple of the alignment of its type, which rejects packed structs. Arrays without a size do not match any view type.
- **What the checks cannot see is a duty of C:** that the fields are initialised, that enough memory lies behind a buffer field, and that hidden control fields are not reachable another way. Two C types with the same representation look the same to C, for example an enum and its integer type; so each target has to compile the checks (A18).
- **Storage types that exist only at this boundary:** `Size` is `size_t`: 0 up to the smaller of `SIZE_MAX` and the largest `Int`, anything else traps 4, reading or writing; it is never reinterpreted like `U64`. `Char` is `char`, read and written as 0..255 through `unsigned char`. `Void[]` is a `void *` to plain bytes, counted in bytes. `Char[]` and `Void[]` can be passed as `U8[]`, with the same `mut`. No view gives byte access to a pointer, a length or a typed state. Enums are viewed as `U32` or `I32`; the assertion decides whether that is their type on this target. *Measured:* `bm_param` is `U32` with GCC, with Clang, and with Clang for macOS.
- **`extern const NAME = V;`** asserts `(int64_t)(NAME) == V`; without the cast GCC warns for `BM_FRAME_NOW` (`UINT64_MAX`). OkLang uses the value `V`.
- **`state Mixer as bm_mixer { … }`** makes the emitted struct the definition of the incomplete C type `struct bm_mixer`, with the field names as written. There is one such definition; it is not a cast over another layout.
- **One view per C type in a program:** `ok graph` (L9).
- **Tests:** wrong width, wrong dimension, `const`, `_Atomic`, `volatile`, bit-field, union members, `size_t` as `U64`, forged includes.

#### L11. Preflight for conversions — must-have (v2: A-R6)

- `f32(k + i)` with a 64-bit operand cannot use SSE2 or AVX2 vector conversion. *Measured* for v1: a ramp loop took 3.0x (GCC) and 3.9x (Clang) the time of the C.
- The preflight already computes the range of `k + i` at run time. For an operand of `f32()` or `f64()` it now also requires that both ends of the *converted value* fit in signed 32 bits; then the fast copy converts from `int32_t`. An operation inside the operand may be done in 32 bits only if both its operands and its result are each proved to fit; then it is exact. Otherwise it stays in 64 bits and only its result is narrowed.
- *Measured:* with the addition in 32 bits, 1.16x (GCC) and 1.00x (Clang); with only the result narrowed, 1.17x and 1.58x. So the second test matters.
- The proof uses only the values that L4 allows. If it fails, the checked copy runs, with the same writes, order and status. Only loops with these conversions are affected, so older C text does not change.
- **Tests:** checked copy against fast copy at both ends of 32 bits, ±1.

#### L12. Limits and compatibility tests — must-have (v2: F-R13, A-R13)

- **Limits.** Per program: 256 files (was 64), 4,096 functions (1,024), 2,048 records and states. Per file: 512 functions (256). Compiler tables grow in blocks whose addresses never change, because the syntax tree points into them. Nesting, sizes and total growth stay bounded. Each limit is tested at the limit and one above.
- **The v0.7 source is kept as a file,** `tests/v8/ok-v7.c`, checked by the sha256 above. `make test-v7` builds it and compares `check`, `header`, `emit`, `check-v1` and `emit-v1`, from `ok` and `ok-opt`, byte for byte, for every program in the repository and for random ones, including name collisions, module graphs and large locals.
- **The older comparisons go through this file.** Today `Makefile:14-39` and `tests/v7/run.py:399-419` patch the *live* `src/ok.c` and check the hash of the result; both would break at the first change. `test-v6` and `test-v5` patch the stored copy instead.
- **Old negative tests** whose subject becomes valid (`break`, `|`, `0.5`) move to a legacy suite that runs against the v0.7 binary, and new negative tests replace them. Comparisons of valid programs are never weakened.
- A missing `python3` or `patch` fails these targets; it no longer skips them.

#### L13. `extern fn` and `extern handle` — must-have, now v0.8 (v2: F-R15, F-R1, F-R3, A-R5, A-R10)

```ok
extern handle bm_file;
extern fn bm_file_pwrite(f: bm_file, data: Void[] len n, n: Size, at: U64) -> I32;

let rc = bm_file_pwrite(f, hdr[0..128], 0);     // n comes from the slice
```

- **Calls a C function with its own signature.** Parameters: storage types, `Bool`, `F32`, `F64`, `Text`, states, handles, and buffers. Arguments are range-checked (4) and converted. The result becomes `Int`, `Bool`, a float, a `Text` (L2) or a handle, or there is none. A result of type `U8` is known to be 0..255, because the conversion made it so.
- **The full type of the function is checked** against the C header with `_Generic` on its address: widths, `const`, pointer levels, result. Functions with `...`, struct values, function pointers or pointers to pointers cannot be bound; they need an adapter in C.
- **A binding is reviewed C policy, not just a type.** The bound function must be safe for *every* call that OkLang can make: any values in range, any aliasing that L4.8 allows. If it is not, an adapter that is goes in between. It must obey L23. `ok` cannot check this, so all bindings of a module sit in one shared file per C header, where a reviewer finds them.
- **Buffers never travel without a length.** `data: Void[] len n` links the buffer to the parameter `n`: the caller does not write `n`; the compiler fills it from the view, in elements, and traps 4 if it does not fit its type. If several buffers link to one `n`, their lengths must be equal, else trap 3. `out: mut U8[20]` needs at least 20 elements, else trap 3. An empty view may pass NULL; a C function that cannot take that needs an adapter. All checks come before the call: if one fails, C is not entered.
- **`extern handle H`** is an opaque, borrowed `H *`.
  - It can be a parameter, a `let`, and a field that only C sets. OkLang cannot store it in a state, return it, convert it, compare it or look into it, so no copy outlives the call that got it.
  - `nullable H` in a parameter, result or field says that NULL is possible. `is_null(h)` tests it. Passing it where a plain `H` is expected checks it and traps 8. A plain `H` result that is NULL traps 8.
  - Functions that close, free, keep or hand over the object are not bound; opening and closing stay in C. Otherwise two copies and one `close` would be enough for a use after free.
- `host fn` stays for functions that report failure as a trap (8). An `extern fn` reports an ordinary failure through its result.
- **Tests:** ABI fixtures for every parameter kind, wrong headers, each check failing before C is entered, null handles, shared lengths.

#### L17. `rt fn` — must-have, now v0.8 (v2: F-R9, A-R12)

- `rt fn` declares a function that the audio thread may run. The compiler refuses in its body everything that is not on this list: arithmetic, conversions and all math built-ins of L1; states, buffers, local arrays; `len is_null text_len text_is bytes copy fill clear`; `if`, `for`, `while … limit` (L16); calls of `rt fn` and `extern rt fn`.
- Not on the list, so refused: `read_at`, `write_at`, `sync`, a plain `while`, every `host fn`, an `extern fn` without `rt`, a plain `fn`, and `defer` of a function without `rt`.
- **The mark is part of the declaration, so it works across units:** a call sees `rt` or the absence of it in the source of the other module. Private and inline functions need the mark as well.
- `extern rt fn` is a promise by C, like its types. For an exported `rt fn`, the hook that reports traps is on the same terms (L20).
- **What it proves:** which operations the code can reach. **What it does not prove:** a time limit, the speed of library functions, that pages are in memory, or that a deadline is met. `test_rt_faults`, A14 and the benchmarks look at those.

#### L20. Trap location — must-have, now v0.8 (v2: F-R9, A-R12, A-R10)

- **Only in units.** Programs from `ok emit` return the same `int` as today. In a unit, a checked function returns `ok_trap`, which is `uint64_t`: 0 means done. Bits 0-7 are the status, bits 8-31 the line, bits 32-63 the number of the module (FNV-1a of its name). `ok graph` refuses two modules with the same number and prints the table to look them up.
- **The first location survives.** A caller passes on the code it got, unchanged, also across units. The code of an inline function names the file and line where it is written. No global or thread-local variable, no allocation, no extra parameter.
- **Cost.** The path without a trap is unchanged: one test for zero. *Measured* on the seven kernels, three link orders: none became slower outside the noise; code size +2.5% (GCC) and +4.1% (Clang).
- **The hook.** The program defines two C functions:

```c
void ok_trapped(const char *function, ok_trap trap);      /* may log */
void ok_trapped_rt(const char *function, ok_trap trap);   /* obeys the realtime rules */
```

  They return nothing and cannot fail. An exported `rt fn` calls the second one, all others the first; each is called once per trap, at the outermost exported function. In v0.8 the thin C functions of A4 do this by hand; in v0.9 `export fn` does. The interface is fixed now, before L14. The unit header has small functions that take a code apart.

#### L21. `copy` and `fill` — nice-to-have, new (v2: F-S1)

- `copy(dst, src)`: same element type; lengths must be equal, else trap 3; the result is as if `src` were read completely first, so overlap is allowed. `fill(dst, v)`: `v` is checked once (4), also if `dst` is empty. Neither touches a pointer when the length is 0.
- C: `memmove`; `memset` for zero, a loop otherwise. 52 portable files use these C functions, and `resample.c:249,259` move data within one buffer.

#### L18. `PATH += e;` — nice-to-have (v2: A-R6)

Also `-= *= |= &=`. Order as in L22.4: the place is resolved once, the old value is read before `e` is evaluated.

### 2.2 v0.9: called by C

#### L14. `export fn` — must-have (v2: F-R6, F-R8, A-R10)

```ok
export rt fn bm_mixer_ramp_frames(m: Mixer, param: U32) -> U32 trap 0 {
    return if param == BM_PARAM_MUTE or param == BM_PARAM_SOLO then m.ramp_fast else m.ramp;
}
export fn bm_json_len(v: bm_json) -> Size trap 0 null 0 { … }
```

- **It generates two things:** the checked function `ok_fn_NAME`, like any other, and one C function `NAME` with the natural signature. The public header is included, so a difference to it is a C compile error. `include/breadmix/` stays the contract, unchanged.
- **On entry** the C function converts and checks what C passed: a buffer `d: F32[] len n` has `n` that fits an `Int`, and is not NULL unless `n` is 0. **State arguments are tested for NULL first.** NULL is trap 12, unless the function has `null VALUE` after `trap VALUE`: then it returns `VALUE` and no hook runs. The tests pass NULL as first argument at 41 call sites today, so that is part of the contract. A handle that may be NULL is declared `nullable`.
- **On return** the check that the result fits its C type happens inside the checked function, so it traps there, with its line.
- **On a trap:** writes made before it stay; the checked `ok_out` is not touched; cleanup (L15) runs; then the hook is called once, with the first location; then `VALUE` is returned. `VALUE` is a constant that fits the result type. An exported function cannot return a handle (L13). A function without a result has no `trap` clause: it calls the hook and returns. Nothing is said about whether the state still makes sense; A8 decides that per entry point.
- **Not everything fits.** Struct values, out-pointers, fallback values that depend on the call and other contracts stay behind a C function. `trap 0` is not automatically the right answer, so every exported function is reviewed for it.
- **Who calls what.** Inside a unit, OkLang calls the checked form, so a trap travels on. **Between BreadMix modules, OkLang code calls the public C function, through `extern fn`.** `use` is for the files of one module, and for shared modules that hold only constants, views, bindings of C functions and `inline fn`. Reason: `tests/test_engine.c` defines six realtime functions itself. If `engine.ok` called `ok_fn_bm_mixer_rt_process`, the linker would pull in the mixer's object as well and report duplicate symbols (*measured* with a small archive). It also keeps modules as separate as they are in C.
- **Names** that clash with a helper, an import or another export are errors in `ok` or `ok graph`.

#### L15. `defer` — must-have for code that holds locks (v2: A-R11)

```ok
let l = app_vlock(a);        // a plain handle: checked not to be NULL here
bm_mutex_lock(l);
defer bm_mutex_unlock(l);
```

- **Runs when the function ends, for whatever reason:** the end of the body, `return`, a trap in this function, in a called function or in C, a result that does not fit, or a trap in a fast or a checked loop.
- **Where:** only at the top level of a function body, directly after a call statement or another `defer`, so nothing that could trap stands between taking the lock and arming its release.
- **What:** one call of an `extern fn` without a result, which cannot fail and keeps nothing. Its arguments are names of `let` values or parameters that are plain handles, `Int` or `Bool`. No paths, indexes, calls, conversions, nullable handles or texts. So evaluating them cannot trap. They are copied when the `defer` is reached, and only then is it armed.
- **Order.** The armed calls run in reverse, exactly once. The result and the status are saved first; `ok_out` is written after the cleanup. The first trap stays the reported one.
- **C.** All exits of such a function go through one place (K0 prepares this). A function without `defer` is unchanged.
- **Scope of a lock.** `defer` holds the lock until the function ends. Where C releases a lock around file access (`app.c:1455-1478`), the locked part becomes a function of its own, or the lock stays in C.
- **Tests:** a trap before, between and after each `defer`, and at every kind of exit.

#### L16. `while C limit N { … }` — nice-to-have (v2: A-R12)

- In any function, `rt` included. `N` is evaluated once, before the first condition; a negative one traps 11.
- Before each pass the condition is evaluated once. `false` ends the loop. `true` when `N` passes have been made traps 11, before the body. A pass that ends with `continue` counts. After `break` the condition is not evaluated again. `N + 1` is never computed, so the largest `Int` works.

### 2.3 Withdrawn

- **L19 `fmt`: withdrawn from this approval.** As specified it could cut a path without saying so, and it did not cover the conversions BreadMix uses (`%04u`, `%.1f`, `%.*g`, `%-24s`). Format strings stay in C (A19). A separate proposal may bring it back. (v2: F-R10, A-R12)

### 2.4 Left out, and why

| ID | Not added | Reason |
|---|---|---|
| X1 | General pointers and references that can be stored | L4 and borrowed handles cover every use that moves; linked lists stay in C |
| X2 | Generics, overloading of user functions | few cases, large cost |
| X3 | Function values, closures, vtables | the vtables are C contracts (`bm_insert.h`); short C tables call the ported functions |
| X4 | Allocation, growing buffers | C owns memory and grows it between calls (L23) |
| X5 | Recursion, forward calls | only JSON recurses, 32 deep: an explicit stack does it. Bounded stack use is worth more |
| X6 | Atomics, threads, memory order | `ring.c` and `ctl.c` are small, tested with TSan, and stay as they are |
| X7 | `try` / catching a trap | a trap is a bug; it ends at the C boundary. `defer` cleans up, it does not catch |
| X8 | Unsigned or narrow integer types in expressions | masks and storage types are enough; confirmed for SHA-1 by Fable |
| X9 | SIMD types, `restrict`, fast-math | C compilers vectorise the emitted loops; output buffers alias by contract (`bm_mixer.h:123-125`) |
| X10 | Implicit conversions | same reason as in v0.7 |
| X11 | `switch` / `match`, enums | `if` chains with constants |
| X12 | Inline C, also not through `include` | `extern fn` does it without a hole in the checker |

## 3. Port architecture

### 3.1 Decisions

- **A1. Vendor the compiler.** `third_party/oklang/` holds `ok.c`, `LICENSE` (MIT), `VERSION`, `SHA256SUMS`, `NOTICE.md`, refreshed by a new OkCore target `make vendor-oklang DEST=…`. Same pattern as `third_party/okcore`. An installed OkCore release was rejected: a clone would then depend on what a user installed.
- **A2. Build rule.** (v2: F-R7, F-R8)
  - `$(BUILD)/tools/ok-opt` is built with the host compiler, without sanitizers. Each `src/**/X.ok` becomes `$(BUILD)/gen/…/X.c` and `X.h` by `ok unit` and `ok header`, then one object. Sources by wildcard, dependencies by `ok deps` and the C compiler's `-MMD`. Generated files are not committed. A `.c` and a `.ok` in one directory must not share a base name.
  - **Generated headers are made before any C object that includes them:** all of `$(BUILD)/gen/**/*.h` is an order-only prerequisite of every C object, and the `-MMD` files then give the exact dependencies.
  - `-ffp-contract=off` is passed to *every* object, generated or not. The Makefile stops if `CFLAGS`, `OPT` or `OKOPT` contain `-ffast-math`, `-Ofast`, `-funsafe-math-optimizations`, `-fassociative-math`, `-freciprocal-math`, `-ffinite-math-only`, `-fno-signed-zeros`, `-frounding-math` or `-ffp-contract=` with another value. A small test object with `a * b + c` checks the result bit for bit in every build.
- **A3. Generated C is built with `-O3`** (`OKOPT ?= -O3`); C stays at `-O2`. `make san` and `make tsan` set it to `-O1`. All other flags and warnings are the same.
- **A4. Public headers do not change.** In v0.8 a thin C file holds the public functions, does the entry checks of L14 by hand, calls `ok_fn_…` and the hook. In v0.9 `export fn` replaces most of it in modules ported from then on.
- **A5. Structs.** Public structs stay in C and are viewed with `extern state`. Private ones move to OkLang with `as`.
- **A6. Memory, vtables, registries and linked lists stay in C:** `create`, `destroy`, every `realloc`, page touching (`bm_mem_touch`), the effect vtables, `registry.c`, and the insert chains with their `head … ->next` (`mixer.c:512,562,1423`, `insert.c`). (v2: F-S10)
- **A7. Threads and atomics stay in C.** The thread loop is C and calls OkLang once per pass, so a trap ends one pass and not the thread. Atomic fields are reached through small `static inline` accessors in a `*_glue.h`.

#### A8. Trap policy (v2: F-R11, F-R16, A-R4, A-R10)

*Per realtime entry point:*

| Entry point | On a trap |
|---|---|
| `bm_mixer_rt_process` | All connected outputs of the block are set to silence. The mixer is marked faulted |
| `bm_mixer_rt_apply` | The message is dropped and counted, the list of waiting changes is emptied (its counters are set by C, so it is consistent), the mixer is marked faulted. Messages about inserts carry a processor pointer and are handled in C only, so a processor always comes back to be destroyed, also from a faulted mixer |
| `bm_mixer_rt_collect_meters` | The snapshot is cleared. The mixer is marked faulted |
| `bm_playback_rt_read` | The ring transaction is C and is finished before OkLang runs (the fades). The buffers of the block are cleared, `filled` is 0, the block counts as an underrun |
| `bm_automation_rt_capture` | The event is dropped and counted in `dropped`, as when the queue is full |
| `bm_recorder_rt_write` | Contains no OkLang: from the start to the commit of its ring transaction it only copies. Packing to 24 bit happens on the disk thread; a trap there ends the take with an error, as a failed write does today, and what was written stays |
| `bm_engine_process` | The driver is C. It keeps the frame counter and calls the recorder tap itself, **before** and independent of the mixer and of any OkLang result of this block. A trap in an OkLang step of the engine gives silent outputs and marks the engine faulted |
| An insert processor (`bm_insert.h:62-110`) | The C trampoline clears that processor's channels for this block and bypasses the processor from the next block on. The mixer continues |

*A fault latches.* A state that was half updated is memory safe but not trustworthy, and a deterministic bug would trap again on the next block anyway. So after a trap, C no longer calls the OkLang part of that mixer, processor or engine. Its output stays silent (a processor: bypassed), **recording continues**, and the fault stays visible until C builds the object anew: a new stream, a new session, or the effect inserted again. The audio thread resets nothing by itself.

*On the audio thread,* `ok_trapped_rt` only adds to relaxed atomics and stores function, line, module and status in a fixed slot; the first one wins. It does not log. The server thread sees the counter and logs once.

*Visible outside tests.* `bm_engine_stats` is in a frozen header, so a new header `include/breadmix/bm_fault.h` gives `bm_fault_count()` and `bm_fault_first(bm_fault_info *)`. The status message gets a field `"fault"` with module, line, status and count, only when the count is not 0; the page shows it as an error. `docs/PROTOCOL.md` describes it.

*Offline rendering* uses the same mixer. There a fault makes `bm_render_read` return an error, so an export fails and never writes a silent file that looks complete.

*Other threads:* the function returns `BM_ERR` or what its contract says for failure, and logs once.

*Tests.* `test_mixer_soak`, `test_integration` and the exit status of the daemon fail if the count is not 0. A test build can make a chosen entry point trap at a chosen block; every row above is tested that way, also with a trap in every block.

*Work:* all of this lands in P0b, before the first realtime port.

#### A9. Same bits (v2: F-R12)

1. **Rule.** Each ported module is compared with the C it replaces: same input, equal output bytes, equal state.
2. **Linking.** Reference and port define the same `bm_*` symbols, and B2 needs both in one process. The old C is copied to `tests/ref_c/` and compiled with a generated `-include ref_names.h`, which has one `#define bm_x ref_bm_x` per non-static symbol. No `objcopy`, which macOS does not have.
3. **Inputs.** Beyond the existing tests, each unit gets a seeded random comparison: NaN, both infinities, subnormals, both zeros, the largest values; lengths from 0; odd strides and offsets; for code with state, several block sizes over the same stream. NaN results are compared as "is NaN" where they come from arithmetic, and bit for bit where values are only moved.
4. **Drift.** From the package that ports a module until its merge, the C of that module is frozen on `main`. If a fix cannot wait, it goes to `main`, and the same package brings it into `tests/ref_c/` and into the port. A script compares each file in `tests/ref_c/` with the `main` commit it was copied from.
5. `tests/ref_c/` is linked only into comparison and benchmark programs and goes away in P29.

- **A10. One object per module, realtime entry points alone.** Needed by the link-time spies in `test_engine`, `test_automation_replay` and `test_playback_roundtrip`. Spied functions are always called by their C names (L14). (v2: F-R8)
- **A11. Tooling.** `check.sh` gets a route for `third_party/oklang` and `bm_fault.h`, and a line in `selftest.sh`; `src/<module>/*.ok` already routes by directory. `make lint` runs `ok check` on every `.ok` file, `ok graph` over all, the checks of A15, and scans `include` lines for OS headers. `HAVE_RENDER` looks for `src/render/*.c` and must also accept `.ok`.
- **A12. File access goes through `bm_file_*`**, not `read_at`/`write_at`, so the fault hooks of the tests keep working.
- **A13. Platforms.** GCC and Clang on Linux for every package. macOS: A18. (v2: F-R16, owner)

#### A14. Stack budget (v2: A-R7)

The realtime threads touch 192 KiB of their stack before they start (`platform_posix.c:270-275`). Budget for the deepest chain below `bm_engine_process`, C and OkLang together: **96 KiB**, half of that. `make stack-check` builds with `-fstack-usage` (GCC and Clang both have it), adds up the call chain from `ok graph` and a short hand-kept list of C functions, and fails above the budget. It runs in P7b, P10b and at every gate. `test_rt_faults` stays the proof on the running program.

#### A15. Keeping the duties of L23 (v2: F-R1, A-R4)

- The C functions that may free, move or resize memory which OkLang has a view of are few. Each has `_resize_`, `_free_` or `_close_` in its name or is `static` in a `*_glue.c`. `make lint` refuses an `extern fn` that binds such a name, or any `bm_*_destroy`, `bm_*_close` or `bm_*_free`.
- Objects with viewed memory get a counter in debug and sanitizer builds: the thin C entry raises it around the call into OkLang, and the resize helpers assert that it is 0.
- Each view file lists the duties for its header in a comment. That list is part of the review of a package.

#### A16. Branches, gates and rollback (v2: F-R16, owner)

1. Each repository has **one long-lived integration branch: `oklang-v08` in OkCore, `oklang-port` in BreadMix.** Every package is one merge commit on it, made after its own gate has passed.
2. **`main` changes only when a gate G1, G1b, G2 or G3 passes.** G0 is a decision, not a merge.
3. `main` is merged into the integration branch at the start of each package, so the two do not drift apart.
4. BreadMix vendors the compiler from a commit of `oklang-v08`, with its checksums.
5. **Rollback of a package:** revert its merge commit on the integration branch. Because the old C is in `tests/ref_c/`, a single module can also go back on its own: its `.c` returns to `src/`, and its `.ok` goes.
6. **A gate that fails:** `main` is not touched. The gate's stop rule says what happens. If G1 says stop, BreadMix stays as it is in C, and v0.8 goes to OkCore's `main` only if the compiler gate has passed on its own.
7. **Trouble after a merge to `main`:** revert that one gate merge. It is a single commit, and the state before it was a release state.

#### A17. Wording of BreadMix's own rules (v2: F-R16, owner)

The owner allowed this change as far as a vendored compiler needs it. Exact text, applied in P0c:

`docs/ARCHITECTURE.md` §2, hard rule 1. *Now:* "**C11 core, no external build dependencies beyond the system toolchain.** The server compiles the vendored …" *New beginning; the rest of the paragraph stays word for word:*

> 1. **C11 and OkLang core, no external build dependencies beyond the system toolchain.** Portable modules are written in C11 or in OkLang (`src/**/*.ok`). The OkLang compiler is one C11 file, vendored in `third_party/oklang/` (MIT) and pinned by checksum. The build compiles it from source with the system C compiler and uses it to translate each `.ok` file to C11 under `build/`, which the same C compiler compiles with the same warnings. Nothing is downloaded, no prebuilt binary is used, and no generated file is committed. The server compiles the vendored …

`docs/ARCHITECTURE.md` §14, rule 6. *Now:* "`tests/test_engine.c` defines the six realtime entry points itself (link-time spies). Do not call other functions of the mixer, recorder, playback or automation modules from that file." *New:*

> 6. **`tests/test_engine.c` defines the six realtime entry points itself** (link-time spies). Do not call other functions of the mixer, recorder, playback or automation modules from that file. The entry points are C symbols whether their module is written in C or in OkLang. Each module is one or more objects of its own, and code in other modules, C or OkLang, calls them by their C names (`extern fn` in OkLang), never by the generated `ok_fn_` names.

`AGENTS.md`, first sentence. *Now:* "C11 and bundled LAME: `make` builds everything offline." *New:* "C11, OkLang (its compiler is vendored and built from source) and bundled LAME: `make` builds everything offline."

Hard rules 2 to 6 stay as they are. Rule 5 (no warnings) covers the generated C.

#### A18. macOS waiver (v2: F-R16, owner)

*No macOS machine is available to the workers. The owner accepts the following until one is.*

- **Checked on Linux, for every package:** both compilers, all tests, sanitizers; and a **type check against macOS**: `clang -target arm64-apple-macos13` and `-target x86_64-apple-macos13` with `-fsyntax-only -ffreestanding` over all generated C, its glue files and the public headers, with a few stub headers for the C library kept under `tools/test/`. This is new in v2. It answers the point that `size_t` and `uint64_t` are one type on Linux and two on macOS. *Measured:* a `U64` view of a `size_t` field passes with GCC and Clang on Linux and is rejected by this check; the views of `bm_ctl_msg` and `bm_mix_io` and the signature of `bm_mixer_ramp_frames` pass everywhere.
- **Not verified on macOS:** building and running `ok.c` with Apple's compiler; linking, including the spies; bits of the libm functions; speed; stack use on the CoreAudio thread, which does not touch its stack first and may have less of it; `make build` with its deployment target.
- **Untouched:** `src/os/macos/` and `src/os/posix/` stay C, Objective-C and Swift and are not edited by any package. If a package finds that it needs a change there, it stops and asks.
- **Until the waiver ends,** the README says that this version is not tested on macOS, and no macOS release is made from it. It ends when `make test`, `make san` and `make build` pass on a Mac.

#### A19. Formatted messages stay in C (v2: F-R10, A-R12)

- **Format strings, `bm_log` and `snprintf` stay in C.** OkLang decides *which* message and with which values. Each module that needs it has one C function with a fixed signature, for example `sf_damaged(reader *r, uint32_t id, const char *a, int64_t n)`, and a table of formats beside it.
- Messages without conversions need no table: `extern fn cmd_explain(k: cmd, rc: I32, text: Text) -> I32;`.
- File names and paths are built in C, by the function that opens the file.
- Section 3.3 names the sites.

### 3.2 Per module (v2: F-R10, F-S10, A-R4, A-R5, A-R10)

Code lines of `src/`. "Moves" is my estimate of C code lines that go away in favour of OkLang, *after* subtracting what the decisions above keep in C: format strings, paths, open and close, everything that allocates, lists, unions.

| Module | Lines | Moves v1 | **Moves v2** | Stays in C |
|---|--:|--:|--:|---|
| `fx` | 1,895 | 1,480 | **1,340** | vtables, registry, parameter tables, allocation, dispatch |
| `mixer` | 1,253 | 1,130 | **950** | create/destroy, insert chains and pool, calls of processors, insert messages |
| `resample` | 649 | 470 | **420** | ring access, seqlock of atomics in `drift.c`, allocation |
| `transport` | 239 | 230 | **225** | — |
| `midi` | 244 | 165 | **140** | mutex, sink callbacks |
| `automation` | 904 | 660 | **510** | queue, thread, atomics, files, `rt_capture` |
| `json` | 731 | 540 | **470** | arena, output buffer, `strtod`, shortest-number printing |
| `recorder` | 1,553 | 1,000 | **690** | `rt_write`, thread, marker files, open/close, 14 message sites |
| `playback` | 1,472 | 930 | **650** | ring, mutex/cond, 92 atomic uses, `qsort`, open/close |
| `render` | 744 | 560 | **400** | allocation, processor calls, error texts |
| `export` | 992 | 500 | **290** | LAME wrapper, thread, directories, file names, manifest text |
| `arrange` | 2,143 | 1,250 | **900** | two threads, job lists, growing tables, cache files |
| `session` | 1,725 | 1,300 | **1,030** | reading and writing files, directory listings, `qsort`, 35 message sites |
| `server` without `commands.c` | 2,879 | 2,170 | **1,560** | sockets, poll loop, send queue, allocation, 21 message sites |
| `engine/engine.c` | 813 | 620 | **540** | the driver of A8, statistics atomics, queue pops |
| `core` | 967 | 500 | **435** | `ring.c`, `ctl.c`, `insert.c`, `bm_log`, array edits of partly viewed structs |
| `backend` | 665 | 290 | **100** | clock, thread, `noise_value` (u64 hash), `backends.c`, `dummy_midi.c` |
| `daemon` | 477 | 190 | **60** | `main`, signals, usage and log text |
| `os/linux/audio/pcm_convert` | 123 | 105 | **105** | — |
| rest of `os/linux` | 2,386 | 0 | **0** | **keep:** ioctls, poll, realtime device loop |
| `os/macos` | 1,948 | 0 | **0** | **keep:** CoreAudio, CoreMIDI, Objective-C, Swift |
| `os/posix` | 852 | 0 | **0** | **keep:** the host itself |
| **Without the control plane** | | 14,090 | **10,815** | **34%** of 32,089 |
| `server/commands.c` (G2) | 1,542 | 1,230 | **1,230** | command table, 60 message sites |
| `engine/app.c` (G2) | 4,893 | 3,430 | **2,600** | locks, threads, allocation, history storage, 40 message sites |
| **With the control plane** | **32,089** | **18,750** | **14,645** | **46%** |

*How the numbers were made.* I split the 23,865 function lines of the portable `.c` files by a script: 10,346 are in functions that touch no formatting, allocation, atomic, lock, file or function pointer. Without `app.c` and `commands.c` that is 8,277, which with the inline code in headers and `pcm_convert.c` is about 27% of `src/`: close to a floor. The remaining 7 points are logic that has to be cut out of mixed functions; that part is judgement.

### 3.3 Formatted messages that stay in C (v2: F-R10)

Calls of `bm_log`, `snprintf` and the variadic helpers `explain`, `damaged`, `fail`, `notice_locked`, counted by script. "With conversions" stay as formats in C. The others are plain texts that OkLang passes as a `Text`.

| File | Calls | With conversions | File | Calls | With conversions |
|---|--:|--:|---|--:|--:|
| `server/commands.c` | 159 | 60 | `server/conn.c` | 7 | 6 |
| `engine/app.c` | 48 | 40 | `arrange/arrange.c` | 7 | 7 |
| `session/session_file.c` | 44 | 30 | `export/export_render.c` | 7 | 4 |
| `json/json_read.c` | 30 | 2 | `recorder/recover.c` | 6 | 6 |
| `daemon/main.c` | 29 | 19 | `json/json_write.c` | 5 | 5 |
| `export/export.c` | 26 | 15 | `render/render.c` | 5 | 5 |
| `server/export_routes.c` | 15 | 12 | `playback/playback.c` | 4 | 4 |
| `recorder/recorder.c` | 8 | 8 | `core/util.c` | 4 | 3 |

Three calls each, all but one with conversions: `take_files.c`, `take_delete.c`, `model.c`, `midifile.c`; `server.c` has three, one with conversions. Two each: `capture.c`, `dummy_audio.c`, `dummy_midi.c`, `http.c`. One each: `peaks.c`, `session_clone.c`, `session_list.c`. Together 430 calls, 249 with conversions.

### 3.4 Work packages (v2: F-R13, F-R14, F-R15, F-R16, F-S8, A-R13, owner)

**Workers.** One strong coding model does all real work. Two chats may run at the same time when they own different files. A small, cheap model does only the packages marked **cheap**: mechanical, and fully checked by a script. Everything else is not safe for it.

**One package is one coding chat.** A chat changes only the files in its "Owns" column, plus tests and notes for them. Guide text, examples and tests belong to the package that adds the feature.

**Gates.** All commands run with GCC and with Clang.

- **GC (compiler):** `make test test-v5 test-v6 test-v7 fuzz`, for `ok` and `ok-opt`; the package's own new tests, for both emitters, with the builtin and the portable helpers; the compiler and the generated programs under AddressSanitizer and UBSan, malformed input included. The reference model checks results, statuses, all memory, and that `ok_out` is untouched after a trap.
- **GB (BreadMix):** `make check-plan BASE=oklang-port`, then its `next:` command to `CHECK PASSED`; `make san`; the bit comparison of A9 where a module is ported; the macOS type check of A18; `make lint`.
- **GB+T:** the same plus `make tsan`. Used wherever threads, locks, rings or realtime code are touched.

**Size.** For K: lines added to `ok.c` / lines of tests. For P: today's C lines that move. All are estimates. v0.6 added 401 lines to `ok.c` and v0.7 added 348; the tests are 1.7 times as long as the compiler.

#### Compiler packages (all own `oklang/src/ok.c`, its tests and guide; branch `oklang-v08`; lane 1, one after the other)

| ID | Scope | Needs | Gate | Size |
|---|---|---|---|--:|
| K0 | **Refactor with identical output:** type table instead of the enum, place expressions instead of names (`E_INDEX`, `E_FIELD`), one function that writes every exit of a function, tables with stable addresses, operands without a fixed length. `tests/v8/ok-v7.c`, `test-v7`, repair of `test-v5`/`test-v6` (L12). No new syntax | approval | GC; **every byte** of all old programs and random ones as with v0.7 | 350 / 400 |
| K1a | L24, L3, L6, L7, scalar part of L5, `Int` and `Text` constants of L8 | K0 | GC | 400 / 700 |
| K1b | L1, float constants | K1a | GC; exact vectors of L1 | 500 / 700 |
| K2 | L2 with a real evaluation path for buffer arguments (today a call skips them), L11, L21, L22 for buffers, local arrays of L5, tables of L8 | K1b | GC; aliasing, NULL and empty views, fast copy against checked copy, the `text(b)` counterexample as a rejected program | 550 / 800 |
| K3a | L4 without buffer fields and `ref`; local states; copy, clear | K2, **G0** | GC; random nested states | 550 / 900 |
| K3b | Buffer fields, protected lengths, `ref`, all of L22, guide text for L23 | K3a | GC; the counterexamples of L23; `bm_mix_io`-like shared outputs | 400 / 600 |
| K3c | L10 | K3b | GC; every negative test of L10 on both compilers and for macOS types | 300 / 400 |
| K3d | L13; guide examples of adapters: result through a one-element buffer, union, NULL (v2: A-S2) | K3c | GC; ABI fixtures. **Then both reviewers read K3a-K3d before K4a starts** | 400 / 600 |
| K4a | L9, limits of L12, `ok graph` | K3d | GC; multi-unit link tests | 500 / 700 |
| K4b | L17, L18, L20 | K4a | GC; negative tests per refused operation; first location through three units | 250 / 400 |
| K4c | `make vendor-oklang`, `ok unit --report`, guide read as a whole; **freeze v0.8** | K4b | GC; a clean clone builds the vendored copy offline | 100 / 100 |
| K5 | L14 | G1 | GC; NULL, narrow results, hook called once, fallback values | 350 / 500 |
| K6 | L15, L16; **freeze v0.9** | K5 | GC; a trap injected at every exit, also in nested realtime calls | 300 / 500 |

v0.8 adds about 4,300 lines, v0.9 about 650; `ok.c` ends near 7,800 lines. It stays one file.

#### BreadMix, foundation (branch `oklang-port`, lane 2, while lane 1 builds the compiler)

| ID | Scope | Owns | Needs | Gate | Size |
|---|---|---|---|---|--:|
| P0 | Build integration with the v0.7 compiler and `ok emit`, one tiny function (`valid_close_code`); A2, A3, A11, macOS type check of A18 | `Makefile`, `third_party/oklang/`, `tools/test/`, `src/server/ws_code.ok`, its caller in `ws.c` | approval | GB; build from a clean clone without network | 0 (its 4 lines count in P3b) |
| P0b | A8 without any port: hooks, counters, latch, `bm_fault.h`, status field, page, injected faults | `include/breadmix/bm_fault.h`, `src/core/fault.c`, status part of `src/server/messages.c`, `web/`, `docs/PROTOCOL.md` | P0 | GB+T, browser tests | 0 |
| P0c **cheap** | Apply the exact wording of A17; licence notice in `make dist` | `docs/ARCHITECTURE.md`, `AGENTS.md`, `README.md`, dist rule | P0 | text equals A17; GB | 0 |
| P1a | Benchmark programs and method (B1-B4, B7-B9), C baselines, `tests/ref_c/` with `ref_names.h` | `tests/bench/`, `tests/ref_c/` | P0 | GB; C against C copy within 0.97-1.03 in three layouts for every gated kernel | 0 |
| P1b | Random comparison of A9.3, drift script of A9.4 | `tests/cmp/` | P1a | GB; finds a planted one-bit change in each kind of kernel | 0 |
| P2a | C only: separate logic from atomics, same behaviour | `src/resample/drift.c` | P1b | GB+T; bit comparison with the old C | 0 |
| P2b | The same | `src/recorder/recorder.c` | P1b | GB+T | 0 |
| P2c | The same; fades after the ring commit | `src/playback/playback.c` | P1b | GB+T | 0 |
| P2d | The same; the C driver of A8 | `src/engine/engine.c` | P0b, P1b | GB+T | 0 |
| P2e | The same; insert chains, pool and processor calls in a file of their own | `src/mixer/` | P0b, P1b | GB+T | 0 |
| P3a | **Kernels for G0 with the real compiler** (`ok emit`): `source_fade`, `pcm_convert`, the six mixer kernels (`mixer.c:166-213`), and the loop of the resampler as a benchmark | `src/transport/source_fade.*`, `src/os/linux/audio/pcm_convert.*`, `tests/bench/` | K2, P1b | GB+T; B1-B3 and B7 for these kernels | 138 |

**G0** follows P3a.

#### BreadMix, up to G1

| ID | Scope | Owns | Needs | Lane | Gate | Size |
|---|---|---|---|---|---|--:|
| P3b | `sha1 base64 utf8 ws`, MIDI parser; the units of P0 and P3a change from `ok emit` to `ok unit` | those files in `src/server/`, `src/json/utf8.*`, `src/midi/parser.c` | K4c, P1b | 1 | GB | 336 |
| P3c | Codecs: `meter_frame`, RF64 header and packing, log record | `src/server/meter_frame.*`, `src/recorder/rf64.c`, `rf64_codec.*`, `src/automation/autolog_format.h` | P3b | 1 | GB | 352 |
| P4 | `fx` 1: shared kernels, filter, contour with spectrum, compressor | those files in `src/fx/` | K4c, P0b, P1b | 2 | GB+T | 520 |
| P6 | `fx` 2: glue, limiter, multiband, fxrack, demo device | the rest of `src/fx/` | P4 | 2 | GB+T | 820 |
| P5 | `resample.c`, `transport.c` | those files | P6 | 2 | GB+T | 342 |
| P7a | Mixer 1: state, gains, pan, parameters, waiting changes, configuration | `src/mixer/` | P3c, P2e | 1 | GB+T | 430 |
| P7b | Mixer 2: tracks, buses, segments, meters. **The whole mixer runs on `state`** | `src/mixer/` | P7a | 1 | GB+T; `test_mixer_soak`, `make stack-check` | 520 |
| P7c **cheap** | Run all measurements due at G1 with the finished scripts and fill in the report form. No verdict | the report | P5, P7b | 1 | every row of B6 for G1 has a number or a reason | 0 |

**G1** follows P7c.

#### BreadMix, up to G1b

| ID | Scope | Owns | Needs | Lane | Gate | Size |
|---|---|---|---|---|---|--:|
| P8 | `model.c`, pure part of `util.c` | `src/core/model.*`, `src/core/util.*` | G1 | 2 | GB | 435 |
| P10a | `drift.c` | `src/resample/drift.*` | P8, P2a | 2 | GB+T | 270 |
| P10b | `engine.c` | `src/engine/engine.*` | P10a, P2d | 2 | GB+T; `make stack-check` | 540 |
| P9 | JSON, reader with an explicit stack, writer over C's buffer | `src/json/` | K6 | 1 | GB; the benchmark row "control code" | 438 |
| P11a | RF64 reading, writing, repair; logic of `recover.c` | `src/recorder/rf64*`, `recover.*` | P9, P3c | 1 | GB | 150 |
| P11b | `recorder.c` | `src/recorder/recorder.*` | P11a, P2b | 1 | GB+T; `test_recover_crash` | 320 |
| P12a | `replay_log.c`, `take_files.c` | those files | P10b | 2 | GB | 350 |
| P12b | `playback.c` | `src/playback/playback.*` | P12a, P2c, K6 | 2 | GB+T | 300 |
| P13a | Automation capture, MIDI control | `src/automation/capture.*`, `src/midi/control.*` | P11b | 1 | GB+T | 298 |
| P13b | `autolog.c`, `.mid` files | `src/automation/autolog.*`, `midifile.*` | P13a | 1 | GB | 251 |
| P14a | Renderer | `src/render/` | P12b, P7b | 2 | GB; render equals playback | 400 |
| P14b | Export | `src/export/` | P14a | 2 | GB+T | 290 |
| P15a | Peaks | `src/arrange/peaks.*` | P13b | 1 | GB | 270 |
| P15b | Automation index | `src/arrange/autoindex.*` | P15a | 1 | GB+T | 270 |
| P16 | `arrange.c` | `src/arrange/arrange.*` | P15b | 1 | GB+T, browser tests | 360 |

**G1b** follows P14b and P16.

#### BreadMix, up to G3

| ID | Scope | Owns | Needs | Lane | Gate | Size |
|---|---|---|---|---|---|--:|
| P17 | Session 1: `session_file`, `model_json` | those files | G1b | 2 | GB | 670 |
| P18 | Session 2: list, clone, delete, edits, mix | the rest of `src/session/` | P17 | 2 | GB | 360 |
| P19a | `messages.c` | that file | G1b | 1 | GB, browser tests | 440 |
| P19b | `arrange_routes.c`, `export_routes.c` | those files | P19a | 1 | GB, browser tests | 285 |
| P20a | `conn.c`, `http.c`, `dirs.c` | those files | P19b | 1 | GB | 275 |
| P20b | `server.c` | that file | P20a | 1 | GB+T, browser tests | 225 |
| P27 | Dummy signal generators, daemon option checks | `src/backend/dummy_audio.*`, `src/daemon/` | P18 | 2 | GB+T | 160 |

**G2** follows P20b and P27. *Only if G2 says yes:*

| ID | Scope | Owns | Needs | Lane | Gate | Size |
|---|---|---|---|---|---|--:|
| P21 | C only: split `app.c` into six files with one private header | `src/engine/app*` | G2 | 1 | GB+T | 0 |
| P22 | `commands.c` 1: members, strips, devices, transport | `src/server/commands*` | G2 | 2 | GB, browser tests | 620 |
| P23 | `commands.c` 2: takes, sessions, inserts, export | `src/server/commands*` | P22 | 2 | GB, browser tests | 610 |
| P24 | `app` 1: transport, takes, the take's mix | its files of P21 | P21 | 1 | GB+T | 870 |
| P25 | `app` 2: inserts, history | its files of P21 | P21, P23 | 2 | GB+T | 870 |
| P26 | `app` 3: strips, devices, session, MIDI | its files of P21 | P24 | 1 | GB+T | 860 |

*In every case, at the end:*

| ID | Scope | Owns | Needs | Lane | Gate | Size |
|---|---|---|---|---|---|--:|
| P28 | Whole-daemon benchmark, all rows of B6 again, release gate of `docs/TESTING.md`, architecture and testing documents | `docs/`, the report | G2, or P25 and P26 | 1 | `make test-full`, `make san`, `make tsan`, `make test-long`, both compilers | 0 |
| P29 **cheap** | Remove `tests/ref_c/` and the comparison targets after G3 | those files | G3 | 1 | GB; nothing else in the tree refers to them | 0 |

**Two chats at once.** Lane 2 never touches `ok.c`, and no two packages that can run together own the same file. Shared view files (`src/ok/*.ok`, one per public header) are created by the first package that needs one. If two running packages need the same new view, the one in lane 1 adds it and lane 2 merges it.

**Count.** 13 compiler packages (11 for v0.8) and 49 for BreadMix: 43 in any case and 6 only after a yes at G2. Three of them are cheap.

### 3.5 Gates (v2: F-R15, F-S6, owner)

| Gate | When | Passes if | If not |
|---|---|---|---|
| **G0** | after P3a, before K3a | Real emitted C from K2: all outputs bit-identical, and the kernels of P3a meet B6 | Stop. Fix the emitter in K1/K2 and measure again. If that does not work after two tries, both reviewers decide whether v0.8 goes on. Nothing larger has been built yet |
| **G1** | after P7c | B6 rows for G1; the whole mixer on `state` with the same bits; all tests, `make san`, `make tsan`; no trap in `test_mixer_soak`; `make stack-check` | BreadMix `main` stays as it is. v0.8 goes to OkCore's `main` only if GC passes on its own. The scope of v0.9 is confirmed here and may shrink (A-S1). **On a pass,** v0.8 is released in OkCore and the port so far goes to BreadMix's `main` |
| **G1b** | after P14b and P16 | JSON and control rows of B6; `make test-long`; no open defect from a ported module | Fix first; `main` stays at G1 |
| **G2** | after P20b and P27 | Merge as for G1b. *Separately:* decide `app.c` and `commands.c` | **The decision starts from "no".** Yes needs all of: P17-P20b merged without a defect found later, effort per package within plan, a list of the about 21 functions in `app.c` with more than one lock/unlock pair with a cut for each, and the owner's word |
| **G3** | after P28 | All rows of B6, the release gate, every document up to date | `main` stays at G2 |

Reviewers give the verdict at every gate; the cheap model never does.

## 4. Benchmark plan

### 4.1 What is already measured (v2: F-R17, A-R6)

Scratch runs on this machine (Core Ultra 9 275HX, one pinned performance core, 60 rounds, order rotated). "OkLang form" is C written by hand in the shape v0.8 would emit: status codes, temporaries, preflight, no `restrict`, no overlap test. **It is evidence, not a result of a real compiler.** Ratios are medians against today's C at `-O2`; the OkLang form is built at `-O3`. All outputs had the same bits. New in v2: each program was linked in three object orders; the table shows the lowest and highest median.

| Kernel | C, GCC | GCC | C copy, GCC | Clang | C copy, Clang |
|---|--:|--:|--:|--:|--:|
| Mixer add, ramp, 256 samples | 34 ns | 1.14-1.16 | 1.00-1.02 | 0.99-1.00 | 1.00-1.01 |
| Mixer add, constant gain | 21 ns | 0.97-1.04 | 1.00-1.05 | 1.02-1.09 | **0.79-1.31** |
| Meter | 60 ns | 1.10-1.11 | 1.00-1.01 | 0.81-0.82 | 1.00 |
| float to 24-bit | 219 ns | 0.71 | 1.00 | 0.71-0.76 | 1.00 |
| 24-bit to float | 98 ns | 1.23 | 1.00 | 1.01-1.03 | 0.99-1.02 |
| State-variable filter | 607 ns | 1.00 | 1.00 | 1.00 | 1.00 |
| Resampler core, 128 frames, 48 taps | 780 ns | 0.96-1.01 | 0.98-1.02 | **1.22-1.25** | 0.99-1.00 |

What this says:

- Fable is right about layout: a call of 12 to 20 ns cannot be judged. The constant-gain kernel fails the floor of B2 and needs a longer call.
- **The resampler with Clang is at the limit of B6.** That is why its loop is part of G0.
- A variant of the OkLang form with overlap tests ran `float to 24-bit` with Clang at 0.72 in five of six builds and at 1.08 in one. So the OkLang side can depend on layout even when the C does not; B2 therefore reports every layout.
- With the OkLang form at GCC `-O2` (measured for v1): ramp 2.49, constant gain 2.24, meter 2.00. That is the reason for A3.

Baselines of the C program, same machine, GCC `-O2`: one hour of 16 tracks (`breadmixd --backend dummy --mode fast --duration 3600 --tracks 16 --exercise --no-server`) 7.33, 7.34 and 7.32 s; `test_mixer_bench` at 48 kHz, 256 frames: 39.8 µs typical, 57.3 µs full, 168.8 µs moving.

### 4.2 Decisions

- **B1. Kernels.** Source fade; PCM conversion (S16, S24, S32); mixer kernels and whole block (`test_mixer_bench`, three loads); resampler; filter, contour, compressor, limiter, fxrack; meter frame; SHA-1, base64, WebSocket unmasking; RF64 packing; peaks; JSON parse and write of a real `session.json` and `state` message; engine block.
- **B2. Method** of `oklang/systems/MEASURE.md`: C, OkLang and a second copy of the C once per round, all six orders in turn, one process, one pinned performance core, about 20 ms per sample, at least 24 rounds. Median of per-round ratios with quartiles. (v2: F-R17)
  - **Realistic calls:** at least one block of 256 frames and at least 1 µs per call. A shorter kernel works on several blocks per call (the six mixer kernels: 64 tracks).
  - **Layouts:** at least three link orders. All are reported.
  - **Floor:** a kernel enters the gate only if its C-copy/C ratio is within 0.97 to 1.03 in every layout. If not, the benchmark is fixed first.
  - **The value for the gate** is the median over the layouts. In addition, no layout may exceed the "stop" value.
  - No claim where the ranges overlap.
  - Kernels also run on an efficiency core of the same machine; reported, not gated. (v2: F-S7)
- **B3. Two flag sets, both reported.** *Shipped:* C `-O2`, OkLang `-O3`. *Equal:* both `-O3`. GCC and Clang.
- **B4. Whole daemon.** The command above with both builds in alternating order, 12 pairs, and a second copy of the C build as the floor: user CPU time, wall time, xruns and drops, which must be 0. Then a take recorded to disk, compared byte for byte.
- **B5. Correct first.** A kernel is timed only after its outputs match the C bit for bit.
- **B6. Acceptable** (medians, *shipped* flags): (v2: F-R15, F-R17)

| Item | Measured at | Accept | Stop and fix |
|---|---|---|---|
| Audio kernels, geometric mean | G0 (those of P3a), G1, G3 | ≤ 1.10 | > 1.15 |
| Any single audio kernel | G0, G1, G3 | ≤ 1.25 | > 1.25 |
| Mixer block, each load | G1, G3 | ≤ 1.10 | > 1.15 |
| Mixer block with cold caches (B8) | G1, G3 | ≤ 1.15 | > 1.25 |
| Tail of the block time (B9) | G1, G3 | ≤ 1.15 | > 1.25 |
| Whole daemon, CPU time | G1, G1b, G2, G3 | ≤ 1.05 | > 1.10 |
| JSON, bytes, other control code | G1b (after P9), G3 | ≤ 1.30 | > 1.50 |
| Size of `breadmixd` | G1, G3 | ≤ 1.4 | report only |

Between the two columns, the reviewers decide. If the C copy of a row is off by more than half the distance between 1 and its accept value, the row is not decided until the measurement is better.

- **B7. Slow path.** Also time the kernels with a preflight that fails, to know the worst realtime case. It is bounded, but can be several times slower. Reported at G0 and G1.
- **B8. Cold caches.** The callback runs every 5.3 ms, not in a hot loop, and every fast loop exists twice in the emitted C. `bench_block --cold` runs `bm_mixer_rt_process` (256 frames, three loads) and, between the blocks and outside the timed part, reads and writes 64 MiB and runs through 2 MiB of other code. C, OkLang and C copy in rotated order, at least 2,000 blocks each. (v2: F-R17)
- **B9. Tail.** `bench_block --tail` runs `bm_mixer_rt_process`, 256 frames at 48 kHz, "full" load, 10^6 blocks each for C, OkLang and C copy, in alternating runs of 10,000 blocks, and compares the 99.9th percentiles, that is the slowest 1,000 blocks. It needs an isolated core. This machine has none (`/sys/devices/system/cpu/isolated` is empty), and making one takes one command as root, which the owner has to run. **The row counts at a gate only if** the core was isolated and the C copy is within 0.95 to 1.05; otherwise the numbers are reported and the row does not gate. (v2: F-R17)

## 5. Risks and decided questions

### 5.1 Honest expectations (v2: owner, F-R10, F-R14, F-S10)

**The goal, by function:**

| Part | Where it ends up |
|---|---|
| Realtime path: mixer, effects, resampler, engine block, PCM conversion, fades | OkLang, called by small C drivers. About 72% of the lines of these modules; the rest is vtables, chains, ring access and atomics |
| Codecs: RF64, automation log, `.mid`, peaks, meter frames, SHA-1, base64, WebSocket | OkLang; opening, writing and closing files in C |
| Parsers: JSON, MIDI, session and take files | OkLang; `strtod` and memory in C |
| State machines: transport, recording, playback, arrangement, connections | the decisions in OkLang; the threads, locks and queues in C |
| Control plane: `app.c`, `commands.c` | open until G2, starting from "no" |
| ALSA, CoreAudio, CoreMIDI, POSIX layer, thread creation, atomics, memory ownership | C |

**Share of the 32,089 code lines in `src/`:**

| Point | Lines moved | Share |
|---|--:|--:|
| G1 | 3,458 | 11% |
| G1b | 8,400 | 26% |
| G2, G3 without the control plane | 10,815 | **34%** (likely 28-40%) |
| G3 with the control plane | 14,645 | **46%** (likely 38-50%) |

*Why less than v1's 58%.* Format strings and logging stay in C (249 sites). Views need C to own every allocation, open, close and list. Unions need accessors. And I counted by function this time: only about 27% of `src/` is in functions that touch no host service at all. Fable's own estimate, 45 to 50% in the end, matches the last row; for the state before G2 I am more careful than Fable.

**What stays:** about 21,300 code lines of C, Objective-C and Swift, or 17,400 with the control plane, plus the public headers.

**Effort.** 56 chats in any case, plus 6. I plan 1 to 3 hours of run time for each compiler and `+T` package and 0.5 to 1.5 hours for the others, so about 45 to 130 hours in total without the control plane, and perhaps 60% of that elapsed with two lanes. Writing is the smaller part, about 15 to 30 minutes per package; most of the time is gates and repairs. The compiler gate alone takes about 5 minutes per C compiler, and `make san` and `make tsan` take several minutes each, also per compiler. This is not from a trial; K0, K1a and P2a will show whether it holds. Waiting for reviews and decisions comes on top.

**Benefit.** Checked arithmetic and bounds in the realtime path, realtime rules that the compiler enforces, faults that are reported instead of undefined, and a real workload for the language. Not speed: parity is the goal. BreadMix is tested and works, so every ported line is also a chance to break it.

### 5.2 Risks

| Risk | Answer |
|---|---|
| Real emitted C is slower than my hand-written form | G0 comes before L4, L9, L10 and L13 are built (v2: F-R15) |
| L4 is the largest and least proven change | split into K3a and K3b; review before K4a; the whole mixer runs before G1 (v2: F-R14) |
| C breaks the rule of L23 | A15; pointers re-read at each access; AddressSanitizer; the duties are listed per header (v2: A-R4) |
| Refactoring `ok.c` breaks old programs | K0 has no new syntax and must reproduce every byte (v2: F-R13) |
| The language turns into "C with checks" | X1-X12 are part of this approval; each later addition needs a new proposal |
| Bindings are trusted | types are checked by the C compiler, lengths come from the view, policy is reviewed in one file per header |
| A trap in a rare realtime case | A8: silence, latch, report; the take goes on; soak tests fail on any trap |
| Lock held after a trap | L15; no code that holds a lock is ported before K6 |
| Subtle float differences | one operation per statement, build checks of A2, bit comparison with special values (A9) |
| macOS breaks unnoticed | A18: types are checked on Linux, the rest is open and said openly (v2: owner) |
| The long-lived branch drifts from `main` | A16.3 and A9.4 |
| Two languages make debugging harder | generated C is readable; trap codes name file and line (L20) |

### 5.3 Questions of v1, now decided (v2)

| Question | Decision |
|---|---|
| Q1: `U64` reads as signed | Yes, for `U64` only, never for lengths, sizes or `Size` (both reviewers) |
| Q2: is L4.7 strict enough | No. Replaced by L23 |
| Q3: keep `ref` | Yes, in the narrow form of L4.6 (both reviewers) |
| Q4: `Bytes`, `Samples` writable without `mut` | Yes, as old spellings (both reviewers) |
| Q5: split `ok.c` | No. K0 instead (both reviewers) |
| Q6: `rt fn` as must-have | Yes, in v0.8, with the limited promise of L17 (F-R9, A-R12) |
| Q7: which share is enough | Goal by function, see 5.1 (owner) |

No question to the reviewers is open. One request to the owner is, and it blocks nothing: an isolated core for B9.

## 6. Decision list

| ID | Decision | Class | Stage |
|---|---|---|---|
| L1 | `F32`, `F64`, literals, conversions, math built-ins | must | 0.8 |
| L2 | Typed buffers, `mut`, slices, `bytes`, `text_len`, `text_is`; no `text(b)` | must | 0.8 |
| L3 | Bit operators, hexadecimal, `wrap_add`, `wrap_mul` | must | 0.8 |
| L4 | `state`, paths, `ref`, buffer fields, plain states | must | 0.8 |
| L5 | `var` of all scalars, local arrays and states | must | 0.8 |
| L6 | `break`, `continue` | must | 0.8 |
| L7 | Functions without a result, call statements, `drop` | must | 0.8 |
| L8 | Constants and constant tables | must | 0.8 |
| L9 | `ok unit`, `private`, `inline`, `-I`, `ok deps`, `ok graph`; no ranges across units | must | 0.8 |
| L10 | `include`, `extern const`, `extern state`, `state … as`; no `at` | must | 0.8 |
| L11 | Preflight proves 32-bit range under `f32()`/`f64()` | must | 0.8 |
| L12 | Higher limits, stored v0.7 source, `test-v7` | must | 0.8 |
| L13 | `extern fn`, `extern handle`, `nullable` | must | **0.8** |
| L14 | `export fn`, `trap`, `null`, status 12 | must | 0.9 |
| L15 | `defer` | must (locks) | 0.9 |
| L16 | `while … limit` | nice | 0.9 |
| L17 | `rt fn` | **must** | **0.8** |
| L18 | `+=` and the like | nice | 0.8 |
| L19 | `fmt` | **withdrawn** | — |
| L20 | Trap location `ok_trap`, hooks | **must** | **0.8** |
| L21 | `copy`, `fill` (new) | nice | 0.8 |
| L22 | Evaluation order and snapshots (new) | must | 0.8 |
| L23 | What C owes a running call (new, replaces L4.7) | must | 0.8 |
| L24 | Names and compatibility (new) | must | 0.8 |
| X1-X12 | Left out | rejected | — |
| A1-A7 | Vendored compiler, build rule and flag checks, `-O3`, headers unchanged, structs, C keeps memory, lists, threads, atomics | — | — |
| A8 | Trap policy per entry point, latch, visible fault | — | P0b |
| A9 | Same bits: linking, inputs, drift | — | P1a, P1b |
| A10-A13 | One object per module, tooling, file access, platforms | — | — |
| A14 | Stack budget (new) | — | P7b |
| A15 | Checks for L23 (new) | — | P0 |
| A16 | Integration branches, gates, rollback (new) | owner | — |
| A17 | Wording of hard rule 1 and §14 rule 6 (new) | owner | P0c |
| A18 | macOS waiver and type check (new) | owner | P0 |
| A19 | Message formats stay in C (new) | — | — |
| B1-B7 | Kernels, paired method with layouts and floor, two flag sets, whole daemon, thresholds with their gate, slow path | — | — |
| B8, B9 | Cold caches, tail (new) | — | G1, G3 |
| G0, G1, G1b, G2, G3 | Gates | — | — |
