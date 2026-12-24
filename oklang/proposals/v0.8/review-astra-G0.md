FIX FIRST

**G0, language part — do not start K3a on `c893e5d`.** Even assuming the coordinator and the other reviewer confirm B6 on the quiet machine (both compilers: equal bits, every intended shape ≤1.25, geometric mean ≤1.10), two valid programs block this vote. K2b can emit a reference to a non-existent variable, and it can do signed 32-bit subtraction where only 64-bit subtraction is justified, even when the source loop runs zero times. Both are in the construction of an inner preflight, not in the timing results. I would keep the K2 design and the K2b optimizations subject to K2c below. No change to the approved language is needed.

Scope: `plan/oklang-proposal-v2.md` and `plan/review-astra-v2.md`; OkCore `16b568a` → `c2b8628` (K2) → `c893e5d` (K2b). Bare line references below are `oklang/src/ok.c` at **c893e5d**; test filenames are under `oklang/tests/v8/`. I used the Git objects, not a checkout of the branch. Small serial scratch compilations only; no suite, fuzzing, timing run or repository changes. Counts from the two sets of notes are the authors' results, not reruns.

## K2c — required before K3a

### G0-L1. Emit a guard if and only if its users have a definition

```ok
fn probe(x: mut I32[]) {
    for i in 0..2 {
        for j in 0..12 { x[i * i + j] = 12; }
    }
}
```

K2 emits compilable C. K2b `ok` emits `bool ok_f3 = ok_g3;` (generated line 61, GCC error); `ok-opt` line 72, Clang also rejects it. `emit` itself succeeds. The short outer loop has no preflight. The two literal inner bounds qualify as `outer` but take the constant range arm (4058–4084); the product is local, not a changing name plus an invariant. No code goes in `before`. The test uses `ok_g` at 4102, then 4106 returns without declaring it at 4108–4109. This is not a question of a C compiler optimizing away an unused declaration.

**Fix:** make the use and emission decisions agree. For example, if `before.len == 0` use the ordinary local start/end test even for `outer`. Otherwise define `ok_g` before the enclosing loop and use it, combined with the local test if the endpoints are not both invariant. Do not just set the guard true or discard the local proof. Compile this case with both emitters and C compilers. Test 13 elements (all 13 become 12), 12 (status 3 after the first 12 writes), and a skipped inner loop. Include a non-affine expression and a version with other hoisted work, so neither side of the decision is lost.

### G0-L2. Do the hoisted bound calculation at Int width, including in a skipped loop

```ok
fn probe(x: mut I32[], n: Int, a: Int, z: I32[]) -> Int {
    let stop = z[0];
    for i in 0..2 {
        for j in a..stop { x[j - a] = 12; }
    }
    return 9;
}
```

Single-element `x = [0]`, `z = [-2147483648]`, `a = -2147483649`, `n = 0`, result slot initially 77. The argument `n` is unused here. K2: status 0, `x[0] = 12`, result 9. K2b: GCC C11 `-O0` with nonrecovering UBSan stops at generated line 61: `-2147483648 - 1` is not representable in `int`. `stop` is an `int32_t` let (4633), unlike the local int64 end temporary in `gen_for` (4556–4558). `outer_bound` (4042–4046) substitutes the narrow name. In `const int64_t ok_h4 = ok_g4 ? ok_v_stop - 1 : 0;` (4081), the destination type is too late. A true `start < end` excludes **INT64_MIN**, not **INT32_MIN**. `ok_least`/`ok_end` cannot repair this earlier calculation.

The following is an independent zero-pass witness, with a live Host supplied by C and the same other arguments:

```ok
fn probe(h: Host, x: mut I32[], n: Int, a: Int, z: I32[]) -> Int {
    let stop = z[0];
    var k = n;
    while k > 0 {
        for j in a..stop { x[j - a] = 12; }
        k = k - 1;
    }
    return 9;
}
```

K2: status 0, `x[0] = 0`, result 9. K2b: same UBSan finding at line 66 (`ok`) and 77 (`ok-opt`), **before the first while condition** (4521–4526, 4596–4602). Thus forcing `ok_f` off at its local declaration is not an independent checked reference for the hoisted prologue. No particular wrong status or memory value after undefined behavior is asserted.

