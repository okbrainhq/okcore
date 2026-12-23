# Review of `plan/oklang-proposal-v1.md` — Fable (expert reviewer)

## Verdict: APPROVE WITH REQUIRED CHANGES

The direction is right and I want it to go ahead: two stages, a small language (X1–X12), C keeps memory, threads, atomics and vtables, `-O3` for generated C, the same bits as the proof of correctness, and gates before the expensive parts. Nothing below asks for a different design.

It cannot start as written, for five reasons. Each is fixed by editing the proposal; none needs new research.

1. **Four holes in "traps or is defined for every input"**, all reachable from OkLang code alone: the dangling-slice rule fails when two parameters name the same state (R1); the preflight may treat a state field as fixed while a buffer store changes it (R2); `text(b)` can lose its final 0 while a callee holds the `Text` (R3); a view of a C union can turn an integer into a handle, and the `_Generic` check as described does not reject `_Atomic` fields (R5).
2. **The C boundary is not fully defined**: public functions are called with `NULL` by the tests today (R6), and ranges that cross units break under the link-time spies (R8).
3. **G1 does not test the riskiest part.** The kernels use plain buffers; `state` (L4) first carries load in the whole mixer, which is planned *after* G1. And the first measurement of real emitted C comes only after all of v0.8 is built (R15).
4. **The benchmark thresholds are below the noise the proposal itself reports** ("a copy of the C gave 1.29", §4.1) (R17).
5. **The compiler is about twice as much work as estimated**, so several packages are too big for one chat (R13, R14).

Compiler work (K0 on) can start once R1–R9 and R13–R17 are in the proposal. R11 and R12 must be in before P0 and P1 start, and R10 before K6.

### What I checked, and how

- Read all of `oklang/src/ok.c` (2,861 lines, sha256 `9353800b…` as stated), `GUIDE.md`, `README.md`, `systems/MEASURE.md`, the test layout; BreadMix at `ce99fa9`: `Makefile`, `AGENTS.md`, `docs/ARCHITECTURE.md` §2 and §14, `docs/TESTING.md`, and the source places cited below.
- Scratch experiments under `/tmp/fable-rev` only, GCC 16.2.1 and Clang 23.1.5, one pinned core. Nothing in either repository was changed or built into.

| Claim in the proposal | Result |
|---|---|
| `_Generic` checks reject a wrong type; "an `_Atomic` field cannot be viewed by accident" (L10) | **Only in address form.** `_Generic(p->a, uint32_t: 1, default: 0)` gives 1 for an `_Atomic uint32_t`, with both compilers. `_Generic(&p->a, uint32_t *: 1, default: 0)` gives 0. See R5 |
| "five uses in `src/fx`" of `fmin`/`fmax` (L1) | 13 calls on 10 lines: `contour.c:34,61`, `contour_spectrum.h:44,46,47,98,102`, `fxrack.c:195,200,207`. All keep their result with the proposed `min`/`max` as long as the possibly-NaN operand is second or cannot be NaN; `contour.c:34` has it first, but `fx.c:124` keeps NaN out |
| No implicit conversions fits the code (L1) | **Confirmed.** `-Wdouble-promotion -Wfloat-conversion` over all portable `.c` files: one site (`contour_spectrum.h:38`) |
| `round_sat` semantics (L1) | **Confirmed** against `bm_float_to_s24`/`_s16` (`bm_types.h:260-279`) and `float_to_s32` (`pcm_convert.c:74-80`): NaN and small give the low end, exactly as proposed |
| u32 code needs no unsigned type (L3, X8) | **Confirmed for SHA-1.** `sha1.c` `block()` rewritten in the 64-bit checked form (`__builtin_add_overflow`, checked `<<`, masks), `-O3`, against the C at `-O2`: 0.79 (GCC), 1.17 (Clang); C-copy floor 1.00 |
| Emitted C compiles with BreadMix's flags | `#pragma STDC FP_CONTRACT OFF` gives `-Wunknown-pragmas` with GCC (fatal under `-Werror`); `_Static_assert(BM_FRAME_NOW == -1, …)` gives `-Wsign-compare`. Both need care, see R5, R7 |
| L4 is about 420 lines, L1 about 320 | v0.6 (flat, immutable `Int`/`Bool` records and `ok header`) added 401 lines to `ok.c`; v0.7 (`use`, `host fn`, `while`) added 348 (counted from the two reverse patches in `tests/`). See R14 |
| Compiler gate | `make test` 131 s; `ok-opt` + `test-v6` + `test-v5` 123 s; `fuzz` on top; for one C compiler. BreadMix `make san` / `make tsan` are "several minutes each" (`docs/TESTING.md:17`) |

