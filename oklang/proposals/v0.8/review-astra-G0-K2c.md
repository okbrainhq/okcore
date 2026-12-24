PASS WITH CONDITIONS

**G0, language part. Merge K2c onto `oklang-v08`. No further pre-merge fix. K3a may start on it once the coordinator clears G0, including the deciding quiet run.** G0-L1, G0-L2 and G0-L3 as specified are closed for both emitters. The two new warning cases below do not produce wrong values or unsafe C. The Clang problem **does** produce wrong values, even a wrong status and an incorrectly published result, but I reproduced it independently of OkLang and on K2 itself. It is not exercised by the four G0 kernels. Do not relax L1 or A9. Package conditions, including what must happen before v0.8 freeze, are at the end.

Read-only: `git diff c893e5d ec53a04` and Git objects, `c893e5d` → `8cf6945` → `ec53a041a28849ddcaec381d393b05ebd3211cd1` on `okbrain/okcore-azero/036-cdd5b2ed`. `ok.c` +39/−17; SHA256 `683f63ef7e98a58117f2276f37a80fd6bd825e74abe1845438cbf8104d051e93`. `git diff --check` clean. No checkout change, repository writes, suite, fuzzer or timing run. I built scratch compilers and small programs serially, x86-64 Linux, GCC 16.2.1, Clang/LLVM 23.1.5. GC, extra random campaigns, the four failing seed-3 calls and 24/24 mutations are the worker's reports (`K2c-NOTES.md:41–43,93–115`), not reruns. Unless qualified, lines refer to `oklang/src/ok.c` at `ec53a04`, Python filenames to `oklang/tests/v8/`.

## 1. Which guard, where, with which types

**G0-L1 — yes.** `outer` (4040–4053, 4090–4094) means both bound values are available outside and this is a unit-step loop. It does *not* mean there is any work to put there. `guarded` (4120–4129) is decided after planning the body and the limits. These are the four cases:

| `before.len` | `outer` | Before the enclosing loop | At the inner loop |
|---|---|---|---|
| zero | no | nothing | `start < saved_end` |
| zero | yes | nothing, not even the staged copies | `start < saved_end` (not `ok_g`) |
| positive | no | `ok_g` starts true, then invariant work | `ok_g && start < saved_end` |
| positive | yes | widened bounds if needed, `ok_g = start < end`, invariant work | `ok_g` |

In all four the local proof block still executes under the initial `ok_f`. `ok_g` need not be the complete proof. In particular the per-pass tests of a changing base are still local (4115–4118). The constant-index arm at 4097–4098 can leave `before` empty; the nonconstant outer arm at 4100 necessarily writes it. If a plan is discarded, 4132–4136 roll back its text, temporaries and helper use; nothing has been appended to the enclosing prologue. `gen_body` inserts the accepted prologues at the enclosing loop's own saved offset (4542–4550, 4554–4569, 4617–4623), including **before** the first `while` test. In a fast or checked copy there is no second independent hoist (4544, 4588). My three sibling inner loops produced local / guarded / local with the middle prologue only, not a stale flag from a previous loop.

**G0-L2 — yes.** The guard may run early; it may not assume even one outer pass. `is_outside` (3667–3672) still requires a binding defined earlier and no assignment in the enclosing loop, including nested branches (4026–4044). The other cases are literal Ints and the length of a named buffer, not an element, mutable field or slice. Literals and fixed lengths are `INT64_C` or `INT64_MIN`, parameters' lengths are 64-bit (3410–3413, 3429–3432). A narrow named Int can only be a `let`: `Sym.small` starts false (631, 2359), is set by the same decision that emits the declaration (4653–4658), and is used by `wide_bound` (4055–4062). The auxiliary counter is not the spelling returned by `place` (3421–3425, 4197–4200). Using `is_small` afresh in the planner instead would confuse two ranges (3438–3445). A function-return test below actually changes width with emitter.

