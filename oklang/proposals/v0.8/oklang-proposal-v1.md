# OkLang v0.8 / v0.9 and the BreadMix port: proposal v1

For review by Fable (expert) and Astra (language). **No compiler change starts before both approve.** Nothing in either repository was changed to write this.

**How to review.** Every decision has an ID: `L` language, `X` left out of the language, `A` architecture, `B` benchmarks, `Q` open question. Section 6 lists them all in one table; approve or reject by ID. v0.8 (L1-L12) can be approved without v0.9 (L13-L15).

**Sources.** BreadMix commit `ce99fa9`; OkLang v0.7, `oklang/src/ok.c` with 2,861 lines, sha256 `9353800b…`; `plan/breadmix-inventory.md` ("the inventory"). "Code lines" exclude comments and blank lines. Numbers marked *measured* come from scratch runs under `/tmp`; the rest are estimates and say so.

## 0. Summary

- **What is missing is small in kind.** BreadMix needs four things that v0.7 lacks: floating point, mutable structs that live across calls, bit operators, and a cheap way to call and be called by C. Everything else here is minor or follows from these.
- **Two stages.** v0.8 is "compute and state" (L1-L12): enough for effects, mixer, resampler, byte codecs and state machines. v0.9 is "the C boundary" (L13-L15): enough for JSON, sessions, server and controller. A benchmark gate (G1) sits between them.
- **The language stays small.** No pointers, allocation, recursion, closures, generics, atomics or threads (X1-X12).
- **Expected result: about 58% of `src/` code lines move to OkLang** (18,750 of 32,089; likely range 45-65%). That is 70% of the portable code. It is *not* "almost all": 5,309 lines are OS adapters, and memory, locks, atomics and vtables keep a C layer in most modules.
- **Speed looks acceptable.** Seven BreadMix kernels, hand-written in the C that v0.8 would emit, gave the same bits as today's C. Built with `-O3` they took 0.71x to 1.22x its time with GCC (section 4). At GCC `-O2`, three of them took 2.0x to 2.5x, so generated C must be built with `-O3` (A3).

## 1. Gap analysis (A)

Counts are pattern matches over the portable `.c` files (`src/` without `src/os/`).

| # | What BreadMix does | Where | v0.7 | Closed by |
|---|---|---|---|---|
| 1 | f32 audio, f64 filter design and control loops; 66 of the 104 portable files use floats | `src/mixer/mixer.c`, `src/fx/*`, `src/resample/*`, `include/breadmix/bm_types.h` | none | L1, L2 |
| 2 | libm: `sin cos tan exp exp2 expm1 log log1p log2 log10 pow sqrt tanh floor ceil fabs copysign lrint` | `fx/fxrack.c`, `fx/filter.c`, `resample.c:48-90` | none | L1 |
| 3 | State across calls, edited in place, with nested fixed arrays: `coef send[8][2]` in `track` in `bm_mixer` | `mixer.c:395-500`, `engine.c:60-125`, `fx_private.h`, `bm_model.h` | records are immutable, flat, `Int`/`Bool` only | L4 |
| 4 | Local arrays: `uint32_t w[80]`, `float h[128]`, `int32_t pk[8]`, `char name[48]` | `sha1.c:14`, `resample.c:225`, `mixer.c:333` | none | L5 |
| 5 | Bit operators and shifts, about 400 lines | `sha1.c`, `base64.c`, `ws.c:184`, `pcm_convert.c`, `rf64.c:84-160`, live masks in `mixer.c` | lexer error | L3 |
| 6 | Wrapping arithmetic: u32 in SHA-1, hashes and noise generators; u64 in two hashes | `autolog.c:166`, `export_wav.c:30`, `dummy_audio.c:103`, `app.c:1131` | traps | L3 |
| 7 | Float bits read as integers | `mixer.c:282`, `fx_private.h:150,164`, `autolog_format.h` | none | L1 |
| 8 | 239 `break;` (many inside `switch`), 147 `continue;` | everywhere | none | L6 |
| 9 | 153 `while` | parsers, `mixer.c:1561` | only with a `Host` | L6, L16 |
| 10 | Calls for their effect only: `bm_json_key(o, "x");`, `track_advance(m, t, n);` | 863 lines use `bm_json_`; all of `app.c` | each needs `let NEWNAME =` | L7 |
| 11 | Named constants and tables | `bm_types.h`, `filter.c:59`, `base64.c:4` | functions that return a constant | L8 |
| 12 | Bytes and text: scanning, building JSON and HTTP, 285 `str*` calls, about 360 formatted messages | `src/json/`, `src/server/`, `src/session/` | `Text` has only `==` | L2, L5, L19 |
| 13 | File-private helpers; about 1,420 functions; `app.c` alone has 258 | everywhere | all exported; 256 per file, 1,024 per program, one C file per program | L9, L12 |
| 14 | C structs shared with tests and C code: `bm_model`, `bm_ctl_msg`, `bm_mix_io` | `include/breadmix/` | generated structs only | L10 |
| 15 | 464 public C declarations with natural signatures; calls into `bm_file_*`, `bm_ctlq_*` | `include/breadmix/`, `bm_platform.h` | a C wrapper by hand for each, both ways | L13, L14 |
| 16 | Locks around logic: 203 lock/unlock lines in `app.c` | `app.c:3850` | a trap returns early and would leave the lock held | L15 |
| 17 | Realtime rules: no lock, allocation or blocking call in the callback | ARCHITECTURE.md §2 rule 3 | no way to state it | A8, L17 |
| 18 | Forward calls and recursion | recursion only in JSON (`json_read.c:265,330,482`, depth 32) | none | not needed: X5 |
| 19 | Function pointers: effect vtables, command table, sinks | `bm_insert.h:68`, `commands.c:1558` | none | not needed: X3, A6 |
| 20 | Atomics (11 files), threads, `malloc` (40 files) | `ring.c`, `ctl.c`, `recorder.c`, `playback.c` | none | stay in C: X4, X6 |