**Fix:** normalize hoisted start/end operands to int64 before the comparison and arithmetic, e.g. save narrow names into `const int64_t` temporaries in the outer prologue. At minimum the subtraction itself must be 64-bit, guarded as now; do not move it outside the nonempty test. Use the normalized values also for the guard (G0-L3). Keep the checked subtraction/`ok_last` route for nested ranges (3039–3044, 3965–3973). Audit every other textual substitution of a narrow name into arithmetic. Include both programs above, zero/one/many outer passes, `break`/`continue` before the inner loop, and reversed/equal bounds including `INT64_MIN`. Test against a reference with no hoist at all, not just a false `ok_f`. Under sanitizers both emitters must match status, result slot and whole memory, including a failing access after earlier writes.

### G0-L3. Protect the warning check while fixing G0-L2

Change just `a..stop` in the two-pass program to `-2147483649..stop` (keep `x[j - a]`). GCC `-std=c11 -Wall -Wextra -fsyntax-only`: K2 clean; K2b generated line 60 warns `-Wtype-limits` (always true) on `(-INT64_C(2147483649)) < ok_v_stop`. This is a **new** example, not the old slice warning. Use 64-bit temporaries or a soundly simplified comparison at 4107–4109. Add this to the normal unsuppressed warning-as-error tests, including the reverse operand-width arrangement. This is part of the same width fix, not a request to redesign the language or suppress diagnostics generally.

**K2c acceptance:** regression fixtures above, both emitters, GCC and Clang, normal and sanitized, ordinary GC and legacy comparisons, and renewed language review of the patch before proceeding. Keep the actual B6 inputs pinned. If K2c changes the emitted kernels, confirm the gate on those outputs; if identical, document the comparison for the coordinator. A green timing table alone cannot clear L1/L2.

## What I accept, and why

### K2 semantics, proof obligations and choices

- **L2/L5/L8.** `check_place`, `accepts`, `check_element`, `check_slice` (2407–2419, 2435ff, 2532–2562), the storage helpers (3185–3203) and direct accesses (4395–4413, 4471ff, 4606–4620) distinguish element representation, value type, fixed size and write authority. Only a fixed extent with a nonnegative index range strictly below it earns the static exemption; a parameter's size sentinel is not a positive extent. U64 uses signed bit mapping on read, unsigned conversion on write, never on lengths. Sizes are bounded before accumulating bytes (79–80, 1341–1346); a declaration initializes every time (4623ff). Tables have checked items, exact arity and read-only type (1619–1644), not mutable locals. The aggregate budget and additional kinds of elements are future work, not an excuse to use storage bytes as a general value type.
- **L2/L21/L22.** `gen_view` (4138–4153) computes the ends and checks the slice even for `len`, before adding an offset. Zero offset does not add to NULL; a positive, checked endpoint can give a one-past empty view. `bytes` excludes the terminator. At 3203–3225 `memmove` follows equality and positive count; `memchr` is bounded, missing zero is status 3 even for a mismatch, and only the immutable Text goes to `strlen`. This assumes valid C extents, representation, alignment and lifetime under L22/L23 on the supported targets. `gen_move` (4220–4254) resolves destination then source/value, checks fit even when empty, uses zero bytes only for an all-zero representation, otherwise typed stores. Stores at 4606–4620 evaluate target index before RHS, check target then fit unless already proved, and only then store. Loads are captured at the use, not cached over writes. No `restrict` assumption. A failed preflight is not a source trap: fallback starts normally; helpers return the first actual failure, with prior writes retained and no early `*ok_out` (3337, 4577–4591). The two K2b errors above prevent claiming that equivalence universally.
- **K2-1 met.** Positive numeric test at 485, 2450ff and `buffers.py:56–64`, not a blacklist of known aggregates. Keep it for L21 when extending element kinds. A plain state assignment is not permission for general descriptor moves.
- **L11 / K2-2 met in design and K2.** The ordinary range is not itself permission to delete a trap (1941–1996). At 3764–3829 a dynamic proof of value fit belongs to `ok_f`; proof of each participating operand and intermediate belongs to `ok_w` or a static fact. A parent either checks its operands or takes away their narrow marks. Only varying add/subtract/multiply and negation get that dynamic arithmetic permission. A cancellation like `(i + big) - big` cannot justify a narrow first addition; a wide invariant subexpression can feed a narrow outer one. `gen_arith` (4345–4364) widens operands *before* operating when needed. Static small `/` and `%` require the independent positive-divisor proof; `INT32_MIN % -1` is not raw narrow `%`. Shift safety is independent too: fitting the result of `0 << 32` doesn't permit a 32-bit shift. `ok_f` failure takes the ordinary checked path; failure of only `ok_w` retains the wide intermediate. Unknown or invariant operands can stay 64-bit without weakening other checks. I found no separate K2 conversion error.