## Verdict per decision

| ID | Verdict | Change required |
|---|---|---|
| L1 | approve-with-change | R7: add `round` and `is_nan`; literal rounding rule; document NaN order of `min`/`max`; pragma only for Clang |
| L2 | approve-with-change | R3: restrict `text(b)` |
| L3 | approve | — (S2) |
| L4 | approve-with-change | R1 (slice rule by type, plus a stated duty of C), R2 (no state field is fixed for the preflight), R4 (NULL, `mut` of buffer fields, `clear`, `len`, `extern state` as field) |
| L5 | approve | — (S3) |
| L6, L7, L8 | approve | — |
| L9 | approve-with-change | R8: no ranges across units; `ok header` per unit |
| L10 | approve-with-change | R5: address form; overlap asserts; one view per C type; cast in `extern const` |
| L11 | approve | — |
| L12 | approve-with-change | R13: `test-v7` comes with K0 and compares with a stored copy of the v0.7 source |
| L13 | approve-with-change | R15: moves to v0.8; R1 and R3 state what C must not do; R8 makes it the call between modules |
| L14 | approve-with-change | R6: NULL state arguments; R8: spied functions |
| L15 | approve | — |
| L16, L18 | approve (nice-to-have, as proposed) | — |
| L17 | approve-with-change | R9: must-have in v0.8 |
| L19 | approve-with-change | R10: must-have in v0.9 with real format coverage, or name the sites that stay C |
| L20 | approve-with-change | R9: must-have in v0.8, mechanism stated |
| X1–X12 | approve, all twelve | — |
| A1 | approve | — |
| A2 | approve-with-change | R8: generated headers in the build rule; R7: the build, not the file, guarantees `-ffp-contract=off` for GCC |
| A3, A4, A5, A6, A7 | approve | — (S5 for A7) |
| A8 | approve-with-change | R11: all six entry points, processors, `ok_trapped` on the audio thread, visibility, a trap in every block |
| A9 | approve-with-change | R12: how reference C and port link together; what inputs are compared |
| A10 | approve-with-change | R8: spied entry points are called by their C names |
| A11, A12 | approve | — |
| A13 | approve-with-change | R16: macOS at G1, not only at K4 and P28 |
| B1 | approve-with-change | R17: one cold-cache measurement of the mixer block |
| B2 | approve-with-change | R17: control code layout; a kernel enters the gate only with a tight C-copy floor |
| B3, B4, B5, B7 | approve | — |
| B6 | approve-with-change | R15: say which rows are measured at which gate; R17: define the 99.9th percentile row |
| G1 | approve-with-change | R15: add G0 after K2; the whole mixer before G1 |
| G2 | approve | — (S6) |

## Required changes

### Language soundness

**R1 — L4.7, L4.8, Q2: decide the no-dangling-slice rule by type, and state what C may do.**

- *The hole.* L4.8 allows two parameters to name the same place. Then `fn f(a: mut Mixer, b: mut Mixer) { g(a.mem[0..n], b); }` passes the path comparison (roots `a` and `b` differ), `g` calls the C `reserve(b)`, and the slice of `a.mem` points at freed memory. A handle or `Host` that C resolves to the same object does the same.
- *Replace L4.7 with:* "A call cannot receive a buffer taken from a buffer field that is declared in state type `S` (directly, as a slice, or through `bytes`/`text`) together with a `mut` argument whose type is `S`, contains `S` as a field, array element or buffer element, or is a `mut` buffer of such states."
- *Add to L13 and to host functions:* "C code may free or move the memory of a buffer field only inside a call that received the state owning it as an explicit `mut` state argument. It never does so through a `Host`, a handle, or a pointer that it kept."
- *Add:* "The pointer and length of a buffer field are read from the state at every access and at every call that passes it. They are never kept across a statement."
- I checked the real mixer against the new rule: `path_add(m->msum[s], m->tout[s], &t->to_mst, n)`, `meter_acc(&t->out[s], m->tout[s], n)` and `track_input(t, io->track_in[d], …)` (`mixer.c:1386-1493`) are allowed, `chain_run(m, &b->chain, m->bsum[k], …)` (`:1440`) is refused by the old and the new rule alike. It is not stricter than the path rule on this code.