**What a trap means in the audio callback.** A trap returns early, with state and output partly written. In C the same bug is undefined behaviour. Because every access stays checked, the next block can run safely on that state. The callback must therefore turn a trap into silence and a counter, never into a crash (A8).

## 2. Language changes (B)

### 2.0 Ground rules

- **Compatibility.** Every v0.2-v0.7 program stays valid and gives the same C text, from `ok` and `ok-opt`. New words are recognised by position, as v0.7 does. New built-in names lose against a user function or record of the same name.
- **Trap rule unchanged.** An operation traps, or it is defined for every input. Nothing is silently undefined.
- **Numbers in computation.** `Int` stays the only integer type in expressions. Narrow types exist only where values are stored or passed to C.
- **Status codes added:** 9 `OK_CONVERT` (float has no `Int` value), 10 `OK_SHIFT` (shift count not 0..63), 11 `OK_LIMIT` (only with L16).

What it looks like, from `mixer.c:150-215`:

```ok
const COEF_FLOOR = 1e-10;
state Coef { target: F32, start: F32, step: F32, pos: I32, len: I32 }

inline fn coef_now(c: Coef) -> F32 {
    return if c.pos >= c.len then c.target else c.start + c.step * f32(c.pos);
}

fn coef_set(c: mut Coef, target: F32, frames: Int) -> Bool {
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

private fn add_ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) {
    for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); }
}
```

### 2.1 v0.8: compute and state

#### L1. `F32` and `F64` — must-have, ~320 lines

- **Why.** Gap 1, 2, 7. Tests compare bits (`test_mixer`, `test_automation_replay`), so `F32` arithmetic must be real single precision, as in the C.
- **Syntax.** Types `F32`, `F64`. Literals `0.5`, `1e-10`, `2.5e3` (digits on both sides of the point). They may be parameters, results, `let`, `var`, record fields, buffer elements and state fields.
- **Typing.** No implicit conversion; both operands have the same type. Only a *literal or named float constant* adapts: it is `F32` where an `F32` is expected, else `F64`. `x * 2` is an error; write `x * 2.0`. No `%`.
- **Semantics.** IEEE, round to nearest. Float arithmetic and comparisons never trap: division by zero gives infinity, NaN compares unequal to everything.
- **Conversions.**

| Call | Result |
|---|---|
| `f32(x)`, `f64(x)` | nearest value of an `Int` or the other float type |
| `trunc(x)`, `round_even(x)` | `Int`; traps 9 on NaN or out of range |
| `round_sat(x, lo, hi)` | `Int`, never traps; NaN and small give `lo`, large gives `hi`; `lo <= hi` are constants within ±2^51 |
| `f32_bits(x)`, `f32_from_bits(i)` | the pattern as a signed 32-bit `Int` and back; the second traps 4 outside that range |

- **Built-ins** on `F32` and `F64`: `abs min max sqrt floor ceil sin cos tan exp exp2 expm1 log log1p log2 log10 pow tanh copysign is_finite`. `abs`, `min` and `max` also take `Int`; `abs` of the smallest `Int` traps 1. `min(a, b)` is `b < a ? b : a`, and `max` is `b > a ? b : a`, so a NaN in `b` gives `a`. This differs from `fmin`/`fmax`; five uses in `src/fx` need a look.
- **C.** `float` and `double`; `F32` calls `sinf`, `F64` calls `sin`, so results equal today's. One operation per C statement. Files that use floats emit `#error` for `__FAST_MATH__` or `FLT_EVAL_METHOD != 0`, and switch contraction off for Clang. GCC needs `-ffp-contract=off`, which BreadMix has.
- **ok-opt.** No float ranges. `round_sat` gives the range `lo..hi`; `f32_bits` fits 32 bits, so meter loops stay in `int32_t`.
- **No command-line `main`** for functions with float parameters or results.
- **Tests.** Python reference interpreter extended (binary32 through `struct`), all conversions at their edges, NaN and infinity, literal rounding, both compilers.

#### L2. Typed buffers, `mut`, slices — must-have, ~200 lines

