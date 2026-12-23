# Response to the reviews of proposal v1

Answers to `plan/review-fable-v1.md` (F-R1 to F-R17) and `plan/review-astra-v1.md` (A-R1 to A-R13). "Where" names sections and IDs of `plan/oklang-proposal-v2.md`; changed text there carries the same marks.

**Result:** 30 required changes: **26 accepted, 4 accepted in another form (F-R1, F-R3, A-R4, A-R6), 0 not accepted.**

## Where the two reviews asked for different things

| Problem | One design in v2 | Why it satisfies both |
|---|---|---|
| Dangling view (F-R1, A-R4) | L23: *what C hands to an OkLang call stays put until that call returns.* No comparison of paths or types | Fable's counterexample needs a C function that moves memory during the call, and so does each of Astra's; none may do that. Growing happens in C between calls. Fable's re-read of pointer and length stays as a second line of defence |
| `text(b)` (F-R3, A-R5) | Removed everywhere. `text_len(b)` and `text_is(b, t)` read only inside the view | The stricter form. 70 of 116 `strcmp` lines compare with a literal; paths are built where they are opened, in C |
| `fmt` (F-R10, A-R12) | L19 withdrawn. A19 and section 3.3 name the sites; "Moves" is lower | Fable's second alternative and Astra's request |
| `rt fn`, trap location (F-R9, A-R12) | L17 and L20: must-have in v0.8, contracts written out | Fable's stage, Astra's list of permitted operations, a hook without shared state |
| Preflight and state fields (F-R2, A-R6) | One paragraph in L4, one evaluation model in L22 | Fields are never a proof inside a loop; only values that nothing can change are |
| Unions, `_Generic` (F-R5, A-R8) | L10: checks by address, all fields apart, `at` removed | A union member cannot be named, so an integer cannot become a handle |
| Ranges across units (F-R8, A-R9) | L9: only inside the defining unit and for `inline fn` | The same rule in both reviews |
| Exports and NULL (F-R6, A-R10) | L14: NULL is trap 12, or `null VALUE`; one hook call; the result is checked inside the checked function | Both contracts in one text. Null handles and texts stay status 8 |
| `defer` (A-R11; Fable approved v1) | L15: Astra's narrow form | Narrower than what Fable approved |

## Fable

| Change | Answer | Where | What changed |
|---|---|---|---|
| F-R1 | **Accepted in another form** | L23, L4.7, A15 | The hole is closed by the promise instead of a rule by type. Your rule plus duty is sound too, but once C promises never to move the memory, the type part refuses only safe programs. Your third sentence (pointer and length read at every access) is in |
| F-R2 | Accepted | L4 "Preflight" | Your text, nearly word for word, with the idiom for the guide |
| F-R3 | **Accepted in another form** | L2 | Stricter than your rule: `text(b)` is gone, because Astra asked for that and the port can live with it |
| F-R4 | Accepted | L4.1, L4.2, L4.4, L4.9 | NULL has length 0; `is_null`; writing depends on the field's `mut`; `len` may be a constant or a nested field and is protected; extern states as fields; no copy or clear with buffer fields |
| F-R5 | Accepted | L10, L9 `ok graph` | Address form; no overlap, for *all* pairs of fields; one view per C type; cast in `extern const`. `at` paths are removed, which is stricter |
| F-R6 | Accepted | L14, §2.0 | Status 12 `OK_NULL`, `null VALUE` |
| F-R7 | Accepted | L1, A2 | `round`, `is_nan`, direct rounding of literals, order of `min`/`max` with the full list of 13 calls, pragma only for Clang, flag checks in the Makefile, oracle for library functions |
| F-R8 | Accepted | L9, L14, A2, A10 | No ranges across units; `extern fn` between modules; headers per unit, made before C objects |
| F-R9 | Accepted | L17, L20 | Both must-have in v0.8. The code is 64 bits (status, line, module), so no table per unit is needed; cost measured |
| F-R10 | Accepted | A19, §3.2, §3.3 | Your second alternative: 430 calls listed per file, 249 with conversions stay in C |
| F-R11 | Accepted | A8 | One row per entry point, processors, realtime hook, new header and status field, latch for repeated traps. Added: offline rendering fails instead of writing silence |
| F-R12 | Accepted | A9 | Prefix header, random inputs, rule for drift |
| F-R13 | Accepted | K0, L12 | K0 first, byte-identical; the v0.7 source is a stored file |
| F-R14 | Accepted | §3.4, §5.1 | Your K1a to K4c; P2 split into five; more splits in P7 and P10 to P20; new sizes and times |
| F-R15 | Accepted | G0, §3.4, §3.5, B6 | G0 after K2 and before K3a, with the resampler loop added; L13 in v0.8; whole mixer before G1; B6 names the gate per row |
| F-R16 | Accepted | A16, P0b, A17, A18 | Branches and rollback; package for A8; exact wording; macOS waiver by the owner, plus a type check for macOS on Linux that finds your `size_t` case (measured) |
| F-R17 | Accepted | §4.1, B2, B8, B9 | Three layouts, floor 0.97 to 1.03, calls of 1 µs or more; cold caches; the tail row is defined and gates only with an isolated core |