**R2 — L4 "Preflight": no state field counts as known inside a loop.**

- *The hole.* The proposal lets a field count as fixed unless the loop "assigns through a state" or calls certain functions. But a fixed array inside a state can be passed as an ordinary buffer (L4.4), and an array of states as `mut T[]` (L2). A store through that buffer changes the field without assigning through a state. The preflight's proof (`ok.c:1894-1903`) rests on names and lengths that a loop cannot change; `prove_index` (`ok.c:2001-2012`) tests against `ok_n_NAME`, a by-value parameter. A field has neither property, and a wrong fast copy is an out-of-bounds access in C.
- *Replace the paragraph with:* "Inside a loop, a state field has only the range of its storage type, and an index into a buffer field stays checked. For a fast loop, copy the fields to `let` before the loop and pass buffer fields to a function as arguments; there they are ordinary buffers." Put this idiom in the guide. This also removes code from L4.

**R3 — L2: `text(b)`.**

- *The hole.* `g(text(b), b)` or `g(text(m.name), m)`: the callee stores over the final 0 and then compares the `Text`. `==` on `Text` is emitted as `strcmp` (`ok.c:2432`), which reads past the buffer.
- *Rule:* "`text(b)` is allowed (a) as an operand of `==` and `!=`, (b) as an argument of an `extern fn` or `host fn`, which must not change that memory while the outer OkLang call runs, (c) as an argument of a function that has no `mut` buffer parameter with 8-bit elements (`U8 I8 Char Void`) and no `mut` state parameter."

**R4 — L4.2, L4.4, L4.6: buffer fields, as the real structs need them.**

1. *NULL is checked at run time.* The length in use is `pointer ? FIELD : 0`; a negative length counts as 0; `is_null(place)` works on a buffer field. `bm_mix_io.track_in[slot][ch]` is `NULL` while `nframes > 0` ("that channel is silent this block", `bm_mixer.h:107-112`), and so are `out_left`, `out_right` and `bus_out`.
2. *Whether elements can be stored comes from the field's `mut`, not from the root.* `void bm_mixer_rt_process(bm_mixer *m, const bm_mix_io *io)` (`bm_mixer.h:230`) writes through `io->out_left`. If a store needed a `mut` root, the exported signature could not equal the header, which A4 freezes.
3. `clear(place)` and `dst = src` are compile errors when the state contains a buffer field. L4.6 says this for the copy only.
4. The field named by `len` cannot be assigned in OkLang. `len` may also name a constant or a field of a nested state (`len cfg.block_frames`): the mixer's scratch pointers are sized by `cfg` (`mixer.c:432,466-473`).
5. An `extern state` can be the type of a field or of an array element of a `state`: `struct bm_mixer` embeds `bm_mixer_config`, `bm_insert_chain`, `bm_insert_pool` and `bm_ctl_msg pend[]` (`mixer.c:432-456`).

**R5 — L10: make the checks do what the text promises.**

1. *Address form.* Emit `_Static_assert(_Generic(&((struct T *)0)->PATH, FIELDTYPE *: 1, default: 0), …)`. Measured with both compilers: the value form accepts `_Atomic uint32_t`, `const float` and `volatile uint32_t` as the plain type, loses array sizes, and GCC and Clang disagree on bit-fields. The address form rejects `_Atomic`, `volatile` and bit-fields, needs `const T *` for a `const` member (so that field is read-only in the view), and checks `float (*)[8]` exactly. A read-only buffer field accepts `T **` and `const T **`.
2. *No overlap for fields that must not be forged.* `bm_ctl_msg` has `union { void *ptr; uint64_t u64; } data` (`bm_ctl.h:268-271`). A view that names both lets OkLang store an integer and read a handle. For every field that is a handle, a buffer field, the `len` field of one, or a `Bool`, emit a `_Static_assert` on `offsetof` and `sizeof` that it overlaps no other field of the view. `offsetof(struct s, data.ptr)` compiles under `-Wpedantic -Werror` with both compilers (measured).
3. *One view per C type in a program.* Units are compiled separately and cannot check each other. `make lint` (A11) rejects the same `extern state NAME` in two `.ok` files; it lives in one shared module.
4. *`extern const`* compares after a cast: `(int64_t)(BM_FRAME_NOW) == INT64_C(-1)`. Without it GCC reports `-Wsign-compare` (measured; `BM_FRAME_NOW` is `UINT64_MAX`, `bm_types.h:46`).

