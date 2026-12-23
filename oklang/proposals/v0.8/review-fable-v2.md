# Re-review of `plan/oklang-proposal-v2.md` — Fable (expert reviewer)

## Verdict: APPROVE

Compiler and port work may start as planned, as far as my approval goes; the owner's rule still needs Astra's. There are no required changes. There are 25 conditions on packages (section 6); each is checked by that package's review.

- **All 17 of my required changes are resolved** in the v2 text itself (section 1).
- **I found no soundness hole that needs a decision changed.** I did find two places where the text, implemented to the letter, would leave one:
  - `copy` (L21, new in v2) does not say that it refuses buffers of states that hold handles or buffer fields.
  - L10 says "a union member cannot be named". That holds for the two unions BreadMix has, but not for a union without a member name.
  - Both are decided by principles v2 already states, and neither can be hit before K3a. They are conditions K3a-1 and K3c-1.
- **Packages that may start now:** K0 and P0. Everything else follows the "Needs" columns of section 3.4.

### What I checked, and how

- Read v2 in full, the response table and Astra's review; checked v2 against BreadMix `ce99fa9` and `oklang/src/ok.c` (sha256 `9353800b…`, as stated).
- Scratch runs under `/tmp/fable-rev2` only, GCC 16.2.1 and Clang 23.1.5. Nothing in either repository was changed or built into.
- No v0.8 compiler exists, so the language counterexamples were checked against the rules as written, not run.

| Claim in v2 | Result |
|---|---|
| L10 checks by address reject `_Atomic`, `const`, a wrong dimension, a packed field, a named union member; a pair of members of a nameless union fails the overlap check | **Confirmed**, both compilers |
| "A union member cannot be named" (L10) | **Too broad.** One member of a union *without a member name* passes all three assertions as `void **`, both compilers and both macOS targets. BreadMix has no such union today: `include/` has two unions, both named (`bm_ctl.h:262,268`) |
| An enum is viewed as `U32`; the assertion decides (L10) | **Confirmed**: accepted as `uint32_t *`, rejected as `int32_t *`, also for `arm64-` and `x86_64-apple-macos13` |
| The macOS type check rejects a `U64` view of a `size_t` field that Linux accepts (A18) | **Confirmed** with `clang -target …-apple-macos13 -fsyntax-only -ffreestanding` |
| Ramp loop: addition in 32 bits 1.16 (GCC) and 1.00 (Clang); only the result narrowed 1.17 and 1.58 (L11) | **Confirmed**: 1.16–1.18 and 1.02; 1.16–1.18 and 1.55–1.56; same bits as the C (`mixer.c:175-180`) in all cases |
| 15 `realloc` in 10 portable files; 116 `strcmp` lines, 70 against a literal; 192 KiB stack touch (`platform_posix.c:270-276`) | **Confirmed** by count |
| `bm_recorder_rt_write` only copies between the start and the commit of its ring transaction (A8) | **Confirmed**, `recorder.c:154-184` |
| The engine calls the recorder before the mixer (A8) | **Confirmed**: `engine.c:967` before `:986` |
| The quoted "Now" texts of A17 | **Confirmed** word for word: `ARCHITECTURE.md:58`, `:1140-1142`, `AGENTS.md:3` |
| `test-v5`, `test-v6` and `tests/v7/run.py` patch the live `src/ok.c` (L12) | **Confirmed**: `Makefile:22-33`, `tests/v7/run.py:407-408` |
| The 13 `fmin`/`fmax` calls keep their results with constant-first `min`/`max` (L1) | **Confirmed** by reading all 13. `fxrack.c:207` has the variable first, but its guard `pct > 0.0f` keeps NaN out |
| P0 can link `ok emit` output of v0.7 into the daemon | **Yes**: helpers are `static` (`ok.c:1671-1763`) and `-DOK_NO_MAIN` drops the wrapper (`ok.c:2687-2688`) |

## 1. My required changes