At 4092–4103 and 4127–4129 the normalized start and end are used **before** the operation. `end - 1` is selected only when `start < end` at Int width, hence `end != INT64_MIN`. `INT32_MIN - 1` is now representable. No addition, access or source trap has been brought up to do the copying. A false flag does **not** short-circuit all subsequent `&=` statements: it matters that these are total helpers, including on reversed ranges or after failed proofs (3037–3051, 3064–3112, 3603–3627, 3966–3981). The nested `ok_sub`/`ok_last` route remains checked. Locally the end is already an `int64_t`; a step uses a checked-positive step and unsigned count with the last-index calculation inside the nonempty block (4104–4108, 4576–4588). I found no new stale-base, width, evaluation-order or first-failure defect.

**G0-L3 — yes for the requested guard and its reverse.** Both pass the unsuppressed warning check. Distinguish this from a general claim that every emitted comparison is warning-free: I can still break that claim in two ways (§3).

## 2. Independent directed runs

One small module, 32 calls per build. `ok` and `ok-opt` at K2 `c2b8628` and K2c, GCC and Clang C11 `-ffp-contract=off -DOK_NO_MAIN`, both `-O3` and `-O1 -fsanitize=address,undefined -fno-sanitize-recover=all`. K2c also `-Wall -Wextra -Wpedantic -Wshadow -Werror`; the K2 control without Werror because of the old slice warning. All 16 builds agreed with the checked expectations below; no sanitizer error. A first scratch expectation for the sibling example was wrong: the last pass starts at 1, so element 0 remains 2, not 3. Corrected the scratch oracle before comparison. No project expectations touched.

Here `A = -2147483649`, `M = INT64_MIN`, `Z = INT32_MIN`, `P = INT32_MAX`. Int output initially 77, zeroed `x[13]` with indicated logical length, real Host, success result 9 where applicable. All 13 elements checked, including the tail; failed calls kept 77.

| Calls | Attempt and result |
|---:|---|
| 2 | Original L1 `x[i*i+j]=12`, `0..2` around `0..12`: length 13 all 12, status 0; length 12 first 12 written, status 3. Local `bool ok_f3 = INT64_C(0) < ok_t2;` in the default C. |
| 6 | Original L2, `a=A`, `stop=Z`, one element: short `for` and `while` n=1,2,3 write 12, n=0 leaves 0; all return 9. `while` n=2, `a=A-1`: first write 12, status 3. |
| 2 | L3 `A..stop` with `stop=Z`, `start..2147483649` with `start=P`, index `j-a` with `a` the respective lower bound: one and two 12s. No warning. |
| 2 | Two narrow lets `a=Z,b=Z+2`, `x[j-a]=1; x[i*i+(j-a)]=2;` inside `a..b`: length 3 gives `[1,1,2]`; length 2 gives `[1,1]`, status 3. Two widened copies, both invariant and local range work. |
| 6 | Mixed `while` below: n=4, `M..M` and `INT64_MAX..M` no writes; n=0 `M..INT64_MAX` and `M..M+1` with NULL/0 no writes or trap. n=4 `M..M+1`: length 13 gives `x[0,1,9]=1,3,4`; length 2 gives `[1,3]` then 3. `v` is tested inside; `k*k` is local. |
| 3 | `let a=z[i]` inside `0..2`, `z=[Z,Z+2]`, `j in a..b`, `x[i*i+(j-a)]=12; x[0]=i;`: `b=M` empty, `b=Z+3` gives `[1,12,12]`. Separately `var b=A`, `j in b..stop` with `stop=Z`, `x[j-b]=4; x[0]=i;` then `b=b+1` each outer pass: `x[0]=0`, returns A+2. Both guards use `ok_g && local_test`. |
| 3 | `0..2` around `0..12` around both `a..b step u` writing `x[j+(i-a)]=3` and `a..b` writing `x[k-a]=5`. `M..M`, u=1 no writes; u=0 status 6 even though empty; `M..M+1`, u=2 gives 5 then eleven 3s. Saw both `ok_last` and `ok_sub` in the prologue. |
| 2 | Three siblings in `0..2`: product L1 with 1, `Z..Z+2` from two lets with 2 at `j-Z`, product L1 with 3. `[2,3,…,3]` or all zero if `continue` before all three. |
| 4 | Old `len(T[0..(0+0)]) <= -2147483649` false. Store, fill U32 and `f32_bits(f32_from_bits(len(b[0..end])))`: end 3 gives `[3,3]`, result 3; end Z status 3 with memory unchanged; NULL/0 and end 0 gives `[0,0]`, result 0. |
| 2 | `y[i-a]=f32((i+n)-n)` with narrow n=P and a=P−2, then n=3 and a=1, inside a short outer loop. Wide intermediate in the first, small path in the second: exactly the converted indexes, no overflow. |