- **Why.** Audio buffers; BreadMix passes `const` inputs everywhere; v0.7 cannot pass part of a buffer.
- **Syntax.** Parameter types `T[]` (read-only) and `mut T[]`. `T` is `U8 I8 U16 I16 U32 I32 U64 I64 F32 F64` or a state (L4). `Bytes` is `mut U8[]`, `Samples` is `mut I16[]`.
- **Elements.** Integer elements read as `Int`; a store that does not fit traps 4. `U64` holds the same 64 bits as the `Int`, so `BM_FRAME_NOW` (all ones) reads as -1. This is the only reinterpreting type, and it never traps.
- **Slices.** `b[from..to]` is allowed only as an argument for a buffer parameter. Traps 3 unless `0 <= from <= to <= len(b)`. It is a view, not a copy.
- **Text.** `bytes(t)` passes a `Text` as `U8[]` without its final 0. `text(b)` passes a `U8[]` as `Text` up to its first 0; traps 3 if there is none. Both only as arguments or in `==`. A call that returns `Text` does not accept `text(...)`, so no `Text` can outlive its buffer.
- **Rule.** A read-only buffer cannot be stored to or passed as `mut`.
- **C.** `const float *ok_v_x, int64_t ok_n_x`; without `const` for `mut`.
- **Order.** Index expressions run left to right with the other arguments. Pointers and lengths are read last, just before the call.
- **Vectorisation.** The v0.7 preflight works unchanged on the new types.

#### L3. Bit operators — must-have, ~130 lines

- **Syntax.** `& | ^ << >>` and prefix `~` on `Int`; hexadecimal literals `0xFFFF` up to the largest `Int`; built-ins `wrap_add(a, b)` and `wrap_mul(a, b)`.
- **Precedence.** One level, between comparison and `+`. Mixing different bit operators, or bit and arithmetic operators, without parentheses is a compile error. C and Go disagree here, so authors would guess.
- **Semantics.** Two's complement, 64 bits. `<<` traps 1 if the result does not fit, like `*`. `>>` keeps the sign. A count outside 0..63 traps 10.
- **u32 code needs no new type:** `((v << n) | (v >> (32 - n))) & 0xFFFFFFFF` is a rotate, and five u32 values add up without overflow. u64 hashes use `wrap_mul`.
- **ok-opt / ranges.** `x & c` with `c >= 0` is `0..c`, so table lookups such as `alphabet[v & 63]` need no check. `|` and `^` of non-negative ranges are bounded by the next power of two.

#### L4. `state`: mutable structs — must-have, ~420 lines

The central change. Gap 3.

```ok
state Track {
    channels: U8, moving: Bool,
    send_gain: F32[8],
    dir: Coef[2],
    send: Coef[8][2]
}
state Mixer {
    trk: Track[64],
    mem: mut F32[] len mem_len, mem_len: I64
}
```

1. **Fields.** Storage types of L2, `Bool`, `F32`, `F64`, other states declared above, fixed arrays of these with up to 3 constant dimensions, and *buffer fields*.
2. **Buffer fields** `name: [mut] T[] len FIELD` are a C pointer plus the field with its length. Only C sets them. The program cannot assign the pointer or the length. A NULL pointer has length 0. Arrays of pointers work too: `track_in: F32[64][2][] len nframes`.
3. **Parameters.** `m: mut Mixer` or `c: Coef` (read-only). Passed by reference, never NULL. A state cannot be returned or put in a record.
4. **Paths.** `m.trk[i].send[k][0].target` can be read and, below a `mut` root, assigned. Any state, array or buffer on a path can be an argument.
5. **`ref t = m.trk[i];`** names a place inside a state for the rest of the block. The index is checked once. A `ref` cannot go through a buffer field, because C could move that memory.
6. **Whole values.** `dst = src;` copies a state of the same type, unless it has buffer fields. `clear(place);` sets it to zero.
7. **No dangling slice.** One call cannot receive both a buffer taken from a buffer field and a `mut` place that contains this field. So a callee cannot make C move memory that it is also reading. This is checked locally, by comparing paths; a `ref` counts as the path it names.
8. **Aliasing.** Two parameters may name the same place; reads and writes then happen in program order. Emitted C uses no `restrict` for states.

- **Traps.** Index 3; value that does not fit 4. Checks run after the value is computed, as for buffers today.
- **C.** `typedef struct ok_st_Coef { float f_target; … } ok_st_Coef;`, guarded like records. A path is a plain C member access.
- **Ranges.** A field has the range of its storage type; a loop index over a fixed array needs no check.
- **Preflight.** State fields count as known before a loop only if the loop neither assigns through a state nor calls a function that takes a `mut` state, a `Host` or C code. Otherwise the checked loop is used; `let n = m.n;` before the loop avoids that.
- **Tests.** Random nested states against the Python model, aliasing, C layout against a hand-written struct, sanitizers.

#### L5. Local variables and arrays — must-have, ~90 lines

- `var` holds `Int`, `Bool`, `Text`, `F32` or `F64`.
- `var w: U32[80];` and `var d: DirectOuts;` declare a local array or state, set to zero each time the statement runs. They follow the rules of L4 and can be passed on.
- At most 64 KiB of locals per function, a compile error beyond. There is no recursion, so stack use has a fixed maximum.

#### L6. `break` and `continue` — must-have, ~25 lines

- For the innermost loop. A statement after one of them in the same block is "unreachable".
- Every `for` still ends. The preflight stays valid: it proves *all* passes safe, and if it cannot, the checked copy runs.
- A `while` without a `Host` becomes `for pass in 0..limit { if not cond { break; } … }`. L16 is the nicer form.

#### L7. Functions without a result, call statements — must-have, ~60 lines

- `fn reset(c: mut Coef) { … }` has no `->`. `return;` is allowed; the end of the body returns.
- `reset(c);` is a statement. Calling a function *with* a result that way stays an error; `drop f(x);` throws the result away on purpose. (`let _ = …` cannot be used: `_` is an ordinary name in v0.7.)
- C: `int ok_fn_reset(ok_st_Coef *ok_p_c)`, without `ok_out`. `host fn` may omit the result too.