**R6 — L14: `NULL` state arguments of an `export fn`.**

- "Never NULL" (L4.3) does not hold at the C boundary. The tests pass `NULL` as first argument at 41 call sites (pattern count, without `destroy` and `free`): `bm_json_len`, `bm_json_int`, `bm_json_at`, `bm_json_typeof`, `bm_json_strn`, `bm_replay_log_tell`, `bm_render_take_length`, `bm_fx_sidechain` and others. That is part of the contract today.
- *Rule:* "An `export fn` tests every state argument for `NULL` first. By default `NULL` is a trap with the new status 12 `OK_NULL`. With `null VALUE` after `trap VALUE`, the function returns `VALUE` and does not call `ok_trapped`." (A handle may be null; that is already `is_null`.)

**R7 — L1: what bit equality needs.**

1. Add `round(x)`: C `roundf`/`round`, half away from zero, float result. `model.c:494` uses `roundf`; `round_even` is another function. Add `is_nan(x)`: `isnan` is used 8 times and NaN is a sentinel in `autoindex.c`.
2. *Literals.* "A literal or constant used as `F32` is converted from its decimal text directly to binary32, as C does for `0.1f`; as `F64`, to binary64. `f32(0.1)` is the twice-rounded C `(float)0.1`. The C shows the value exactly (hexadecimal float, or 9 and 17 digits). A literal outside the type's range is a compile error." Both C forms occur in BreadMix, and they differ in the last bit for some values.
3. *`min`/`max`.* Keep the definition: it is one `minss`, while C's `fminf` is a library call without fast-math. Add to the guide: "NaN in `b` gives `a`; NaN in `a` gives NaN: put the operand that can be NaN second." Correct "five uses" to the list in the table above.
4. *Contraction.* Emit the pragma inside `#ifdef __clang__`. Say plainly that for GCC nothing in the file can check `-ffp-contract=off`; A2 must pass it to every generated object, and the Makefile must fail if `OKOPT` or `CFLAGS` contain `-ffast-math` or `-ffp-contract=fast`.
5. *Tests.* The Python model can predict `+ - * /`, `sqrt` and the conversions for binary32, but not `sinf`, `powf` and the other library functions. Those are compared with a C program that calls the same function.

**R8 — L9, L14, A10: what crosses a unit.**

1. *No ranges across units.* `ok-opt` gives a call the range of the callee's result (`ok.c:1410`), also across modules. With `ok unit`, an object that is not rebuilt, or a function replaced at link time, makes an unchecked store wrong. Rule: "The range of a result is used only inside the unit that defines the function, and for `inline fn`. A call into another unit can give any `Int`."
2. *The call between modules.* "Between BreadMix modules, OkLang code calls the public C function through `extern fn`. `use` is for the files of one module, and for shared modules that hold only constants, views and `inline fn`." Reason: `tests/test_engine.c:87-190` defines `bm_mixer_rt_apply`, `bm_mixer_rt_process`, `bm_mixer_rt_collect_meters`, `bm_recorder_rt_write`, `bm_automation_rt_capture` and `bm_playback_rt_read` itself. If `engine.ok` called the checked form `ok_fn_bm_mixer_rt_process` (L14, "OkLang callers use the checked form inside"), the linker would pull in the mixer's object and report duplicate symbols. It also keeps modules as separate as they are in C, which the two parallel lanes rely on.
3. *Headers.* `ok header` works per unit and emits the `state … as` struct definitions and the `ok_fn_` prototypes that the C glue includes. A2 names the rule: generated headers are made before any C object that includes them, with dependencies from `ok deps`.

**R9 — L17 and L20 become must-have in v0.8.**