**Disposition of all 16 decisions** (`K2-NOTES.md:78–93`):

| No. | Disposition |
|---|---|
| 1–3 | Accept `write_at`'s actual Bytes contract, buffer built-ins as argument positions (including checked `len`), both slice ends required, no chained slice or slice of `bytes`. No implicit writable promotion. |
| 4–6 | Accept one-dimensional numeric locals in K2, sum all declarations even in disjoint blocks, positive Int constant expressions as sizes. Do not infer an L4 field-dimension restriction from K2. |
| 7–8 | Accept explicit exact table size, checked constant Int expressions and directly rounded signed float literals, no trailing comma or constant evaluation of table accesses/lengths. These are grammar choices within L8. |
| 9–10 | Accept `mut` only for explicit buffer types here and a storage-only diagnostic for bare `U8`; retain visible-name priority. K3a adds state authority separately. |
| 11–13 | Accept argument/fit order, positive-zero-only byte clearing and numeric allowlist. In particular negative zero and empty-view fit are observable. |
| 14 (deviation 1) | Accept two fast versions. L11 constrains each omission, not the number of loop bodies. `wide` does not mean that a statically safe small operation must be widened. |
| 15 (deviation 2) | Accept unchanged 64-bit conversion when not a candidate. There is no unproved narrowing. Distinguish not attempting a specialization from failing a runtime proof that licenses one. Document this distinction; no proposal amendment. |
| 16 | Accept only as an out-of-contract note. Do not promise a universal no-op: different lengths can still give 3, and `fill` evaluates/checks its value. Negative lengths are invalid inputs here, not a new empty-view rule for parameters. |

**Deviation 3:** accept the additional `max`/`abs` proofs (2036–2043, 3894–3921, 4270–4284). The `0 - x` range must succeed before omitting an `abs` check; `INT64_MIN` cannot pass it. This is an independent emitter improvement, not a promise to preserve every intermediate development snapshot. I interpret L11's older C together with L12/L24 as protecting the frozen v0.7 baseline, not K1a/K1b text. Keep that baseline hard. No two-reviewer text revision requested for any of the three. The adjusted guide count and relocated slice rejection (`tests/run.sh` old 2007, 2424; `legacy.py:37ff`), two longer diagnostics (`float_cases.py:197ff,220ff`) and explicit comparison mappings (`compare.py:150ff,344ff`) are justified, not a license to ignore successful old outputs.

### K2b proof review

**Counters** (3230–3238, 3805–3841, 3952–3979, 4093–4095, 4169–4172, 4533–4585). Accept `ok_counter`. It is a choice of representation, not of language result. The extra count is for unit steps only, when start and **exclusive end** fit, statically or on the active guard. Out-of-range fixed endpoints can instead omit the extra count. The two start equal, the update increments both once, including on `continue`, neither on `break`. Last update can reach `INT32_MAX`, never one beyond; `INT32_MIN` is a valid start. An end of +2^31 cannot authorize the extra increment even though the last body index fits. An out-of-range dynamic start is not eagerly narrowed on the unselected path. Inner counters require both bound ranges even for a possible empty loop. General steps use positive-step checked unsigned distance/pass arithmetic, not a final overflowing signed increment (3034–3044, 4540–4565); no Int endpoint at +2^63 exists. Reversed/empty top-level ranges don't run the body. The guard construction bug is separate from this induction. `buffers.py:209–223,247–275,546` exercises both helper choices by reversing the conditional as well as observing the generated form. Add an assertion in instrumented tests that `(int64_t)n == i` at every helper use; comparing float results alone can miss adjacent integers.

**Neighbours** (3694–3749, 3855–3860, 4395–4413, 4471ff, 4606–4620). Accept for the present place grammar. Each member must independently be valid. Group key is buffer symbol plus structurally equal residual expression, not text that might refer to another binding. Calls and element reads are not treated as equal residuals. The peeled signed literals are bounded, as is expression depth (75, 955); the minimum offset is an actual proved member. It is not an extrapolation to offset zero. The first index is computed as one signed 64-bit sum before pointer addition, the final displacement is nonnegative. Negative constants and `literal - name` are not interchangeable. This is a common pointer *expression*, emitted at each actual access, not a speculative pointer or a cached load at loop entry. Even if the minimum member is skipped, its bounds proof must cover the residual values; for changing names only unconditional, conservative value ranges suffice. Empty/NULL parameters cannot prove an executed element. Fixed arrays and tables have real extents. Same-type aliases, dependent stores and overlapping slices retain order. Do not generalize symbol equality to field paths.