```ok
fn mixed(h: Host, x: mut I32[], a: Int, b: Int, n: Int) -> Int {
    var k = 0; var v = 0;
    while k < n {
        k = k + 1;
        if k == 2 { continue; }
        if k == 4 { break; }
        for j in a..b { x[v + (j-a)] = k; x[k*k + (j-a)] = k + 1; }
        v = v + 1;
    }
    return 9;
}
```

Four more calls, both emitters and C compilers, strict sanitized K2c: replace `let stop=z[0]` by `let stop=last(z)` with `fn last(z: I32[]) -> Int { return z[0]; }`. Default C declares `int64_t const ok_v_stop`, `ok-opt` declares `const int32_t ok_v_stop` **and** places an int64 temporary before the guard (2508); both give 12 and result 9 at A..Z. Two constant lets for 0..12 in L1 leave a local test and write all 13. `for i in a..b { x[i-a]=f32(i); }` at Z..Z+2 and P−1..P+1 gives correct floats, including when the exclusive end cannot be a narrow counter endpoint.

## 3. Width audit: one remaining comparison hole and one self-comparison

`gen_view` (4166–4181, 4282) is right for the reported case. It evaluates and checks both ends before exposing a length; no second read, no pointer addition for `len`. With zero start, a nonliteral statically small end is materialized as int64. It can copy an already-wide value harmlessly. Pointer-taking uses can keep the original end: typed arguments, positive-length comparison, `size_t` cast or a 64-bit loop index (4186–4190, 4258–4279). Nonzero starts cast before subtraction. Reviewed the substitutions in `K2c-NOTES.md:45–65`, also `put_fits` 3774–3781, `f32_from_bits` 4226–4228, `put_narrow` 4248–4254, built-ins 4298–4333, arithmetic/bit/index lowering 4373–4440, and comparisons 4527–4535. No further wrong-width integer **calculation** found. The literal vs expression distinction still matters to diagnostics.

These are the five functions of my warning probe in order:

```ok
fn test(z: I32[], b: U8[]) -> Bool { let x = z[0]; return x < len(b[0..2147483648]); }
fn rev(z: I32[], b: U8[]) -> Bool { let x = z[0]; return len(b[0..4294967296]) <= x; }
fn self(x: mut I32[], a: Int) { for i in 0..2 { for j in a..a { x[i*i+j] = 12; } } }
fn lengths(x: mut I32[]) { for i in 0..2 { for j in len(x)..len(x) { x[i*i+j] = 12; } } }
fn same32(x: mut I32[], z: I32[]) { let a=z[0]; for i in 0..2 { for j in a..a { x[i*i+j] = 12; } } }
```

- **W1, old, including K2.** At 4175 `to` can itself be a *wide literal*. The outer node is `B_LEN`, not `E_INT`, so 4530–4531 do not widen the narrow opposite operand. Generated lines 78,97 (`ok`), 89,108 (`ok-opt`): `ok_v_x < INT64_C(2147483648)` and `INT64_C(4294967296) <= ok_v_x`. GCC `-Wtype-limits`, Clang `-Wtautological-constant-out-of-range-compare`. No huge allocation needed to reproduce. Materialize an out-of-I32 literal length in this arm too, or track the emitted operand form when deciding to widen. Do not optimize away `ok_slice`.
- **W2, K2b and K2c, not K2.** The guard at 4127 can spell `ok_v_a < ok_v_a` or `ok_n_x < ok_n_x`. Both compilers `-Wtautological-compare` at 111,149 / 122,160. This is *not* a type-limits error. Distinct names equal at run time don't trigger it; nor does `same32` in K2c, where the two widened operands are distinct. For identical known invariant operands use a saved 64-bit operand or a provably false nonempty test. Don't fold two arbitrary source expressions by spelling.