| ID | Status | Where in v2 | Note |
|---|---|---|---|
| R1 | **resolved, in another form** | L23, L4.7, A15 | See 2.1. The re-read of pointer and length at every access is in |
| R2 | resolved | L4 "Preflight" | No field is a proof inside a loop; the idiom is in |
| R3 | **resolved, stricter** | L2 | See 2.3 |
| R4 | resolved | L4.1, L4.2, L4.4, L4.9 | All five parts |
| R5 | resolved | L10, L9 `ok graph` | Address form, all pairs apart, one view per C type, cast in `extern const`. One gap: K3c-1 |
| R6 | resolved | L14, §2.0 | Status 12, `null VALUE` |
| R7 | resolved | L1, A2 | `round`, `is_nan`, direct rounding, order of `min`/`max`, pragma for Clang only, flag checks, oracle |
| R8 | resolved | L9, L14, A2, A10 | No ranges across units; C names between modules; headers before C objects |
| R9 | resolved | L17, L20 | Both in v0.8. The 64-bit code needs no table, no global and no extra parameter |
| R10 | resolved | L19 withdrawn, A19, §3.3 | My second alternative. One condition: A19-1 |
| R11 | resolved | A8 | All rows, processors, hook, `bm_fault.h`, latch. Offline rendering fails instead of writing silence, which is right. Conditions P0b-1 to P0b-3 |
| R12 | resolved | A9 | Prefix header, random inputs, drift rule |
| R13 | resolved | K0, L12 | K0 first and byte-identical; v0.7 kept as a file |
| R14 | resolved | §3.4, §5.1 | 4,300 lines for v0.8 fits my estimate. P2 is five packages. Times are realistic now |
| R15 | resolved | G0, K3d, P7 before G1, B6 "Measured at" | All four parts |
| R16 | resolved | A16, P0b, A17, A18 | Notes in section 4 |
| R17 | resolved | §4.1, B2, B8, B9 | Layouts, floor, call length, cold caches, defined tail row |

## 2. The changes accepted in another form

### 2.1 F-R1 → L23: "what C hands to an OkLang call stays put until that call returns"

**Sound, and I accept it in place of my rule by type.**

- My rule also needed a duty of C. L23 makes that duty stronger and simpler (never during a call, by any route), and then the type rule refuses only safe programs. The author's example is real: `chain_run(m, &b->chain, m->bsum[k], …)` at `mixer.c:1440`.
- My v1 counterexample is now legal OkLang and safe, because `reserve` may not be bound. What changed is where the guarantee sits: nothing in the compiler, all of it in the C policy. That is the same kind of trust as the lengths C passes in v0.7.
- The protections that remain in the compiler are closed under everything OkLang alone can do. I tried to change a protected length through another state type, a buffer of the enclosing state, `ref`, assignment, `clear` and a `mut` argument: each needs an alias that only C can make, and L23.7 forbids that one. The one open route is `copy` (K3a-1).
- A15 is review, a name check and a counter in debug builds. That is enough to start. The counter is what really enforces it, so it must exist before the first buffer field is viewed (P3b-2).

### 2.2 A-R4: what only a nested call was handed may be released when it returns

**Sound.** I tried three ways to keep something alive past the inner call:

| Attempt | Why it fails |
|---|---|
| The inner call keeps a view or handle | No globals; a handle cannot be stored in a state or returned (L13); a view cannot be stored or returned |
| The inner call returns a `Text` that C passes on to the outer call | A `Text` result of an `extern fn` must be memory that never changes and is never freed (L2) |
| The object was also handed to the outer call | Then it was not handed *only* to the nested call, and stays put (L23.2) |

### 2.3 F-R3: `text(b)` removed

**Resolved, and stricter than I asked.** `text_len` and `text_is` read only inside the view and trap 3 without a 0, so my counterexample cannot be written. The cost is real but counted: a `char[]` field that goes to a C function taking `const char *` needs an adapter with a length.

### 2.4 A-R6: 32-bit arithmetic inside `f32(…)`

**Sound.** If both operands and the result of one operation fit in signed 32 bits, the 32-bit result equals the 64-bit one for `+ - *`, the bit operators and `/` with a non-zero divisor, and the fast copy has no trap to lose. The speed claim is confirmed (table above). The existing preflight already computes these ranges per operation (`ok.c:2018-2087`), so it fits K2. One test is missing: K2-2.

### 2.5 `extern state` without `at`

**Sound for named unions and nested structs.** A named union member has no storage type that matches it (measured: rejected). The gap is the nameless union: K3c-1.

### 2.6 `fmt` withdrawn, 249 sites stay in C

**Agreed.** It is the honest answer and the share fell accordingly. One thing gets lost if A19 is done with "a table of formats": today the compiler checks the arguments of all 249 format strings; a format taken from a table is not checked. Condition A19-1.

## 3. Other attempts to break v2

