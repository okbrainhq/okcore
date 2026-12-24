# Review of `plan/port-waves-after-K3d.md` — Fable (expert reviewer)

## Verdict: APPROVE WITH REQUIRED CHANGES

Ports may start after K3d with stand-ins. The plan's central claim holds: after K3d nothing a port needs is missing from the language, with **one exception the plan does not name** (a small function shared by several modules, R3). The twelve required changes are in section 6. None changes the owner's decision; most make a stand-in mechanical where the plan leaves it to care.

Every statement below is marked **(tested)**, **(read)** or **(reasoned)**.

### What I tested

Scratch only, under `/var/tmp/fable-review-pw`, removed afterwards. Nothing in a repository was changed. Compiler of K3c (`db2a898`, `ok.c` sha256 `a6da6693…`) and the vendored one (`8996cfc4…`, K3a with K2d); BreadMix `oklang-port` `0b128da` from `git archive`; GCC 16.2.1, Clang 23.1.5. **No timing was done.**

| # | Test | Result |
|---|---|---|
| T1 | Two files that `use` one file with functions, translated one by one, linked | "multiple definition of `ok_fn_fxk_slot`": as the plan says |
| T2 | A root file with only `use` lines | **Refused:** "expected 'fn' but found end of file". A root needs a function; the plan does not say so |
| T3 | The same root with one function | One C file; no warning with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror`, `-O3`, both compilers; right results; `ok header` works for each member; three generated headers in one C file compile |
| T4 | Ranges in the group | `ok-opt` drops **all 3** index tests on `f.z[k]`, where `k` is the result of a function in another file (plain `ok` has 3). So ranges cross files inside a group |
| T5 | Inlining in the group | GCC and Clang at `-O3` inline both shared functions into their caller; no call is left |
| T6 | A file with only declarations | `check`, `emit` and `header` refuse it alone, with both compilers |
| T7 | The group and a shared declaration file (state, table, constant) with the **vendored** compiler | Links and runs right. So PREP can be tested before K3d exists |
| T8 | `nm -u` of five generated objects (three of `src/`, two benchmark files, one of mine with `sin tanh sqrt exp2 pow copy fill`), both compilers | Only `memset`, `memmove`, `__stack_chk_fail`, `exp2f`, `powf`, `sin`, `tanhf`. A sanitizer build adds 15 `__asan_`/`__ubsan_` names |
| T9 | `while` in a function without a `Host` | Refused |
| T10 | What `extern fn` of a `static inline` C function has to emit: `_Static_assert(_Generic(&bm_db_to_gain, float (*)(float): 1, default: 0), …)`, the same for `bm_fade_gain_after` and `bm_param_is_automatable` (also as `bool (*)(uint32_t)`), with BreadMix's warnings and `-Werror` | Accepted by both compilers. All three calls are inlined; the object's only undefined symbol is `powf`. **So `nm -u` sees what an inlined C function reaches** |
| T11 | `bm_json_get` against a handle as L13 defines it, `bm_json *(*)(bm_json *, const char *)` | No match; the `const` form matches |
| T12 | `const` and plain pointers in the headers | `bm_json`: 12 `const`, 2 plain (`bm_json_parse`, `bm_json_free`). `bm_mixer`: 5 and 9. `bm_replay_log`: 3 and 6 |
| T13 | `gcc -fcallgraph-info=su` on `engine.c`, `mixer.c`, `mixer_glue.c`, `fx.c` | A graph with frame sizes ("`bm_engine_process` … 288 bytes (static)") and edges. Calls through pointers appear as `__indirect_call`: 4 in `mixer_glue.c`, 9 in `fx.c`. Clang gives sizes only (200 bytes for the same function) |
| T14 | A bounded `for` with `break`, then an index into a one-element table when the limit was used up | Status 3, `ok_out` untouched |
| T15 | Read in the tree | No check of `third_party/oklang/SHA256SUMS` in any target; no counter and no name check of A15; no route for `src/ok/`; `src/server/ws.c:125` drops a trap without a hook |

Not tested: anything of K3d, any port, any speed, the full gates.

## 1. The stand-ins

| ID | Verdict | Stands in for | What must change |
|---|---|---|---|
| **S1** | **Approved with change** | Separate compilation. Sources are the same; the generated code is not | R2, R3 |
| **S2** | Approved | A check and a spelling | Prefix the names of states and records too: they are C names as well (read, guide: "unique in the whole program") |
| **S3** | **Approved with change** | A check | R4 |
| **S4** | **Approved with change** | Information (the line), not a check | R5 |
| **S5** | Approved | A spelling | When `x[f()] = x[f()] + y` later becomes `+=`, `f` runs once and not twice (L22.4). Convert only places whose indexes have no call (read) |
| **S6** | **Approved with change** | A check with its own status (11) | R6 |
| **S7** | Approved | It is A4 as approved, not a stand-in | None |
| **S8** | **Approved with change** | A check | Add: two `.ok` files with one base name; `extern handle` and `extern fn` in one file only. The check of K3c-1 (a member without a name) stays a review duty in each view file until U1: BreadMix's public headers have no such member today (read: the two unions of `bm_ctl.h` and the structs at `bm_model.h:216` and `bm_audio_backend.h:115,121` all have member names), so a lint would test nothing |
| **S9** | **Approved with change** | Nothing: it is better than what A14 planned | It **stays** after U1. GCC's graph has the real frames of C and OkLang together, after inlining; `ok graph` knows neither (T13). Built in PREP |
| **S10** | **Approved with change** | A check | R7 |

### S1 in detail

- **Safe for the realtime kernels: yes** (tested, reasoned).
  - Ranges cross files inside a group (T4). L9 forbids that across units because an object might be stale or replaced. Inside a group it is one C file and one object, so neither can happen.
  - A group object defines only `ok_fn_` names, so it cannot clash with a spy of `test_engine`. It refers to every C function any member binds, which can pull more of the library into a test. If that ever meets a spy, the result is a link error, never a wrong program (reasoned; tests link `libbreadmix.a`, read).
- **Safe for the bit comparisons: yes** (reasoned). One operation per C statement, `-ffp-contract=off` on every object, and the proof in every build: inlining cannot change a float result. The comparisons run again at U1 in any case.
- **Speed: S1 is the optimistic side** (tested, read).
  - Inside a group, every function has ranges and inlining across files (T4, T5).
  - After U1 only `inline fn` keeps both (L9). Every other call between two files of one module becomes a real call whose result can be any value of its type. In T4 that brings back three index tests.
  - So a number measured under S1 can be better than the final one, never worse for this reason. It is a look and cannot count at a gate.
  - The difference is small if the shared files are written as `inline fn` will require (R2.3).
- **Something simpler? No** (reasoned).
  - One file per module: `fx` would be about 1,300 lines, and U1 would have to split it. That is more to undo, not less.
  - Renaming the shared symbols per object, or editing generated C: fragile, and my G0 finding D2 was exactly an unchecked `sed`.
  - The copy into one directory is needed anyway: `use` reads only the directory of the given file and refuses links (read, guide), and views are shared across directories.
- **What the plan gets wrong:** "no source line" at U1. The group markers go, and the copies of small helpers become one shared module (R3).

### S3 and S4: do they keep the realtime rule and A8 until U1?

**S3: yes, with R4** (tested, reasoned).

- What `rt fn` proves is which operations the code can reach. Without a `Host` there is no `while` (T9) and no host function; the lint already refuses `File`, `read_at`, `write_at` and `sync`; the language has no recursion. So only a call to C can break the rule, and a call to C is an undefined symbol.
- It is stronger than the plan says: an inlined C function is invisible, but what it calls is not (T10).
- What stays invisible: a loop without a bound inside a C accessor, and compiler built-ins that are no call (atomics). Review covers them, as for all C today.
- Two holes if it is done as written:
  - `nm -u` is per object, not per function. A realtime object that also holds control code needs that code's C functions on its list, and then the check is blind for them. R4.2.
  - A module that nobody put on the list is not checked. R4.3.

**S4: yes, with R5** (read, reasoned).

- A8 needs silence, the count, the latch and one hook call with a code that is never 0. The macro gives all of that; only the line is 0. Function, module and status are there.
- That is acceptable because nothing reaches `main` before U1, where the line arrives, and G1 counts after it.
- Inside a group the module number is that of the file whose function C called, not of the file where the trap happened. Say so in the header.
- Today's glue shows why a macro alone is not enough: `ws.c:125` returns `ok_fn_valid_close_code(…) == 0 && valid` and calls no hook (T15). A lint must refuse that form.

## 2. The waves

| Step | Packages | May start when |
|---|---|---|
| 0 | PREP, REC-1 | now |
| V3d | alone | K3d is merged on `oklang-v08` |
| 1 | K3d-G0, P3b, P10a, P11b | V3d is merged. **The reviewers read K3a to K3d during this wave** |
| 2 | P3c-codec, P4, P5, P7a | P3c-codec: when a chat is free. **P4, P5, P7a: after the reading and after K3d-G0** |
| 3 | P6, P7b, P8, P10b | U0 is merged |
| 3b | P7c as a look | alone, quiet machine |
| U1 | alone | first wave boundary after K4b, **and before wave 6 at the latest** |
| 4, 5 | as in the plan | |
| U2, P7c again | alone | K4c is merged. G1 can count |
| 6 to 8 | as in the plan | after U1. Before G1 counts: only while both looks are green (section 3) |

- **The order is right.** The dependencies the plan calls hard are the hard ones (read). P5 before P6 is fine; the proposal's order was lane order.
- **Move the reviewers' reading from wave 3 to wave 2** (R1).
  - P4, P5 and P7a are the heaviest users of `state` and buffer fields on the audio thread. They are exactly what a change from the reading would hit.
  - It costs no time: the reading runs during wave 1, and K3d-G0, which P4 and P7a wait for anyway, is one of its inputs (my condition K3d-G0 puts it "at the joint review").
  - What is at risk before the reading falls from about 2,500 lines to about 840 (336 + 212 + 292).
- **K3d-G0 before P4 and P7a: right.** P5 waits for its resampler row too. A row above 1.25 goes to the emitter, the fix is vendored, and only then do P4, P5 and P7a start.
- **P5's own threshold: keep it** as P5-G0 says (every layout, both compilers, a look at 1, 2 and 8 channels).
- **Four chats:** acceptable. One benchmark at a time, as the plan says. A gate that fails under four-fold load is run again alone before it counts as a failure (two tests are known to do this: my P0b and P2e reviews).
- **V3d** (R11): it must also hold the bindings that several packages need. Otherwise P4 and P7a, which run together, both add `bm_db_to_gain`, and S8 refuses the second.
- **K3d-G0** also delivers the script of S10 (R7).

## 3. G1

**Acceptable, under these conditions.** The risk of going on is wasted work on a branch; that is the owner's to take. Mine is that G1 stays a real gate.

1. **`main` is not touched** until G1 counts (A16.2).
2. **G1 counts only on the state after U2:** the frozen compiler from `make vendor-oklang`, units, `rt`, trap locations, every B6 row measured as the deciding run of G0 was. Nothing measured under S1 counts.
3. **The look (wave 3b) is mandatory before wave 4.** It uses the "stop" column of B6: a kernel above 1.25, the mixer block above 1.15, cold caches or the tail above 1.25, the daemon above 1.10, the mean above 1.15.
   - **Red:** every realtime port stops, **and no new wave starts**, until both reviewers have ruled. They either send the row to the emitter and let the other ports go on, or stop.
   - This is stricter than the plan ("stops further realtime ports"). A red mixer block puts the whole port in question, not only its realtime half: G1's stop rule is "BreadMix stays as it is in C".
   - Between accept and stop: the reviewers read the table; ports go on.
4. **A second look in U1's gate,** by the same rule. U1 changes the generated code (section 1). A kernel more than 0.05 above its value of 3b is explained.
5. **What goes to `main` when G1 counts.** By then waves 4 and 5 are on the branch, and they belong to G1b. A part of an integration branch cannot be merged. So the merge needs, besides G1, the G1b rows for what is there: the JSON row if P9 is merged, `make test-long`, no open defect in a ported module. If those are not ready, G1 counts as a decision (go on; v0.8 is released in OkCore) and `main` waits for G1b.
6. **K5 does not start before G1 has counted.** The proposal confirms the scope of v0.9 there. It costs nothing: G1 counts right after K4c.
7. **U1 before wave 6.** Otherwise more than 20 packages sit on stand-ins, U1 is no longer one package, and nothing has been measured in its final form.
8. **The owner should know:** A9.4 freezes the C of a module on `main` from its port until the merge to `main`. Under this plan that is nearly all of `src/`, for the whole time. A fix goes to `main` first and is imported, as REC-1 does.

## 4. The update pass

**U1 as one package between two waves: right,** because the build switch cannot be done for half the tree. Three conditions:

- **Three commits,** each of which builds and passes every comparison: (a) units, trap codes and `inline` on the shared files; (b) `private`; (c) `rt`. Then a slower kernel can be traced to one of them.
- **No change of behaviour** beyond what the compiler forces.
- **A module may stay on a stand-in.** If `rt` or `private` makes the compiler refuse something that needs a new cut, that module keeps its entry on the list of S3 and gets its own small package. U1 does not wait for it.

**Missing from U0 to U4:**

| What | Where |
|---|---|
| The build rules of `tests/bench/` and `tests/cmp/` use `ok emit` too. `bench.mk:134` finds the checked copies with a `sed` on emitted text (my D2); units may write that text differently. G1 must measure what ships | U1 |
| Copies of small helpers in several modules become one shared `inline` module (R3) | U1 |
| The group markers go; `test_engine`, `test_automation_replay` and `test_playback_roundtrip` are linked again against one object per file (A10) | U1 |
| Per realtime module, the checks that are new in the generated C, since ranges no longer cross files | U1 reports them; U2 reads `ok unit --report` |
| The rules for port chats in `docs/TESTING.md` (PREP, item 10) are rewritten | U1 |
| The list of S3 shrinks as modules get `rt`. Keep `nm -u` for what remains: it also sees what C accessors reach | U1 |
| The stack check is **not** replaced by `ok graph` | none |
| Bindings of `static inline` C functions stay bindings. N6 of my P2d review asked for `inline fn`; a binding meets its purpose (the engine's object needs no other module, T10) | none |

## 5. The three open points of section 7

**(a) Handles to `const` structs. K3d should add `extern handle const NAME;`: the handle is `const NAME *` wherever it stands** (parameter, result, field, `let`).

- It is the smallest form: one bit on the declaration, no rule about passing one kind of handle for the other.
- It covers `bm_json` completely. Every reader takes and returns `const bm_json *`; the two plain uses are `bm_json_parse` and `bm_json_free`, which are not bound (T12).
- It gives a property worth having: a function that changes the object cannot be bound for such a handle at all, because its type check fails.
- A type that C uses both ways (`bm_mixer`, `bm_replay_log`, T12) is declared plain, and its readers go through adapters. Those adapters need **no cast**, since C adds `const` by itself.
- Without the form, the `bm_json` adapters must cast `const` away from a result. That is the unsafe direction, and about twelve of them.
- I advise against `const` at each use (`v: const bm_json`). K3c already gave `const` on a field the other meaning, "the member itself is const" (read, K3c notes, choice 2).
- It is an addition to L13, so it needs Astra's vote. If she refuses, or if it would delay K3d: adapters in one reviewed glue header, and the form can come with K4. No port before wave 5 needs it, so it does not block the start.

**(b) Binding a `static inline` C function: yes, and K3d must test it.**

- The type check works on such a function and the call is inlined (T10).
- All three candidates are safe for every value (read): `bm_db_to_gain`, `bm_fade_gain_after`, `bm_param_is_automatable`. `fx_exp2` is not, as the plan says: it converts any float to `int`.
- What K3d must not do is declare the bound function again in the emitted C or header. A prototype without `static` after the header's definition is a C error.

**(c) The demo device: leave it in C.**

- It is a template for authors who write C against a C contract (`bm_insert.h`).
- `docs/INSERT_FX.md:74-82` tells them to compile `fx.c`, `gain_demo.c` and the test alone, with `cc` and nothing else (read). **So `fx.c` must not come to need a generated object.** The C around each ported device (callbacks, trap answer) lives in the device's own C file.
- The helpers of `fx_private.h` that the demo uses stay in C. They then exist twice. The comparison of those helpers with the OkLang kernels therefore stays an ordinary test after P29.
- P4 and P6 run the command of `INSERT_FX.md` in their gates. P6 is 37 lines smaller.

## 6. Required changes

| ID | Change |
|---|---|
| **R1** | P4, P5 and P7a start only after both reviewers have read K3a to K3d (with K3d-G0's table) and K3d-G0 is green. Wave 1 runs during the reading. U0 then covers wave 1 only |
| **R2** | S1 is made mechanical: (1) a group is a directory with a marker file; its root is generated and has one function (T2); (2) the lint allows `use` of a file without functions anywhere, and of a file with functions only inside its own group; (3) **a file whose functions several files share is written as `inline fn` will require: its functions call only built-ins and each other**; (4) two `.ok` files with one base name stop the build; (5) every generated file depends on every `.ok` file; (6) a timing under S1 is a look |
| **R3** | No OkLang function is shared between modules before U1 (T1). The unsigned order of frames (N5: P5, P7a, P11b, P12a, P12b, P14a) is one C `static inline`, bound by all. Other small helpers (rotate, logical shift) are copies with the module's prefix, and U1 makes one shared `inline` module of them |
| **R4** | S3: (1) an allow-list, so that any other symbol fails; (2) it holds for the whole object, so control code that needs other C is in another file, or its C functions are listed for that module and reviewed like `extern rt fn`; (3) the list of realtime modules is checked against the C: a module called from a C file that calls `ok_trapped_rt` must be on it; (4) no `Host` and no `host fn` in a listed module; (5) a listed module without an object fails; (6) run on the normal build, GCC and Clang, not on sanitizer builds (T8) |
| **R5** | S4: the macro takes the module's **name** and computes the number on the trap path, so no constant is kept by hand. The lint refuses an `ok_fn_` call in `src/` C outside the macro, and a name that is no `.ok` file. PREP converts the five existing calls, `ws.c:125` among them |
| **R6** | S6: when the limit is used up, the function **faults**. On the audio thread that is a trap, by one idiom per module (T14 works: status 3 until L16 gives 11). Elsewhere it is the module's error result. A loop that just ends is refused in review |
| **R7** | S10 is a script, not a habit: K3d-G0 delivers a target that fails when a line of a checked loop copy ran in the comparison units or in `test_mixer_soak`, and fails when it finds no guard in a file that has loops (as P3a-R4). It is in the gates of P4, P5, P6, P7a and P7b. This keeps P3b-G0-4 and P7b-G0-2 until the counter exists |
| **R8** | G1 as in section 3, points 1 to 7 |
| **R9** | U1: three commits, the benchmark and comparison build rules, the helper copies, a module may stay on a stand-in (section 4). The stack check stays on GCC's graph |
| **R10** | The demo device stays C; `fx.c` and `fx_private.h` stay a C base that builds with the demo alone (section 5c) |
| **R11** | V3d also holds the bindings that more than one package needs (`bm_db_to_gain`, `bm_fade_gain_after`, `bm_param_is_automatable`, the order of R3), in files without functions. A view has the fields that waves 1 to 3 name, not "all that any port needs": every viewed field is one more that OkLang can write below a `mut` root (P0b-3). Later fields are one-line additions. Each view file lists its duties (A15) |
| **R12** | PREP is the package of section 7 |

## 7. PREP

**Base:** `oklang-port` at `0b128da`. C, the Makefile and shell only. No `.ok` file under `src/` is added or changed; `third_party/oklang/` is not touched. Everything is testable with the vendored compiler (T7).

**Owns:** `Makefile`; `tools/test/`; `include/breadmix/bm_fault.h`; a new `include/breadmix/bm_ok_glue.h` with a small `src/core/ok_glue.c` and `tests/test_ok_glue.c`; the five calls in `src/transport/source_fade.c`, `src/os/linux/audio/pcm_convert.c` and `src/server/ws.c`; `docs/TESTING.md`, `tools/README.md`.

### Contents

1. **Checksum (D5).** `ok.c` is compiled only after `SHA256SUMS` of `third_party/oklang/` has been verified (`sha256sum -c` on Linux, `shasum -a 256 -c` on macOS, as `tools/build/lame.sh` does): a stamp that the compiler's rule depends on. `make lint` depends on the same stamp.

2. **Build without units (S1).**
   - A *declaration file* is a `.ok` file without a function body; every other one is a *function file*.
   - All `.ok` files of `src/` are copied under their base names into one directory under `$(BUILD)`, and translated there. Two with one base name, or a link, stop the build. The generated files keep today's paths.
   - A function file by itself: one C file, one header, one object, as today.
   - A *group* is a directory that holds a marker file (`ok.group`, a line of text saying why). The build writes its root: `use` of every function file of the directory, and one function. The group is one C file and one object; each member still gets its own header.
   - A declaration file is never translated alone.
   - Every generated C file and header depends on every `.ok` file.
   - `make lint`, `make macos-types` and the comparison and benchmark rules use the new list of generated C files.

3. **Lint** (`tools/test/ok_lint.sh`), in place of today's refusal of every `use`:
   - `ok check` runs on each function file that stands alone and on each root. A declaration file that no function file uses is refused, since nothing checks it.
   - `use X` is allowed if X is a declaration file, or a function file of the same directory when that directory is a group.
   - S8: each `extern state`, `state … as`, `extern handle` and `extern fn` name stands in one file of `src/`.
   - A15: an `extern fn` whose name contains `_resize_`, `_free_` or `_close_`, or is `bm_*_destroy`, `bm_*_close` or `bm_*_free`, is refused.
   - S4: in the C of `src/`, an `ok_fn_…(` call stands on one line with `BM_OK_TRAP("NAME",` before it, and NAME is the base name of a function file.
   - Today's checks stay.
   - These are text checks. Each reports its finding even when `ok check` fails as well, so they can be tested before the compiler knows `extern fn`.

4. **Realtime symbols (S3).** A script and a list, `tools/test/rt_modules.list`: one realtime module per line, with the extra C functions it may call.
   - For each listed module, `nm -u` of its object (or its group's) may show only the common list (`memset`, `memmove`, `memcpy`, `__stack_chk_fail`, the C names of the math built-ins of L1) and that line's extras.
   - It fails for a listed module without an object, for a module that a C file with `ok_trapped_rt` calls and that is not listed, and for `Host` or `host fn` in a listed module.
   - Run by `make lint` on a normal build; on a sanitizer build it says that it is skipped.
   - First entries: `source_fade_mix`, `pcm_convert_loops`.

5. **Trap macro (S4)** in `bm_ok_glue.h`: `BM_OK_TRAP("module", call)` is 0 when the call returned 0; otherwise bits 32 to 63 are FNV-1a of the name, computed there, bits 0 to 7 the status, the line 0. A comment says what U1 makes of it, and that inside a group the module is the called file's.
   - The five calls are converted and both `MODULE` constants are deleted.
   - `ws.c`: on a trap, `ok_trapped` is called and the code is refused.
   - The test pins `source_fade_mix` = `0x6b7cf1ba` and `pcm_convert_loops` = `0xc80e6cc3`.

6. **The order of unsigned 64-bit numbers (R3):** one `static inline` function in `bm_ok_glue.h`, with a test at 0, 2^63 - 1, 2^63 and 2^64 - 1. V3d binds it.

7. **The counter of A15 (P3b-2)** in `bm_ok_glue.h`: a small struct for the part of an object that C owns, and three macros: enter and leave around a call into OkLang, and "may move" for whatever frees, moves or resizes viewed memory.
   - Relaxed atomics, safe on the audio thread, and it counts nested calls.
   - Active when the build has a sanitizer or asks for it; otherwise the macros are empty and the struct keeps its size.
   - "May move" while a call runs calls a function that reports and aborts. A test replaces that function at link time, as tests do with `bm_fault_injected`.
   - PREP wires it to no object. P4, P5 and P7a are the first users (N7 of my P2e review).

8. **`bm_fault.h`: one entry, `BM_FAULT_ENGINE_LOGIC`,** after `BM_FAULT_RECORDER_PACK` and before `BM_FAULT_ENTRIES`: "per call of the engine's logic that has no entry above: a replayed message, a play that begins, the values given back, is the take audible". No existing number changes; a test asserts the old ones. Nothing asks for it yet.

9. **`make stack-check` (A14, S9).** Its own build with GCC and `-fcallgraph-info=su` (it names GCC itself, whatever `CC` is). A script adds up the deepest chain of frames below `bm_engine_process` and prints it with its bytes.
   - It fails above 96 KiB, on a cycle, on a call through a pointer from a function that is not on a hand-kept list (which names the possible targets: the insert trampoline and the effects' callbacks), and on an external function that is not on a second list with a fixed allowance.
   - The number it prints today is the baseline of the C.

10. **Routing and documents.** `tools/test/check.sh`: `src/ok/*` and `bm_ok_glue.h` run every test; a line in `selftest.sh` for each. `docs/TESTING.md` gets a short section with the rules a port chat follows until U1 (R2 to R6, and where the lists are); `tools/README.md` names the new scripts.

### Left out, because I do not approve it there

- Module numbers kept by hand in a header (the plan's "about 20 constants").
- Calling the new fault entry from `engine.c` and trapping at it in `test_engine_fault`: that is P10b's, with N1 and N2 of my P2d review.
- A lint for members without a name (K3c-1): a review duty in the view files.
- The script of S10: K3d-G0's (R7).
- Any view, binding or other `.ok` file in `src/`: V3d's.

### Gate

All with GCC and with Clang; the command and its last lines are reported.

1. `make check-plan BASE=oklang-port`, then its `next:` command, to `CHECK PASSED`.
2. `make san` and `make tsan`: realtime glue and atomics are touched.
3. `make lint`, `make macos-types`, `tools/test/selftest.sh`; the comparison units `source_fade`, `pcm_to_float`, `pcm_from_float` equal to the C.
4. **The generated C and headers of the three `.ok` files of `src/` are byte for byte those of `0b128da`.**
5. `make stack-check` passes and prints the chain.
6. **A fixture in the scratch tree of `selftest.sh`** builds, links and gives the right results: a group of two function files that share a third, and a declaration file with a state, a table and a constant that the group and a file outside it use.
7. **Planted faults,** each in that scratch tree, each failing with a message that names the cause:
   - a changed byte in `ok.c` (`make` and `make lint`);
   - two `.ok` files with one base name; a function file used from another directory; one used in a directory without the marker; a declaration file that nobody uses;
   - an `ok_fn_` call outside the macro; a macro with the name of no module;
   - a listed realtime object with a symbol outside its list (a fixture that calls `malloc`); a module behind `ok_trapped_rt` that is not listed; `Host` in a listed module;
   - `extern fn bm_x_destroy`; a second `extern state` of one name;
   - a local array of 128 KiB on the engine's chain; a call through a pointer from a function that is not listed;
   - "may move" while a call is entered.

## 8. What K3d must include

1. `extern handle const NAME;` (section 5a), if Astra agrees. Tests: parameter, result, `nullable` result, field; a function that takes `NAME *` is refused for it by the C compiler, and the reverse.
2. A test that binds a `static inline` function of an included header (section 5b): the type check passes with full warnings, as C and as a C++ header; **the emitted C and header do not declare the bound function again**; with GCC's two flags no call is left.
3. A file with only `extern` declarations, used by two programs that are emitted one by one and linked together: no symbol is defined twice. The stand-in period depends on this.
4. An enum as parameter and as result of an `extern fn`, viewed as `U32`, for Linux and both macOS targets. T10 shows `bool (*)(uint32_t)` passing for `bm_param` on Linux.
5. Unchanged: K3d-1 (a plain handle read from a field is checked), Astra's K3d conditions, and the guide's adapter examples.

## 9. Small findings

| # | Where | What |
|---|---|---|
| 1 | `src/server/ws.c:125` (read) | A trap of `valid_close_code` is taken for "invalid" and no hook is called, so the fault is not counted. From P0; PREP item 5 repairs it |
| 2 | Plan, section 0 | "No port package has to wait" is right except for functions shared between modules (R3) |
| 3 | Plan, S1 | "No source line" at U1 is not exact: markers and helper copies |
| 4 | Plan, S9 | "Later: `ok graph`" should go: the GCC graph is the better check |
| 5 | Plan, S3 | "Inlined C accessors are not [visible]" is too careful: what they call is visible (T10) |
| 6 | Plan, section 7.1 | Agreed: call the codecs **P3c-codec** from now on |