#### L8. Constants — must-have, ~140 lines

- `const LANES = 8;`, `const COEF_FLOOR = 1e-10;`, `const NAME = "x";` at file level. `Int` constants may use operators on constants, computed when compiling. A float constant is one literal, optionally negated.
- `const Q48: F32[4] = [0.50979558, 0.60134489, 0.89997622, 2.56291545];`, up to 4,096 elements, used like a read-only buffer.
- Constants can be array dimensions. C: values inline, tables `static const`.

#### L9. Units, private and inline functions — must-have, ~190 lines

- **Problem.** `ok emit` writes the whole program into one C file. Two BreadMix modules that share a helper would define it twice, and three test programs need one object per module (inventory §3).
- **`ok unit [-I DIR]… FILE.ok`** emits only the functions of `FILE.ok`, and prototypes for the functions of other modules that it calls. `-I` adds directories in which `use` looks; the same name in two of them is an error.
- **`private fn`** is `static` in C and invisible to other files, so its name need only be unique in its file.
- **`inline fn`** is copied as `static inline` into every unit that uses it and has no external symbol. Safe, because OkLang has no global variables. Without this, small helpers such as `coef_now` could not be inlined across files.
- **`ok deps`** prints the files a unit depends on, for Make.
- `ok emit` keeps its meaning.

#### L10. Views of C declarations — must-have, ~150 lines

```ok
include "breadmix/bm_ctl.h";
extern const BM_MAX_TRACKS = 64;
extern state bm_ctl_msg {
    frame: U64, type: U16, strip: U16, index: U8, aux: U32,
    value_f: F32 at value.f, value_u: U32 at value.u
}
```

- **`include`** puts the `#include` in the emitted C. **`extern state`** describes a struct that C defines: any subset of its fields, in any order; `at` gives a C member path, for unions and nested structs.
- **Nothing is assumed about layout.** The C uses `p->value.f` directly, and a `_Static_assert` with `_Generic` checks the type of each field and each array size. A wrong or outdated view does not compile. *Measured:* such checks for `bm_ctl_msg` and `bm_mix_io` compile without warnings under GCC 16 and Clang 23 with BreadMix's flags, and a wrong type is rejected. An `_Atomic` field cannot be viewed by accident.
- **Three storage types exist only at this boundary,** so that the checks can be exact on Linux and macOS: `Size` is `size_t`, `Char` is `char` (reads as 0..255), and `Void[]` is a `void *` buffer of bytes. `Char[]` and `Void[]` can be passed as `U8[]`. Enums are viewed as `U32` or `I32`.
- **`extern const`** asserts that the C macro or enumerator has this value.
- **`state Mixer as bm_mixer { … }`** makes the emitted struct the definition of the opaque C type `struct bm_mixer`.

#### L11. Preflight for conversions — must-have, ~100 lines

- `f32(k + i)` with a 64-bit operand cannot use SSE2 or AVX2 vector conversion. *Measured:* a ramp loop took 3.0x (GCC) and 3.9x (Clang) the time of the C.
- The preflight already computes the range of `k + i` at run time. It now also requires that a range under `f32()` or `f64()` fits 32 bits, and the fast copy converts from `int32_t`. *Measured:* 1.15x and 0.99x.
- If the test fails, the checked copy runs, with the same results. New loops only, so older C text does not change.
- Not proposed: overlap tests or `restrict`. *Measured:* no gain at `-O3`.

#### L12. Limits and compatibility tests — must-have, ~90 lines

- Per program: 256 files (was 64), 4,096 functions (1,024), 2,048 records and states. Per file: 512 functions (256). Tables grow on demand.
- `make test-v7`: the C of every v0.2-v0.7 program in the repository, and of random ones, must equal that of the v0.7 compiler. The v0.7 source comes from a reverse patch, as before.

**v0.8 total: about 1,900 lines; `ok.c` grows from 2,861 to about 4,800.**

### 2.2 v0.9: the C boundary

#### L13. `extern fn` and `extern handle` — must-have, ~190 lines

```ok
extern handle bm_file;
extern fn bm_file_pwrite(f: bm_file, data: Void[] len n, n: Size, at: U64) -> I32;

let rc = bm_file_pwrite(f, hdr[0..128], 0);     // n comes from the slice
```

- Calls a C function with its own signature. Today each needs a hand-written `ok_host_` wrapper, and BreadMix has hundreds of such calls.
- Storage types are allowed in the signature: arguments are range-checked (4) and converted, results become `Int`. A `_Generic` check compares the full signature with the C header.
- `data: Void[] len n` passes the pointer, and the compiler fills `n` from the length, so C never gets a count beyond the buffer. `out: mut U8[20]` requires at least 20 elements.
- **`extern handle`** is an opaque C pointer. It can be held in `let` and state fields, passed on, and tested with `is_null(h)`. It cannot be looked into.
- A `Text` result must stay valid until the outermost OkLang call returns; NULL traps 8. A program cannot store `Text` in a state, so that is long enough.
- Trusted like `host fn`, which stays for functions that report failure as a trap.

#### L14. `export fn` — must-have, ~140 lines

```ok
export fn bm_mixer_ramp_frames(m: Mixer, param: U32) -> U32 trap 0 {
    return if param == BM_PARAM_MUTE or param == BM_PARAM_SOLO then m.ramp_fast else m.ramp;
}
```