Both warnings fail the strict build of the probe on both emitters. Without Werror, GCC and Clang `-O1` UBSan on all three revisions: first two return 3 for a one-byte `b` with Bool result unchanged, last three return 0 and leave the element Z untouched (`a=M`; `same32` aliases the input). No UB or behavioral regression. I distinguish these from G0-L3 because that specific asymmetric guard comparison is fixed, W1 predates K2b and W2 is independent of width, and no shipped kernel has either warning. Require both as unsuppressed regressions at K3a acceptance, not a second K2c round.

## 4. Test gap and switches

**Adequate for this gate; not an exhaustive product or an independent implementation.** `hoist.py:73–171` has the Python-directed examples and text assertions; 175–224 builds `7 × (9 × 8 + 10 × 3 × 3)` functions, not all bodies × every bound pair × every change. 226–267, 297–344 compare three translations in process, with exact-sized x or NULL, both mutable buffers, status and result including 77 on failure. They do not compare the read-only z after the call. `places` (269–294) requires all nine **source-labelled** width pairs for “before” and the three locations for six surrounding shapes; “own preflight” is a separate control. It does not derive widths from C declarations, require every pair in every location or prove each branch ran. The direct width checks and my emitter-dependent witness help. Add a declaration check for the labelled narrow names and assert the split count before `zip` when editing this test.

`OKLANG_PREFLIGHT` is **one compiler-build macro**, default 2 (62–66). 1 prevents `can_hoist` at 4041; 0 short-circuits before planning at 4588. 0 keeps ordinary static proofs, not a forced trap check at every access. Both references share static lowering, checker and C compiler. My 32 cases also passed GCC UBSan at each explicit level for both emitters: counts `(g,f,w)` = `(0,0,0)`, `(0,14,1)`, `(11,14,1)` respectively; 2 byte-equal to default. Only the tests define the lower settings (`hoist.py:61–69`, `random_buffers.py:671–674`), on separate executables. No OkLang option, runtime read, generated-C flag, or default Makefile route (`Makefile:1–12,30,67`). A shell variable of that name alone has no effect. **Not locked out**: inherited `CFLAGS` explicitly defining the macro when building `ok.c`, even bare `-DOKLANG_PREFLIGHT` (=1), selects a reference. No ordinary build picks it up from running tests. Pin the host compiler flags on refresh; if a hard ban is wanted, require a second test-build define.

`random_buffers.py:377–414,642–650,684–711,725–727` adds short nested loops and both references against the model, not just a forced false flag. No `-Wno-type-limits`; the random job still suppresses self comparisons, with Clang's out-of-range constant diagnostic restored. `hoist.py` uses the full `tests/records/run.py:33–38` warnings. `guarded.py:9–30,46–60` checks replacement counts and grouped pointers, and tests equality **inside** the counter helper; `tests/run.sh:2239–2241` counts the second forced variant too. The counter claim at `K2c-NOTES.md:85` is too broad. `run.py:215–220` and `buffers.py:209–222` apply it across the indicated sanitized variants. `hoist.py:240–267` applies it to g but not a (near), c or w; `random_buffers.py:644–649` to san and near, not wide. The count probe in §2 has `ok_counter` but **no `ok_w`**, so `not_narrow` can leave an executable counter uninstrumented. `guarded.py:33–43` checks selected arithmetic spellings, not comparisons, parenthesized expressions in general, or future fields. These are useful tripwires, not a type proof. Apply `counting` to every sanitizer variant with a live helper, or narrow that claim; preserve an uninstrumented optimized run.

## 5. Equivalence and timing

I accept the K2-equivalence argument for the repaired lowering on a C implementation meeting the contract. No source-rule change, old-mode change, new integer UB, value/status/order difference or lost local proof found. This is not a proof for every program, a promise of universal `-Werror` cleanliness (W2), or a certification of the installed optimizing Clang for L1.