**Bit operations** (2001–2021, 2097–2193, 3112–3133, 3432–3442, 3934–3938, 4370–4392). Accept. `&` with a nonnegative operand is bounded by that operand, `|`/`^` use an all-ones upper bound for two nonnegative ranges, otherwise no optimistic sign inference. A shift needs 0..63; for left shift both endpoints must fit at the greatest count, including sign. Left magnitude increases with count, arithmetic right shifts move toward 0 or -1, hence the sign-dependent endpoint choices. Count 0 is identity, at 63 only 0 and -1 survive left shift; invalid counts retain 10, left overflow 1. Signed negatives are not shifted with raw signed C left shift. The masked rewrite requires an I32 source, counts 1..31 and `0 <= mask < 2^(32-max_count)`; every changed high bit is discarded. No such rewrite at 0, 32 or 63. The suboperands are still evaluated, and a bound on the result does not suppress their own checks. The second range/safety is used only in planning/fast emission, not for accepting new source.

**Hoisting** (3242–3253, 3559–3678, 3952–4047, 4075–4110, 4521–4529). The interval algebra is sound on the supported targets; the *emission* is not, as above. For base `v` and offset `[l,h]`, intersect `v >= from-l` and `v < n-h`. Wrapped unsigned subtraction with the signed comparison checks which boundary is unrepresentable. A lower limit below MIN or upper above MAX adds no constraint; lower above MAX or upper below MIN yields an empty interval. The initial exclusive MAX conservatively excludes MAX itself. Each intermediate sum must fit, not just the final index; the immediately redundant sum test can be replaced only by the same, stronger index limits (3606–3612). Overflow computing an offset turns off the outer proof, never reports an early trap. Other forms are materialized with checked range helpers; e.g. divisors are guarded against invalid intervals (3061–3091). This assumes the supported unsigned-to-signed wrapping conversion as in existing range helpers.

The assignment walk descends both branches and nested loops, fails closed on too many names and covers writes before or after the use. A `var` assigned inside the target loop cannot be taken at its entry value. A name changing only in the enclosing loop can be tested afresh **inside** it immediately before the inner loop (4096–4099); the bounds on that name are what move. No call can reassign a K2 local scalar. Buffer contents are not invariant, but a parameter's length is. `break`, `continue` and branches only remove passes; proofs don't depend on reaching one. The hoisted portion can execute even before a false `while` test, so it must be total even when none of its results is used. G0-L2 refutes exactly this obligation. I found no separate stale-name error under K2's rules.

## “Emitter only”, warning coverage and test gaps

No new source syntax, type or Ok diagnostic rule found. Literally there is checker work (`ranges_closer` at 2905, shared shift calculation at 2703), but it supplies emitter facts. I found no other change to defined results, first status, source evaluation order or output publication. **Reject the unconditional equivalence claim**: losing compilability and executing undefined arithmetic are each disqualifying. These failures are reproducible without a large program or timing measurements.

I compiled small representative `kb_ramp`, `kb_gain`, `kb_fade`, `kb_resample` (`buffers.ok:51–62,112–132`) plus the S32 read and write bodies of `k2b/pcm_convert_loops.ok` with the two K2b emitters, GCC and Clang C11 `-O2 -ffp-contract=off -Wall -Wextra -Werror`: clean. This is not a certification of every BreadMix translation unit. I also checked:

```ok
const T: U8[1] = [0];
fn probe() -> Bool { return len(T[0..(0 + 0)]) <= -2147483649; }
```

GCC warns on **both** K2 and K2b, generated line 27. A zero-start slice can return the narrow end directly (4147); the comparison widening decision at 4506–4510 is based on the language range, not necessarily the C operand type. `random_buffers.py:661–663` therefore has an understandable reason for the flag, but it **is** a loss of diagnostic coverage for all programs in that job, including G0-L3. It does not weaken the memory oracle or ordinary builds. Require strict directed coverage as above; advise removing or narrowing the exemption by tracking actual C widths and repairing that older case before freeze. `buffers.py:546`'s expectation and the operator fixture rename are appropriate.