- Defines the C function `uint32_t bm_mixer_ramp_frames(const bm_mixer *, uint32_t)`. The existing public header is included, so any difference is a C compile error. `include/breadmix/` stays the contract, unchanged.
- On a trap it calls `void ok_trapped(const char *function, int status)`, which the program defines, and returns the value after `trap`.
- OkLang callers use the checked form inside, so a trap still travels through OkLang code.
- Without it, most of the 532 non-static functions outside `src/os/` would each need 4 to 8 lines of C wrapper, 2,000 lines or more (estimate).

#### L15. `defer` — must-have for code that holds locks, ~90 lines

```ok
bm_mutex_lock(a.vlock);
defer bm_mutex_unlock(a.vlock);
```

- Runs when the function ends, **also by a trap**, in reverse order. Without it, a trap in `app.c` would leave a mutex locked and stop the daemon, with a recording running.
- Only at the top level of a function body, and only a call of an `extern fn` without a result. Its arguments are evaluated at the `defer`.
- C: later exits become `goto`. A function without `defer` is unchanged.

**v0.9 total: about 420 lines.**

### 2.3 Nice-to-have

None blocks the port. My order of value:

| ID | What | Why | Lines |
|---|---|---|---|
| L16 | `while C limit N { … }` in any function; traps 11 on pass N+1 | 153 `while` loops; clearer than L6's form, and a runaway loop is reported | 40 |
| L17 | `rt fn`: may call only `rt` functions and `extern fn` marked `rt`; no plain `while` | turns ARCHITECTURE.md §2 rule 3 into a compile error; the C has nothing like it | 30 |
| L18 | `PATH += e;` also `-= *= \|= &=` | paths are long; the index is checked once | 45 |
| L19 | `fmt(buf, "take {} does not exist", take)` | about 360 message sites; checked when compiling, cuts at the buffer's end like `snprintf` | 110 |
| L20 | `ok_trapped` also gets file and line | status 3 alone does not find a bug | 40 |

Recommendation: L17 and L18 with v0.8, the rest with v0.9.

### 2.4 Left out, and why

| ID | Not added | Reason |
|---|---|---|
| X1 | General pointers and references that can be stored | L4 and handles cover every use found; lists become indexes |
| X2 | Generics, overloading of user functions | few cases, large cost |
| X3 | Function values, closures, vtables | the vtables are C contracts (`bm_insert.h`); short C tables call exported functions |
| X4 | Allocation, growing buffers in the language | the C host owns memory; `create`/`destroy` and one `reserve` helper stay in C |
| X5 | Recursion, forward calls | only JSON recurses, 32 deep: an explicit stack does it. Bounded stack use is worth more |
| X6 | Atomics, threads, memory order | `ring.c` and `ctl.c` are small, tested with TSan, and should stay as they are |
| X7 | `try` / catching a trap | a trap is a bug; it ends at the C boundary |
| X8 | Unsigned or narrow integer types in expressions | masks and storage types are enough |
| X9 | SIMD types, `restrict`, fast-math | C compilers vectorise the emitted loops; fast-math would break bit equality |
| X10 | Implicit conversions | same reason as in v0.7 |
| X11 | `switch` / `match`, enums | `if` chains with constants; C compilers make jump tables of them |
| X12 | Inline C | `extern fn` does it without a hole in the checker |

## 3. Port architecture (C)

### 3.1 Decisions

- **A1. Vendor the compiler.** `third_party/oklang/` holds `ok.c`, `LICENSE`, `VERSION`, `SHA256SUMS`, `NOTICE.md`, refreshed by a new OkCore target `make vendor-oklang DEST=…`. Same pattern as `third_party/okcore`. An installed OkCore release was rejected: BreadMix's hard rule 1 is an offline build with only the system toolchain, and a clone would then depend on what a user installed.
- **A2. Build rule.** Build `$(BUILD)/tools/ok-opt` with the host compiler and without sanitizers. Each `src/**/X.ok` becomes `$(BUILD)/gen/…/X.c` by `ok unit`, then one object. Sources by wildcard, dependencies by `ok deps`. Generated C is not committed. A `.c` and a `.ok` in one directory must not share a base name.
- **A3. Generated C is built with `-O3`** (`OKOPT ?= -O3`); C stays at `-O2`. `make san` and `make tsan` set it to `-O1`. All other flags and warnings are the same as for C.
- **A4. Public headers do not change.** In v0.8 a thin C file holds the public functions and calls `ok_fn_…`; in v0.9 `export fn` replaces most of it.
- **A5. Structs.** Public structs stay in C and are viewed with `extern state`. Private ones move to OkLang with `as`.
- **A6. Memory, vtables and registries stay in C**: `create`, `destroy`, page touching (`bm_mem_touch`), the effect vtables, `registry.c`.
- **A7. Threads and atomics stay in C.** The thread loop is C and calls OkLang once per pass, so a trap ends one pass and not the thread. Atomic fields are reached through small `static inline` accessors in a `*_glue.h`.
- **A8. Trap policy.**
  - *Audio thread:* each of the six realtime entry points has a C wrapper. On a trap in the mixer it writes silence for that block and adds one to an atomic counter. The recorder tap runs before the mixer, so the take is not affected. A trap in the recorder counts the block as dropped, which the disk thread already fills with silence.
  - *Other threads:* the function returns `BM_ERR` and logs once.
  - *Tests:* `test_mixer_soak`, `test_integration` and the daemon's exit status fail if the counter is not 0.