| Attempt | Result |
|---|---|
| v1 R2: a store through a buffer changes a field that a loop proof used | Closed. Proofs use only loop indexes, numeric parameters, `let` values, constants and lengths of buffer parameters |
| `copy(a.items[0..1], b.items[0..1])` where the element state holds a handle or a buffer field | **Open in the letter of L21.** It would store a handle in a state and duplicate a pointer that "only C sets". L4.9 ("only plain states can be copied") decides it: K3a-1 |
| A `mut T[]` buffer field below a read-only root (L4.4) used to change a pointer or length | Not possible: the exception covers elements only, and a length stays protected by type inside the element |
| `defer f(l, n)` where `n` is an `Int` and the parameter is narrower | The conversion can trap when the `defer` is reached, after the lock is taken. L15's "evaluating them cannot trap" misses this: K6-1 |
| A plain handle field that C left NULL | L13 checks a NULL result and a `nullable` passed on, but does not say that a plain `H` read from a field is checked: K3d-1 |
| A state buffer passed as `Void[]` so that C writes its bytes | L10 forbids byte access to typed states but does not say which arguments a `Void[]` parameter accepts: K3c-2 |
| Trap code 0 by accident; a location lost between modules | Not possible: a status is never 0. A trap ends at the C wrapper of the module it happened in, which calls the hook once |
| After a trap, C goes on and trusts fields that OkLang wrote | **Real on the C side.** A8 calls a half-updated state "memory safe". That holds for OkLang, which checks every access, but not for the C that keeps running. Example: the recorder tap fills `e->rec_chans[k++]` from `e->rec_n` and `e->rec_channels[i]` (`engine.c:961-964`), which the transport logic writes. Condition P0b-3 |
| A faulted engine and the control queue | A8 says recording continues, but not who drains the queue and carries out "stop" when the engine's OkLang part is latched off (`engine.c:892-894` does both today). Conditions P0b-2, P2d-1 |

## 4. Packages, gates, benchmarks and the rest

- **Compiler packages.** Order and sizes are right. K2 and K3a are the largest (550 lines each) and still one chat each. The review of K3a–K3d before K4a is in the right place.
- **Gates.** G0 after P3a and before K3a is where I asked for it. G1 now tests `state` under load. G1b, G2 ("starts from no") and G3 are fine.
- **Missing dependencies, all small:**
  - P0 vendors the compiler, but `make vendor-oklang` is made in K4c (P0-1).
  - Nobody owns the later refreshes of `third_party/oklang/` (P0-1).
  - `ok graph` and the name check of A15 cannot be in `make lint` before K4a and K3d exist (P3b-1).
  - P3a lists the six mixer kernels but does not own `src/mixer/`, which P2e may be editing at the same time (P3a-2).
- **Benchmarks.** The method is sound now.
  - The geometric-mean row is carried by `float to 24-bit` at 0.71, so it will pass easily; the single-kernel and mixer-block rows are the ones that bind. That is acceptable.
  - Expect the resampler with Clang (1.22–1.25 by hand) to land on the stop value at G0. P3a-3 makes sure the report says why.
- **Trap policy.** The table is complete and matches the code. The three P0b conditions are what it still needs.
- **Branches and rollback (A16).** Right. One correction of fact for A16.5: `tests/ref_c/` holds the C of `main`, from before the P2 refactors. So a single module goes back by reverting its package's merge, not by copying from `tests/ref_c/` (A16-1).
- **Wording (A17).** The new texts are accurate and I would sign them. Three more places say "C11" (P0c-1).
- **macOS waiver (A18).** Stated honestly, and the type check works (measured). It is only worth something while the stub headers cannot hide a difference (P0-3).

## 5. Owner decisions: are they stated correctly?

| Decision | In v2 | Correct? |
|---|---|---|
| Goal by function, not percentage | §0, §5.1 | Yes |
| Control plane decided at G2 | §0, G2 | Yes. "Starts from no" is my suggestion S6, taken; it does not contradict the decision |
| ALSA and CoreAudio backends, threads, atomics, memory ownership stay C | §0, A6, A7, §3.2 | **One exception that v2 does not flag:** P3a moves `src/os/linux/audio/pcm_convert.c`, a file of the ALSA backend. It is a pure conversion with its own hardware-free test (`tests/os/linux/test_alsa_convert.c`), so I think it is reasonable, but the owner should confirm it (P3a-1) |
| Integration branches `oklang-v08` and `oklang-port` | A16 | Yes. v2 does not say where K5 and K6 (v0.9) land (K4c-1) |
| `fmt` withdrawn | §2.3, A19 | Yes |
| macOS by waiver | A18 | Yes |

## 6. Conditions on packages

Each is something the package's chat must do and its review checks. None changes a decision.