## Astra

| Change | Answer | Where | What changed |
|---|---|---|---|
| A-R1 | Accepted | L24, L8 | Resolution, positions, modifier order, call statement against `while (…)`, "only on actual use", no new `main` |
| A-R2 | Accepted | L1, A2 | Flexible literals in both directions, direct rounding, IEEE requirements and which of them a file can check, strict bound at 2^63, `round_sat` compared in `F64`, bit copies, exact oracle |
| A-R3 | Accepted | L3, L2 | Defined shifts and wraps, constants by the same rules, grouping, ranges, corrected hash claim, idioms with their domains, `U64` mapping everywhere |
| A-R4 | **Accepted in another form** | L23, L4.4, L4.6, L4.8, A8, A15 | The whole outer call is covered, with one precision: what only a *nested* call was handed stays put until that nested call returns. Its views cannot live longer. Memory that OkLang has no view of, behind a handle, is C's own business. The rest is as you wrote it |
| A-R5 | Accepted | L2, L4.1, L15 | No `text(b)`; bounded comparisons; foreign `Text` results only if immutable for ever; no `Text` in states or `defer` |
| A-R6 | **Accepted in another form** | L22, L4 "Preflight", L11, L18 | Everything as asked, except that an operation inside `f32(…)` may use 32 bits when both operands *and* the result are each proved to fit. Then it is exact. Without it the ramp loop with Clang takes 1.58 instead of 1.00 times the C (measured) |
| A-R7 | Accepted | L4.1, L4.2, L4.9, L5, A14 | Plain states; protected lengths; limit only for new locals; stack budget of 96 KiB, measured with both compilers |
| A-R8 | Accepted | L10 | Restricted includes, address checks, alignment, `Size`, `Char`, `Void`. `at` is removed altogether instead of limited to struct paths |
| A-R9 | Accepted | L9 | One resolver, linked-program rule, `ok graph`, names with their module, private names refused in visible inline functions, no foreign ranges |
| A-R10 | Accepted | L13, L14, L20 | Bindings as reviewed policy, linked counts, borrowed handles with `nullable`, one wrapper, one hook, void form |
| A-R11 | Accepted | L15 | Only names as arguments, armed directly after the call, one exit, `ok_out` last |
| A-R12 | Accepted | L16, L17, L19, L20 | Order and counting of `limit`; list of permitted operations and what it does not prove; `fmt` withdrawn; first location without shared state |
| A-R13 | Accepted | L12, K0-K6, GC | Stored v0.7 source, both patch sites repaired, stable tables, long operands, your tests per package, review before K4a |

## Suggestions

Taken: F-S1 (L21), F-S3 (L5), F-S4 (L9), F-S5 (L23.6), F-S6 (G2), F-S8 (P3b, P3c), F-S9 (L2, L10, L24), F-S10 (A6, §3.2); A-S1 (G1 confirms the scope of v0.9), A-S2 (adapter examples in the guide), A-S3 (one file, smaller packages, guide text with each).

Not taken, or only in part:

| Suggestion | Reason |
|---|---|
| F-S2: built-in `lsr` | An `inline fn` in a shared module does it. Astra wants it in the language only if masks turn out to cause errors, and the one hash that needs it stays in C |
| F-S2: hexadecimal literals above the largest `Int` | They would be the one literal that reads as a negative number. No code that moves needs one. The note on 32-bit products is taken |
| F-S7: a run on Apple silicon at G1 | No macOS machine (A18). The efficiency core is taken (B2) |

## New facts since v1

- The estimate falls from 58% to 34% without the control plane and 46% with it.
- With Clang the resampler loop takes 1.22 to 1.25 times the C, at the limit of B6. So it is part of G0.
- v1 said that the u64 hashes need only `wrap_mul`, that an `_Atomic` field could not be viewed by accident, and that `fmin`/`fmax` occurs five times. All three were wrong and are corrected.