- **A9. Same bits.** Each ported module is compared with the C it replaces: same input, equal output bytes. The old C lives in `tests/ref_c/`, linked only into the comparison and benchmark programs, until the last package.
- **A10. One object per module, realtime entry points alone.** Needed by the link-time spies in `test_engine`, `test_automation_replay` and `test_playback_roundtrip`.
- **A11. Tooling.** `check.sh` gets a route for `third_party/oklang` and a `selftest.sh` line; `src/<module>/*.ok` already routes by directory. `make lint` runs `ok check` on every `.ok` file and scans `include` lines for OS headers. `HAVE_RENDER` looks for `src/render/*.c` and must also accept `.ok`, or exports would silently answer `unsupported`.
- **A12. File access goes through `bm_file_*`**, not `read_at`/`write_at`, so the fault hooks of the tests keep working.
- **A13. Platforms.** GCC and Clang for every package. macOS builds the same generated C; the compiler must be built and tested there once in K4. I could not test macOS here.

### 3.2 Per module

Code lines of `src/`. "Moves" is my estimate of C code lines that go away in favour of OkLang.

| Module | Lines | Moves | Verdict | Stays in C |
|---|--:|--:|---|---|
| `fx` | 1,895 | 1,480 | port + thin C | vtables, registry, parameter tables, allocation |
| `mixer` | 1,253 | 1,130 | port + thin C | create/destroy, calls of effect processors |
| `resample` | 649 | 470 | port + host | ring access, seqlock of atomics in `drift.c` |
| `transport` | 239 | 230 | port | — |
| `midi` | 244 | 165 | port + host | mutex, sink callbacks |
| `automation` | 904 | 660 | port + host | queue, thread, atomics |
| `json` | 731 | 540 | port + host | arena, `strtod`, shortest-number printing |
| `recorder` | 1,553 | 1,000 | port + host | ring transactions, atomics, thread |
| `playback` | 1,472 | 930 | port + host | mutex/cond, 92 atomic uses, `qsort` |
| `render` | 744 | 560 | port + host | allocation, processor calls |
| `export` | 992 | 500 | port + host | LAME wrapper, thread, callback tables |
| `arrange` | 2,143 | 1,250 | port + host | two threads, job lists, allocation |
| `session` | 1,725 | 1,300 | port + host | directory listing callbacks, `qsort` |
| `server` | 4,421 | 3,400 | port + host | sockets, poll loop, command table |
| `engine/engine.c` | 813 | 620 | port + thin C | statistics atomics, queue pops |
| `engine/app.c` | 4,893 | 3,430 | port + host, last (gate G2) | locks, threads, allocation, history storage |
| `core` | 967 | 500 | `model.c` port; `util.c` part | `ring.c`, `ctl.c` (lock-free), `bm_log`, `insert.c` calls |
| `backend` | 665 | 290 | signal generators only | clock, thread, `backends.c`, `dummy_midi.c` |
| `daemon` | 477 | 190 | option checks and run logic | `main`, signals, stdout |
| `os/linux/audio/pcm_convert` | 123 | 105 | port | — |
| rest of `os/linux` | 2,386 | 0 | **keep** | ALSA and rawmidi ioctls, poll, realtime device loop |
| `os/macos` | 1,948 | 0 | **keep** | CoreAudio, CoreMIDI, Objective-C, Swift |
| `os/posix` | 852 | 0 | **keep** | threads, signals, files, sockets: the host itself |
| **Total** | **32,089** | **18,750** | **58%** | |

The 2,227 code lines of public headers stay C as well; counted with them, the share is 55%.

### 3.3 Work packages

One package is one coding chat. **Gate for every BreadMix package:** `make check-plan BASE=main`, run its `next:` command to `CHECK PASSED`, with GCC and Clang; bit comparison (A9); `make san`. **Plus `make tsan`** where marked T. **Gate for compiler packages:** `make test`, `test-v5`, `test-v6`, `test-v7`, `fuzz`, for `ok` and `ok-opt`, with both compilers.