- *L20.* A8 turns a trap into a counter. Status 3 from a 1,250-line mixer does not find the bug. The proposal must state the mechanism: no global or thread-local variable, no cost on the path without a trap, and v0.2–v0.7 output unchanged (for example, units only: the returned `int` carries a site number next to the status, and a `static const` table in the unit gives file and line to `ok_trapped`).
- *L17.* See Q6. It needs `rt` on `extern fn`, so it lands with L13 (R15).

**R10 — L19: formatted text is needed, and `{}` alone is not enough.**

- `bm_log` is variadic, so an `extern fn` cannot call it. The portable code has 69 `bm_log(` calls and 83 `snprintf` calls. Among their conversions: `%04u` (14), `%02d` (5), `%.1f` (5), `%04x`, `%.*g`, `%.6g`, `%+.1f`, `%-24s`, `%.*s`. Several produce file names and JSON that tests compare.
- Either L19 is a must-have of K6 with: `{}` for `Int`, `Bool`, `Text` and a `U8[]` up to its 0; width and zero padding; hexadecimal; and floats with fixed precision, defined as the bytes that C `snprintf` gives for `%.Nf`. Or §3.2 lists these sites as staying in C and lowers "Moves" for `server`, `session` and `app.c`.

### Architecture

**R11 — A8: complete the trap policy.**

1. *One row per realtime entry point,* not only the mixer and the recorder: `bm_mixer_rt_apply` (the message is dropped and counted; the pending list stays consistent), `bm_mixer_rt_collect_meters` (snapshot cleared), `bm_playback_rt_read` (block silent), `bm_automation_rt_capture` (event dropped and counted), `bm_recorder_rt_write` (OkLang never runs between the start and the commit of a ring transaction unless the C wrapper can abort it; a trap aborts).
2. *A trap inside an insert processor.* The mixer calls processors through a C table (`bm_insert.h:62-110`). The C trampoline clears that processor's output (or bypasses it) and counts; the mixer continues.
3. *`ok_trapped` on the audio thread* only increments relaxed atomics and stores function, site and status. It does not log. A non-realtime thread logs once.
4. *Visible outside tests.* `bm_engine_stats` is in a frozen header (`bm_engine.h:46-51`), so add an accessor in a new header, and show the count in the status message. A daemon that plays silence without saying why is worse than one that crashes.
5. *A trap in every block.* A deterministic bug traps again on the next block. Say what happens: the output stays silent, recording continues, and the state "mixer fault" is reported; nothing resets by itself. (Or another rule; but one must be written.)

**R12 — A9: the comparison itself.**

1. *Linking.* The reference C and the port define the same `bm_*` symbols, and B2 wants both in one process. P1 defines the mechanism: reference objects are compiled with a generated prefix header (`-include ref_names.h`, one `#define bm_x ref_bm_x` per non-static symbol). No `objcopy`: macOS does not have it.
2. *Inputs.* For each ported unit, a seeded random comparison beyond the existing tests: NaN, both infinities, denormals, both zeros, extreme values, lengths from 0, odd strides and offsets, and for stateful code several block sizes over the same stream.
3. *Drift.* While a module is being ported, its C in `main` is frozen, or `tests/ref_c/` is refreshed with every change. Say which.

### Work packages and gates

**R13 — K0 before K1: refactor `ok.c` with identical output.**

- v0.7 keys everything on names: `E_INDEX` holds a buffer *name* (`ok.c:343`), `E_FIELD` is `NAME.FIELD` and `parse_primary` rejects a second `.` (`ok.c:721-727`, `1415-1425`), types are a small enum with records appended (`ok.c:278-280`), the preflight tests `ok_n_NAME` (`ok.c:2001-2012`), and nine places write an early `return` (`ok.c:2246-2549`).
- K0 introduces a type table, place expressions, one function that writes a trap exit (L15 and L20 both need it), and tables that grow. Gate: the C of every existing program and of random ones is byte for byte the same, from `ok` and `ok-opt`. That gate *is* `test-v7`, so it lands here.
- Keep the v0.7 source as a file (`tests/v8/ok-v7.c`), not as a reverse patch: after K0 the patch would be as long as the compiler.

**R14 — Re-size the compiler packages.**