I independently compared `emit` and `header` byte for byte, K2b vs K2c, both emitters, for BreadMix `0966312`'s `src/transport/source_fade_mix.ok`, `tests/bench/ok/{mixer_kernels,resample_loop}.ok`, and the session `k2b/pcm_convert_loops.ok` form (scratch reconstruction verified against SHA256 `b9f170c607ebb0270dfe46d39f86075fcf7b6755d848c5c9151f179244246582`). **All 16 pairs identical.** Also identical for `src/server/ws_code.ok` and OkCore `tests/v8/{buffers,kernels}.ok`. Compiled the five BreadMix outputs for each emitter with GCC and Clang, `-O3` and `-O1 -fsanitize=address,undefined`, `-DOK_NO_MAIN -ffp-contract=off` and BreadMix `Makefile:59–62` warnings with Werror: clean. No vectorization remeasurement or new P3a runtime claim.

**Skip repeating indicative timings.** Same inputs to the same C build give no K2c emitter delta to investigate. That does not substitute for the actual vendored build, vectorization check, correctness, or the deciding run. Keep `plan/review-fable-G0.md` §§5–6, including P3a-R, T0–T4 and every look-again trigger: 16 judged kernels per compiler, floor 0.97–1.03 each layout, each layout and aggregate kernel median ≤1.25, geometric mean ≤1.10 for automatic acceptance. Keep `resample_loop_outer`; array inside is diagnostic only. Coordinator decides on the actual tables. A changed compiler/flag set needs its own confirmation.

## 6. Clang: an LLVM wrong-code bug, not an oracle exception