| ID | Package | Needs | Lane |
|---|---|---|---|
| K1 | L1, L3, L6, L7, scalar part of L5 and L8, `test-v7` | approval | 1 |
| K2 | L2, L11, arrays of L5, tables of L8 | K1 | 1 |
| K3 | L4, L10 | K2 | 1 |
| K4 | L9, L12, approved nice-to-haves, guide, `vendor-oklang`, macOS build; **freeze v0.8** | K3 | 1 |
| P0 | Build integration with the v0.7 compiler and one tiny unit (`valid_close_code`); A2, A3, A11 | approval | 2 |
| P1 | Benchmark programs, `tests/ref_c/`, C baselines (B1-B4) | P0 | 2 |
| P2 | C only: separate logic from atomics in `drift.c`, `recorder.c`, `playback.c`, `engine.c`; no behaviour change (T) | P1 | 2 |
| P3 | `sha1 base64 utf8 ws` parser, MIDI parser, `pcm_convert`, `meter_frame`, RF64 header and packing, log codec | K4 | 1 |
| P4 | `fx` 1: shared kernels, filter, contour, compressor | K4 | 2 |
| P5 | `resample.c`, `source_fade`, `transport`, mixer kernels | P3 | 1 |
| P6 | `fx` 2: glue, limiter, multiband, fxrack | P4 | 2 |
| **G1** | **Benchmark gate (B6). Go, fix, or stop with a useful v0.8** | P5, P6 | both |
| K5 | L13, L14 | G1 | 1 |
| K6 | L15, approved nice-to-haves, guide; **freeze v0.9** | K5 | 1 |
| P7 | Whole mixer (T) | G1 | 2 |
| P8 | `model.c`, pure part of `util.c` | P7 | 2 |
| P9 | JSON | K6 | 1 |
| P10 | `drift.c`, `engine.c` (T) | K6, P2 | 2 |
| P11 | Recorder, recovery, RF64 I/O (T) | P9 | 1 |
| P12 | Playback, replay log, take files (T) | P10 | 2 |
| P13 | Automation capture, `.mid`, MIDI control (T) | P11 | 1 |
| P14 | Render and export (T) | P12 | 2 |
| P15 | `autoindex`, `peaks` (T) | P13 | 1 |
| P16 | `arrange.c` (T) | P15 | 1 |
| P17 | Session 1: `session_file`, `model_json` | P9, P14 | 2 |
| P18 | Session 2: list, clone, delete, edits, mix; `dirs.c` | P17 | 2 |
| P19 | Server 1: `messages`, both route files | P16 | 1 |
| P20 | Server 2: `conn`, `server`, `http` (T) | P18 | 2 |
| **G2** | **Decide on `app.c` and `commands.c`** from the defects and effort so far | P19, P20 | both |
| P21 | C only: split `app.c` into six files with one private state header (T) | G2 | 1 |
| P22 | `commands.c` 1 | G2 | 2 |
| P23 | `commands.c` 2 | P22 | 2 |
| P24 | `app` 1: transport, takes, the take's mix (T) | P21 | 1 |
| P25 | `app` 2: inserts, history (T) | P21, P23 | 2 |
| P26 | `app` 3: strips, devices, session, MIDI (T) | P24 | 1 |
| P27 | Daemon options, dummy signal generators | P25 | 2 |
| P28 | Whole-daemon benchmark, release gate of docs/TESTING.md, macOS, documentation, remove `tests/ref_c/` | all | 1 |

The compiler packages cannot run in parallel with each other, because all change `ok.c`. Two chats never own the same module at the same time.

## 4. Benchmark plan (D)

### 4.1 What is already measured

Scratch runs on this machine (Core Ultra 9 275HX, one pinned core, 60 rounds, order rotated). "OkLang form" is C written by hand in the shape v0.8 would emit, with status codes, temporaries and preflight. **It is evidence, not a result of a real compiler.** Ratios are medians against today's C at `-O2`; the OkLang form is built at `-O3`. All outputs had the same bits.

| Kernel | C at GCC `-O2` | GCC | Clang |
|---|--:|--:|--:|
| Mixer add, ramp, 256 samples | 34 ns | 1.15 | 0.99 |
| Mixer add, constant gain | 21 ns | 0.99 | 1.32 (noise: a copy of the C gave 1.29) |
| Meter | 60 ns | 1.11 | 0.81 |
| float to 24-bit | 219 ns | 0.71 | 0.76 |
| 24-bit to float | 98 ns | 1.22 | 1.02 |
| State-variable filter | 619 ns | 1.00 | 1.00 |
| Resampler core, 128 frames, 48 taps | 770 ns | 0.98 | 1.22 |

With the OkLang form at GCC `-O2`: ramp 2.49, constant gain 2.24, meter 2.00. That is the reason for A3.

Baselines of the C program, same machine, BreadMix built from a copy with GCC `-O2`:

- One hour of 16 tracks (`breadmixd --backend dummy --mode fast --duration 3600 --tracks 16 --exercise --no-server`): 7.33, 7.34 and 7.32 s.
- `test_mixer_bench` at 48 kHz, 256 frames: 39.8 µs typical, 57.3 µs full, 168.8 µs moving.

### 4.2 Decisions

- **B1. Kernels.** Source fade; PCM conversion (S16, S24, S32); mixer kernels and whole block (`test_mixer_bench`, three loads); resampler; filter, contour, compressor, limiter, fxrack; meter frame; SHA-1, base64, WebSocket unmasking; RF64 packing; peaks; JSON parse and write of a real `session.json` and `state` message; engine block.
- **B2. Method** of `oklang/systems/MEASURE.md`: C, OkLang and a second copy of the C once per round, all six orders in turn, one process, one pinned performance core, about 20 ms per sample, at least 24 rounds. Report the median of per-round ratios with quartiles. The C copy is the noise floor; no claim where the ranges overlap.
- **B3. Two flag sets, both reported.** *Shipped:* C `-O2`, OkLang `-O3`. *Equal:* both `-O3`. GCC and Clang.
- **B4. Whole daemon.** The command above with the C build and the OkLang build in alternating order, 12 pairs: user CPU time, wall time, and xruns and drops, which must be 0. Then a take recorded to disk, compared byte for byte.
- **B5. Correct first.** A kernel is timed only after its outputs match the C bit for bit.
- **B6. Acceptable** (medians, *shipped* flags):