- Evidence: flat immutable records cost 401 lines, modules and host functions 348; the tests are 1.7 times the compiler (4,988 lines of shell and Python for 2,861 of C). L4 with nested arrays, paths, `ref`, buffer fields, copies, the slice rule and a model in Python will not fit in 420. Plan for 3,500 to 4,500 added lines in v0.8, and a compiler of 7,000 lines or more after v0.9.
- Split: **K1a** L3, L6, L7, scalar L5 and L8. **K1b** L1. **K2** L2, L11, local arrays, tables. **K3a** L4 without buffer fields and `ref`. **K3b** buffer fields, `ref`, R1, R2. **K3c** L10. **K3d** L13. **K4a** L9, L12, R8. **K4b** L17, L18, L20. **K4c** vendor target, macOS, freeze. Guide text and tests belong to the chat that adds the feature, not to K4.
- **P2** is four of the most delicate concurrent files in one chat. Split it per file: `drift.c`, `recorder.c`, `playback.c`, `engine.c`, each with `make tsan`.
- Correct §5.1: the compiler gate alone is about 5 minutes per C compiler, and `make san` plus `make tsan` with two compilers are "several minutes each". "20 to 45 minutes" per chat is not realistic for K and T packages; plan 1 to 3 hours.

**R15 — Gates.**

1. **G0 after K2.** `source_fade`, `pcm_convert` and the six mixer kernels (`mixer.c:166-213`) need only L1–L3, L11 and buffers. Port them with the real compiler and run B1/B2 on them, with the stop rule of B6. Lane 2 has P0 and P1 ready by then. This tests the proposal's central measured claim on real emitted C before L4, L9, L10 and L13 are built.
2. **L13 moves to v0.8 (K3d).** The mixer calls processors and the engine pops queues; R8 makes `extern fn` the call between modules. Without it, the v0.8 ports need hand-written `host fn` wrappers that v0.9 throws away. `export fn` and `defer` stay in v0.9.
3. **The whole mixer (P7) comes before G1.** L4 is "the largest and least proven change" (§5.2), and no kernel exercises it. The B6 row "Mixer block, each load" cannot be measured at G1 as the plan stands.
4. **B6 says where each row is measured:** audio kernels at G0 and G1; mixer block and whole-daemon CPU time at G1; JSON and other control code after P9; everything again at P28.

**R16 — What the plan does not say.**

1. *Where the work lands and how it is undone.* State one rule, for example: all port packages merge into an integration branch; `main` receives it after G1, then after each later stage; if G1 says stop, `main` is untouched and v0.8 stays in OkCore.
2. *A8 has no package.* `ok_trapped`, the counters, the accessor and the test hooks land in P0, before the first realtime port.
3. *Hard rule 1* reads "C11 core" (`docs/ARCHITECTURE.md:58`), and §14 rule 6 describes the spies in terms of C files. The owner approves the new wording as part of P0; otherwise every package breaks the project's own rule.
4. *macOS at G1,* or a written waiver from the owner. On LP64 Linux `size_t` and `uint64_t` are the same type, so a `U64` view of a `size_t` field compiles there (measured) and fails on macOS. Finding that at P28 is late.

### Benchmarks

**R17 — B1, B2, B6.**

1. *Code layout.* §4.1 reports 1.32 for a kernel and adds "a copy of the C gave 1.29". The same code at another address differs by more than the thresholds 1.10 and 1.25. Add to B2: each kernel runs at a realistic size (at least one block of 256 frames, about 1 µs or more per call) and in at least three link layouts (object order changed); **a kernel enters the gate only if its C-copy/C ratio is within 0.97 to 1.03 in every layout**; otherwise the benchmark is fixed first.
2. *The row "Worst block time, 99.9th percentile"* names no program and no floor. Define it (which binary, at least 10^6 blocks, an isolated core, a C against C run as the floor, the same "no claim where ranges overlap"), or remove it.
3. *Cold code.* The callback runs every 5.3 ms, not in a hot loop, and every fast loop exists twice in the emitted C. Add one measurement of the mixer block with cache-evicting work between blocks, for C and OkLang.

## Suggestions