Test quality: substantial. See `K2-NOTES.md:97–109`, `K2b-NOTES.md:151–171`, `buffers.py:56–64,174–223,247–335,369–508,638ff`, `guarded.py:5–17`, `random_buffers.py:600–611`. The whole-memory model, checked and not-narrow variants, exact conversions, direct 128-bit limits comparison, pointer-formation instrumentation and constant/bit boundary tests complement one another. The reported first passes (73/92 and 51/79) and follow-ups (12 and 18 substantive gaps) support that view, not completeness. The missing cross-product is **which guard exists × where the test executes × actual C width of its operands**. An `Int` parameter is not an `Int` let stored as `int32_t`. Include small outer loops and Host `while`, no hoistable body, only local products, mixed affine and local proofs, zero and skipped passes, and changing bases before/after the inner loop. Require the K2c cases above. Also recommend checking the count of actual substitutions in forced variants, coverage of grouped-pointer instrumentation after formatting changes, and a no-preflight reference build: editing only `ok_f` still runs `ok_g` and shared static lowering. A useful control I compiled: replacing `0..2` with `0..n` in G0-L2 lets the enclosing preflight cover both loops; both compile cleanly and K2b uses checked `ok_sub` instead. A `while` without Host was correctly rejected, not a counterexample.

## Conditions after K2c

These supplement, not replace, v2 GC and the package conditions in `plan/review-astra-v2.md`. The interned type/element/mutability split, checked place entry points, `View {p,n}` and two ranges are a usable **starting point after repair**. The following are acceptance conditions, not requests to implement K3 inside K2c.

- **K3a:** Separate resolution of paths from captured values. At 2408ff, 3423–3425, 4138ff, 4422–4428 and 4606ff the old single-name/string operand assumptions are insufficient. Save scalar reads now, evaluate each index once, delay assignment target checks until after RHS, check each link before addressing, keep rows distinct. Resolve both places before copying, allow self-copy, typed zero/clear and recursively plain only. Check dimension products and target sizes including padding against the shared new-local budget; exempt old locals. Keep `is_number` closed. **Do not reuse** `field_range`'s immutable record rule (3668–3671), `is_same`'s field recursion (3711–3716), or a possibly absent `e->a->sym` (3738) for state paths. Give mutable fields only their storage range in both analyses, visit every path/index, default unknown to full range and checked. Test `s.x + bump(s)`, aliasing and equal dynamic indexes in normal and forced copies.
- **K3b:** Do not hoist or group buffer fields as parameters (`3880–3884,4042–4046`). Re-read descriptors on each use, effective length zero on NULL or negative, preserve `is_null`, keep each field access checked, and preflight only after passing a resolved view as a parameter. Protect the length and ancestors by every route, separate descriptor and element authority, bind `ref` once only through fixed paths. Exercise overlapping activations, aliases, C re-entry and L23 pins through cleanup. Name-based assignment scans cannot establish immutability of referenced storage.
- **K3c:** Check actual member address types, dimensions, sizes and alignment including base alignment, singleton flexible members and hidden union cases; audit direct non-union members where assertions cannot tell. No flattened rows, no byte view of descriptors; Size is not U64. Preserve the one-view and explicit constant mapping rules.
- **K3d:** Treat calls as potentially mutating through any alias. Validate linked counts, extents, minimums, nullability and handle/Text lifetimes before C entry; no borrowed escape. Test with C spies, result-slot sentinels and re-entry. Then the joint review, not an automatic pass to units.
- **K4 reporting / before v0.8 freeze:** retain the L5 array-in-loop report and the guide advice (`oklang/GUIDE.md:523`); keep unsuppressed GCC/Clang warning checks on actual shipped kernels. Do not infer invariants from imported bodies.

## Resampler

Leave the array **before** the loop. `k2b/G0-TABLES-after.md`, first table: indicative medians 1.152 / 1.175 there, versus 1.374 / 1.288 inside, geometric means 0.845 / 0.863. This agrees with the L5 programming rule. There is no reason to relax zero-on-declaration, aliasing, ordered sums or float rules, or to require a new language feature. Retain the inside version as a diagnostic and the intended version as a regression case. Only consider removing a redundant clear later with an independent definite-overwrite proof including partial exits and calls. Quiet B6 confirmation is still necessary; it is not this vote.