| Item | Accept | Stop and fix |
|---|---|---|
| Audio kernels, geometric mean | ≤ 1.10 | > 1.15 |
| Any single audio kernel | ≤ 1.25 | > 1.25 |
| Mixer block, each load | ≤ 1.10 | > 1.15 |
| Worst block time, 99.9th percentile | ≤ 1.15 | > 1.25 |
| Whole daemon, CPU time | ≤ 1.05 | > 1.10 |
| JSON, bytes, other control code | ≤ 1.30 | > 1.50 |
| Size of `breadmixd` | ≤ 1.4 | report only |

Between the two columns, the reviewers decide.

- **B7. Slow path.** Also time the kernels with a preflight that fails, to know the worst realtime case. It is bounded, but can be several times slower.

## 5. Risks and open questions (E)

### 5.1 Honest expectations

- **Share.** 18,750 of 32,089 code lines of `src/`, 58%. If G2 says no to `app.c` and `commands.c`, about 43%. If only v0.8 is done, about 13%. The inventory gives an independent bound: 13,300 lines (41%) sit in functions that touch no host service, and 26,300 (82%) are in files with some portable logic.
- **What stays.** About 13,300 code lines of C, Objective-C and Swift, plus the public headers. "Only what must stay C" is met by function, not by file: most modules keep a C file of 50 to 400 lines.
- **Effort.** 35 chats: 6 for the compiler, 29 for BreadMix. I expect 20 to 45 minutes of run time each, so 12 to 26 hours in total and about 7 to 15 hours elapsed with two workers. Waiting for reviews and decisions comes on top. This is an estimate from the amount of code and the test times, not from a trial; P3 and P4 will show whether it holds.
- **Benefit.** Checked arithmetic and bounds in the realtime path, enforced realtime rules (L17), and a real workload for the language. Not speed: parity is the goal. BreadMix is tested and works, so every ported line is also a chance to break it.

### 5.2 Risks

| Risk | Answer |
|---|---|
| Real emitted C is slower than my hand-written form | G1 comes before v0.9 and before any large module |
| L4 is the largest and least proven change | K3 alone; random tests against a model; review of K3 before K4 |
| The language turns into "C with checks" | X1-X12 are part of this approval; each later addition needs a new proposal |
| `extern` declarations are trusted | types are checked by the C compiler; lengths come from the buffer (L13) |
| A trap in a rare realtime case | A8, and soak tests that fail on any trap |
| Lock held after a trap | L15; no lock-holding code is ported before K6 |
| Subtle float differences (contraction, `min`/`max` of NaN) | one operation per statement, `-ffp-contract=off`, bit comparison (A9) |
| Two languages make debugging harder | generated C is readable; L20 |
| `ok.c` almost doubles, about 5,500 lines at the end | still one file without dependencies; Q5 |

### 5.3 Questions for the reviewers

- **Q1.** `U64` reads as a signed `Int` with the same bits (L2). The alternative is to trap from 2^63 on, which would break `BM_FRAME_NOW`. Agreed?
- **Q2.** Is the "no slice and its owner in one call" rule (L4.7) strict enough and easy enough to understand?
- **Q3.** `ref` (L4.5) is the only new kind of name that refers to memory. Keep it, or accept long paths and more helper functions?
- **Q4.** `mut` marks writable parameters, but `Bytes` and `Samples` stay writable without it. Acceptable for compatibility?
- **Q5.** Should `ok.c` be split into several files before v0.8? I propose no: one file is easy to vendor.
- **Q6.** Should L17 (`rt fn`) be a must-have? It is cheap and is the strongest argument for OkLang in this code.
- **Q7 (for the owner).** Is about 58% acceptable as "almost all"? Reaching about 65% would mean moving logic out of the ALSA backend as well, with real sound cards to test.

## 6. Decision list

| ID | Decision | Class | Stage |
|---|---|---|---|
| L1 | `F32`, `F64`, conversions, math built-ins | must | 0.8 |
| L2 | Typed buffers, `mut`, slices, `bytes`/`text` | must | 0.8 |
| L3 | Bit operators, hex, `wrap_add`, `wrap_mul` | must | 0.8 |
| L4 | `state`, paths, `ref`, buffer fields | must | 0.8 |
| L5 | `var` of all scalars, local arrays and states | must | 0.8 |
| L6 | `break`, `continue` | must | 0.8 |
| L7 | Functions without a result, call statements, `drop` | must | 0.8 |
| L8 | Constants and constant tables | must | 0.8 |
| L9 | `ok unit`, `private`, `inline`, `-I`, `ok deps` | must | 0.8 |
| L10 | `include`, `extern const`, `extern state`, `state … as` | must | 0.8 |
| L11 | Preflight proves 32-bit range under `f32()`/`f64()` | must | 0.8 |
| L12 | Higher limits, compatibility tests | must | 0.8 |
| L13 | `extern fn`, `extern handle` | must | 0.9 |
| L14 | `export fn` with a natural C signature, trap hook | must | 0.9 |
| L15 | `defer` | must (locks) | 0.9 |
| L16-L20 | `while … limit`, `rt fn`, `+=`, `fmt`, trap location | nice | 0.8/0.9 |
| X1-X12 | Left out | rejected | — |
| A1-A13 | Vendored compiler, unit builds at `-O3`, headers unchanged, C keeps memory/threads/atomics, trap policy, same bits | — | — |
| B1-B7 | Kernels, paired method, two flag sets, thresholds | — | — |
| G1, G2 | Benchmark gate after P6; decision on `app.c` after P20 | — | — |