| ID | Package | Condition |
|---|---|---|
| K2-1 | K2 | `copy` and `fill` accept number element types only; a test refuses anything else |
| K2-2 | K2 | L11 test: an operand whose final value fits 32 bits but whose intermediate does not (`f32((k + big) - big + i)`) gives the bits of the checked copy and is clean under UBSan |
| K3a-1 | K3a | When states become element types, `copy` accepts a state only if it is plain. Negative tests: an element with a handle, with a buffer field, and an extern state. Add `copy` to the "protected lengths by every route" test of K3b |
| K3c-1 | K3c | The guide's duty list for L10 says: a view names no member of a union or struct that has no member name. A test pins what the compilers accept today. BreadMix's lint refuses a viewed struct that contains one (P3b-1) |
| K3c-2 | K3c | State and test which arguments a `Void[]` or `Char[]` parameter accepts: buffers of number types, counted in bytes; never a buffer of states |
| K3d-1 | K3d | A plain `H` read from a field is checked when read; NULL traps 8, like a plain `H` result |
| K4c-1 | K4c | Write down two process rules: where K5 and K6 land; and that a compiler defect found by a port package after the freeze gets its own K package through GC, after which the port package that found it refreshes the vendored copy |
| K6-1 | K6 | An `Int` argument of a deferred call is allowed only for an `I64` parameter, or where the compiler proves the conversion. Arming a `defer` must not be able to trap |
| P0-1 | P0, P3a, P3b, P9 | P0 fills `third_party/oklang/` by hand in the layout of A1, and K4c's target must reproduce that layout. P3a (K2 compiler), P3b (v0.8) and P9 (v0.9) each own the directory for one refresh; a refresh re-runs GB+T and the A9 comparisons for everything ported so far |
| P0-2 | P0 | `make lint` refuses `File`, `read_at`, `write_at` and `sync` in BreadMix `.ok` files (A12; otherwise the emitted C includes `<unistd.h>` and breaks hard rule 2), and scans the generated C for OS headers too |
| P0-3 | P0 | The stub headers of the macOS type check take every integer type from the compiler's own `<stddef.h>` and `<stdint.h>`. Each run includes a canary, a `U64` view of a `size_t` field, that must be rejected |
| P0-4 | P0, P3a | `ok emit` objects are built with `-DOK_NO_MAIN`, and the `.ok` files of P0 and P3a share no module, because two emitted programs would both define it |
| P0b-1 | P0b | The slot for the first fault is claimed with one atomic compare-exchange. A TSan test has two threads trap at once |
| P0b-2 | P0b, P2d | Test, with a fault injected in every block of the mixer and of the engine: a running take can be stopped and its files are complete and valid; the control queue does not fill up; the control side gets the events it waits for |
| P0b-3 | P0b, P2d, P2e, P7a, P7b, P10b | C that runs on a faulted object (driver, recorder tap, meters, insert returns, destroy) uses no field that OkLang writes as an index, count or pointer without a range check, or keeps such fields in C. The injected-fault tests run under AddressSanitizer |
| P0c-1 | P0c | Also bring `README.md:13`, `Makefile:1` and `docs/ARCHITECTURE.md:747` in line with the new rule 1 |
| P2d-1 | P2d | The C driver, not the OkLang part, drains the control queue, carries out a transport stop and sends the events (`engine.c:892-894`), so they survive a latch |
| P3a-1 | P3a | The owner confirms that `pcm_convert.c` may move although it is in the ALSA backend. Without that word, P3a keeps it as a benchmark copy; G0 is not affected |
| P3a-2 | P3a | The six mixer kernels and the resampler loop are benchmark copies under `tests/bench/`. `src/mixer/` and `src/resample/` are not touched |
| P3a-3 | P3a | The resampler loop is measured in both shapes (array declared in the loop, and before it), and the report names the checks that remain in the inner loop |
| P3b-1, P3b-2 | P3b | `make lint` gains `ok graph`, the name check of A15 and the check of K3c-1. The debug counter of A15 exists before the first package that views a buffer field (P4) |
| A19-1 | every package with message sites, first P8 | Formats stay checked by the C compiler: a literal format at each `bm_log` or `snprintf` call (a `switch` on the message number), or a helper with a `format` attribute. No format string is taken from a table |
| A16-1 | every rollback | A single module goes back by reverting its package's merge, later packages that build on it first. `tests/ref_c/` is the comparison oracle, not the source for a rollback |
| G2-1 | G2 | If the answer is yes, P24–P26 (about 870 lines each, with locks) are cut into packages of about 450 lines before they start. P6 (820) and P17 (670) may split at a file boundary without a new approval |

## 7. Suggestions

- **S1.** Add one sentence to L21 and one to L10 when the proposal is next edited, so that the text and conditions K3a-1 and K3c-1 agree.
- **S2.** In test builds, count how often a preflight fails in an `rt fn`, and let `test_mixer_soak` report it. B7 says how slow the checked copy is; this says whether it ever runs.
- **S3.** Record the wall time of a clean `make` at G1 next to the size of `breadmixd`.
- **S4.** If K2 runs long, split it after the buffers: L11 and L21 are separable, and G0 needs L11 for one kernel only.