C11 core §6.5.5p5 alone would not justify division by zero; Annex F.3 supplies IEC division. [source](https://port70.net/~nsz/c/c11/n1570.html#F.3) Clang explicitly defines floating division by zero to produce infinity or NaN and excludes it from ordinary `-fsanitize=undefined`. [source](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html) `-ffp-contract=off` is not permission to assume no NaNs, and this example isn't even a multiply-add. [source](https://clang.llvm.org/docs/UsersManual.html) The measured translation unit also advertised `__STDC_IEC_559__=1`, `__FINITE_MATH_ONLY__=0`. OkLang requires more than generic C11 (proposal L1, `GUIDE.md:657–661,699–706`, 4376–4379, 4827–4838).

With an external caller, plain `float one(int64_t n) { return 0.0f / (float)n * 0.1f; }`, `-std=c11 -ffp-contract=off`: for −1,0,1 GCC O0–O3 and Clang O0 give −0,NaN,+0; Clang O1–O3 gives −0,**+0**,+0. Also fails for double and for int32 input. Division alone, a float argument rather than converted integer, or storing the quotient through volatile restore NaN in this reduction. Explicit `-ffp-model=precise` followed by contraction off (override warning) and `-fhonor-nans -fno-fast-math` at O2 did not fix it. Clang strict FP did in this probe; not a prescription for the build.

Stronger than inferring it from assembly: before optimization Clang emits plain `sitofp`, `fdiv`, `fmul`, no fast flags. **`opt -passes=instcombine -S` alone** on this standalone LLVM 23.1.5 input, without C, target assumptions or attributes, reproduces the bad transformation:

```llvm
define float @one(i64 %n) {
  %x = sitofp i64 %n to float
  %q = fdiv float 0.0, %x
  %y = fmul float %q, 1.000000e-01
  ret float %y
}
```

`%q` becomes `call float @llvm.copysign.f32(float 0.000000e+00, float %x)`, then `fmul nnan ninf`. `default<O1>` does it too. The input has no `nnan` license; a zero denominator is possible. [source](https://llvm.org/docs/LangRef.html#fast-math-flags) This is a suitable upstream reduction. I have not filed an issue.

```ok
fn one(n: Int) -> F32 { return 0.0 / f32(n) * 0.1; }
fn two(n: Int) -> F64 { return 0.0 / f64(n) * 0.1; }
fn see(n: Int) -> Bool { return is_nan(0.0 / f32(n) * 0.1); }
fn three(n: Int) -> Int { return trunc(0.0 / f32(n) * 0.1); }
fn four(x: mut F32[], n: Int) { for i in 0..12 { x[i] = f32(i) / f32(n) * 0.1; } }
fn five(x: mut F32[], n: Int) { for i in 0..len(x) { x[i] = f32(i) / f32(n) * 0.1; } }
```

For n=0, length 12, output 77, **both emitters at K2, K2b, K2c**: GCC O3 gives NaN, NaN, true, **status 9 / 77**, `[NaN,+Inf,…]` in both loops. Clang O3 gives +0, +0, false, **status 0 / 0**, `[+0,+Inf,…]` for the fixed loop but `[NaN,+Inf,…]` for the length loop. K2c default at Clang O2 same failure; O1 with and without ASan/UBSan/float-cast-overflow loses the scalar NaNs and trap but both loops start NaN. O0 and O3 strict give expected results. Generated default lines 73–75 are separate `(float)ok_v_n`, `0x0p+0f / ok_t1`, `ok_t2 * 0x1.99999ap-4f`. This is not literal rounding, signaling NaN transport or a payload difference.

`float_model.py:95–101,155–156,165–169` correctly gives NaN. `random_buffers.py:595–603` allows two NaNs to differ, not NaN versus zero. Do not teach it this bug, remove seed 3, exclude n=0, or certify by comparing two miscompiled versions. A9.3 allows any arithmetic NaN **only against another NaN**; movement stays bit-exact. Identical C and port bugs can hide an L1 failure, and equivalent loop shapes above can disagree. The exact reduction is not in these G0 kernels: PCM divides by positive constants (`k2b/pcm_convert_loops.ok:31,37,45`); `source_fade_mix.ok:19` divides by a positive float step; no such division in the mixer or resampler loops. This is a toolchain condition, not evidence for changing G0 flags now.

## 7. Acceptance conditions by package

The original `plan/review-astra-G0.md` conditions and `plan/review-astra-v2.md` GC/package checks stand. The following gives their scope and additions. No language amendment.

- **P3a-R / coordinator:** retain Fable's refresh, bits, checks, thresholds and review rules; notify the owner of the LLVM reduction now. Do not silently change shipped flags. For any port that can exercise the failure before freeze, require an independent expected-value case and a passing toolchain/mitigation before accepting that port.
- **K3a:** keep snapshots, one evaluation per index, RHS before target checks, checked links and distinct rows, recursively plain self-copy/clear, size/stride/padding and old-local exemptions. Keep numeric types closed. Do not reuse immutable-record field equality or name-hoisting for mutable paths. **Add W1 and W2 fixes/tests** above under strict warnings for both emitters/compilers. Carry actual C width through new field captures, including the K2/opt call-width probe. **Test maintenance:** cover live counters in the sanitized references/variants or document the exact coverage. **Pin the FP reproducer** (C and Ok, including `trunc`, dynamic input and both loop shapes) as a separate visible toolchain diagnostic now; record any known failure as such, not as a passing language result.
- **K3b:** unchanged. Re-read descriptors; NULL/negative effective length zero; preserve `is_null`; protect lengths and ancestors and split descriptor/element authority. No field preflight or grouping as a buffer parameter. Test `ref`, aliasing, re-entry and all L23 pins through cleanup. A field spelling never licenses `outer_bound`.
- **K3c:** unchanged. Check real member address types, dimensions, sizes, base and member alignment, flex and hidden-union cases; direct-member audit, no row flattening or byte access to descriptors, Size distinct from U64, explicit constant mapping and one view.
- **K3d:** unchanged. Alias-mutation and ABI spies, linked counts/extents/minima/nullability, handle/Text lifetime and no escape, sentinels and re-entry. Both reviewers before K4a.
- **K4a/b:** keep explicit matching header/ABI selection, transitive graph/link and limit tests, no imported-body assumptions, RT and compound order, first trap through inline and units. Adapt the `int ok_fn_`-based instrumentation (notably `guarded.py:37,51`) when testing 64-bit unit returns; assert nonempty coverage in each mode.
- **K4c / before freeze:** keep offline checksum rebuild, shipped strict warnings, L5 array report, guide and A18 duties. **Require the pinned FP checks to pass on the supported GCC and Clang builds** under actual production and sanitizer options, and recheck the reported seed-3 failure on the affected configuration. Use a verified fixed Clang or a reviewed, tested mitigation; document the affected toolchain and guard the build against silently shipping it unmitigated. If flags/compiler/emission change, rerun affected GC, A9 and performance gates with the actual replacement. If unresolved, escalate to owner before freeze, not a waiver of L1 or A9.