- **S1. `copy(dst, src)` and `fill(dst, value)`** as built-ins on typed buffers, with `memmove` semantics. 52 portable files use `memcpy`, `memset` or `memmove`; `resample.c:249,259` move within one buffer. Loops work, but they depend on the C compiler recognising them.
- **S2. `lsr(a, n)`, and hexadecimal literals up to `0xFFFFFFFFFFFFFFFF` as bit patterns.** `app.c:1131-1139` uses `0x9E3779B97F4A7C15`, `0xBF58476D1CE4E5B9` and `0x94D049BB133111EB`, all above the largest `Int`, and `z >> 30` there is a logical shift; `>>` keeps the sign. Also note in the guide that a u32 product needs `wrap_mul(a, b) & 0xFFFFFFFF` (`autolog.c:166-169`: `0xFFFFFFFF * 0x9E3779B1` does not fit `Int`).
- **S3. Warn about a local array declared inside a loop.** `resample.c:237` declares `float h[BM_RESAMPLE_MAX_TAPS]` per output frame (the proposal cites `:225`). With L5's zeroing, that shape took 1.17 to 1.30 times the C (GCC and Clang, `-O2` and `-O3`); declared once before the loop, 0.88 to 1.08.
- **S4. `ok unit --report`**: per `rt fn`, the loops without a fast copy and the checks that remain, and the largest stack use of its call chain. `test_rt_faults` then has a number to compare.
- **S5. A ground rule on threads** in §2.0 and the guide: "While a call runs, no other thread writes memory that the call can reach through a state or a buffer. Shared fields are read and written through C accessors." The emitted C reads a buffer field's length and pointer separately.
- **S6. G2 starts from "no".** `app.c` and `commands.c` gain least from checked arithmetic and cost most: about 21 of the about 65 functions in `app.c` that lock have more than one lock/unlock pair (pattern count) and must be cut up for `defer`. Port them only if P17–P20 went without defects.
- **S7. A second kind of core.** Pin the kernels to an efficiency core of the same machine as well, and run them once on Apple silicon at G1.
- **S8. Split P3** into bytes (`sha1 base64 utf8 ws`, MIDI parser) and codecs (`pcm_convert`, `meter_frame`, RF64 header, log codec).
- **S9. Small clarifications:** a `Size` value from 2^63 on traps 4 when read; what `max(…)` means in a file that does not `use` the module with a user function `max`; `ok check` notes `Bytes`/`Samples` on a parameter that is never stored to.
- **S10. §3.2 is optimistic in two places.** The mixer walks `chain.head … ->next` (`mixer.c:512,562,1423`), a linked list in a public struct, so all chain handling stays in C behind accessors. And output buffers alias by contract ("several buses and the master may share a buffer", `bm_mixer.h:123-125`), which confirms X9 (no `restrict`) and R2. My estimate of the final share is 45 to 50% of `src/`, at the low end of the proposal's own range.

## Answers to the questions

- **Q1 (`U64` reads as signed).** Agreed. The code always tests for `BM_FRAME_NOW` before it orders frames (`mixer.c:1205`, `engine.c:604,856`), so the port keeps its meaning. Conditions: the guide says that `<`, `/`, `>>` and `f64()` treat such a value as negative, and R5.4.
- **Q2 (is L4.7 strict enough).** No: see R1. The rule by type is also easier to explain: "not a buffer of a state together with that kind of state as `mut`".
- **Q3 (`ref`).** Keep it. It checks an index once, keeps paths readable, and cannot break memory safety: a state holds nothing that OkLang can retarget except buffer fields, which `ref` cannot pass through.
- **Q4 (`Bytes`/`Samples` writable without `mut`).** Acceptable, as aliases of `mut U8[]` and `mut I16[]`. New code uses `U8[]` and `mut U8[]` (S9).
- **Q5 (split `ok.c`).** No. One file is what makes vendoring and the old-compiler tests simple. Do K0 instead (R13).
- **Q6 (`rt fn` as must-have).** Yes, in v0.8 (R9). It is cheap and it is the one guarantee here that the C cannot give. `rt` on an `extern fn` is a promise by C, like its types.
- **Q7 (for the owner).** My recommendation: do not set a percentage. Set the goal as "the realtime path, the codecs, the parsers and the state machines are in OkLang" (through P16, about 40 to 45%), and decide the control plane at G2 on defects found, not on share. Do not move logic out of the ALSA backend: it can only be tested on real sound cards, and it is where a regression costs a take.
