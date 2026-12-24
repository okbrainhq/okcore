# Addenda to the approved proposal

`oklang-proposal-v2.md` was approved on 2026-12-23 and stays as it was then (sha256 `bb897f382b892fdde0c9c1c7c7b6a1e9cee06af9d93a74a027c502271c5edc83`). What was added later is here, one entry for each
addition: the item that it belongs to, what was added, why, who approved it and when. Where the two differ, the entry counts.

| | Item | Addition | Approved |
|---|---|---|---|
| A1 | L10 | `const` for a field of an `extern state` | 2026-12-24 |
| A2 | the emitted C; no item of the language | a block of `#pragma GCC optimize` against an error of GCC 14 to 16 | 2026-12-24 |
| A3 | A2 and L10 | the place of this block in a program with `include` | 2026-12-24 |
| A4 | L13 | `extern handle const NAME;`: a handle that is a pointer to const | 2026-12-24 |

## A1. `const` for a field of an `extern state` (L10)

**Added to L10:**

> A field of an `extern state` can have `const` before its type: `FIELD: const TYPE`. It says that the member itself is const in C. Without it, the member must not be. The
> word stands once, after the `:` and before the `mut` of a buffer field, and nowhere else in the language.

```ok
extern state deck_block { rate: const U32, row: const F32[4], pos: const deck_pos, gains: const mut F32[] len 4 }
```

| In C | In the view |
|---|---|
| `const float *p` | `p: F32[] len n` |
| `float *const p` | `p: const mut F32[] len n` |
| `const float *const p`, or `float *const p` whose elements the program only reads | `p: const F32[] len n` |

**Why.** L10 says that a const member "matches only `const T *` and is then read-only in the view". `ok` does not read the C header, so it cannot know which members these are. Without a word
for it there are two ways, and both lose something: to accept both kinds of member loses the check that L10 asks for, and a pointer to a const member that is passed as `mut` is only a
warning in C; to refuse every const member needs a C accessor for each. With the word, `ok` refuses the writes itself, and the C compiler checks the word.

**Conditions of the reviews:**

1. Only in an `extern state`, once, after the `:` and before an optional `mut` of a buffer field. `mut const`, a `mut` on a field that is no buffer, and `const` anywhere else are refused.
2. The C compares the exact type of the address, with all dimensions, and refuses a mismatch in both directions. No volatile, atomic or bit-field member.
3. What is in a const member is protected against every way to write: a `ref`, slices, `copy` and `fill`, `mut` arguments, fields and arrays inside. A length that is protected need not be
   const in C.
4. The word is about the member, never about what a pointer points to. The guide has the three lines above side by side.
5. `const` gives the emitter no right to keep a value: such a field is read where the program reads it, also across a call of C code.

**Approved by** both reviewers on 2026-12-24, with the conditions above: `review-astra-k3c-questions.md`, question 1 (sha256 `5a3fcdcb57760a0d29b84e83ebdfb502174929a50ecf0ac4638fe2f789103cdb`),
and `review-fable-k3c-questions.md`, question 1 (sha256 `a852a34e8ea111cfcb2caff7d050667f06aa2e05b2d98e70e758320bfe7159ca`).

**Built in** package K3c. Where each condition is met: `tests/v8/K3c-NOTES.md`. BreadMix has no const member today (a scan in `review-fable-k3c-questions.md`), so nothing in the port waits for this.

## A2. A block against GCC PR 126313 in the emitted C

**Added:** every `.c` that `ok` or `ok-opt` emits, also with `emit-v1`, has this behind the `#include` lines that `ok` writes. No header has it.

```c
#if defined(__GNUC__) && !defined(__clang__) && !defined(__INTEL_COMPILER) && __GNUC__ >= 14 && __GNUC__ <= 16 && !defined(OK_NO_GCC_WRAPV)
#pragma GCC optimize ("wrapv", "wrapv-pointer") /* GCC PR 126313: these versions can drop a bounds test otherwise */
#endif
```

No program has another meaning, result, status or message. All other bytes of the C are what they were.

**Why.** GCC 14.1 to 16.2 can drop a bounds test in well-defined C (PR tree-optimization/126313). A function then reads or writes in front of an empty buffer and returns 0, where the proposal promises
status 3. With arithmetic that wraps GCC does not do that. Who builds the C may not know of the error, so the C protects itself.

**Conditions of the reviews:** the guard names GCC 14 to 16 only; never in a header; a comparison with an older compiler checks the number and the place of the block and takes out these bytes and no others; builds that
we control give `-fwrapv -fwrapv-pointer` as well, and the guide asks others to; `make toolchain` fails if the C as emitted is wrong; `OK_NO_GCC_WRAPV` is for tests and sanitizers only; one build with sanitizers
still reports a signed overflow. The block goes when no supported GCC is one of 14 to 16.

**Approved by** both reviewers on 2026-12-24: `review-fable-gcc-vrp.md` (sha256 `276ffb877d80ad5e7365033567287a4d54717022fea149c30efeb673277deb68`)
and `review-astra-gcc-vrp-2.md` (sha256 `45524a17efcdd9e944b4ce3b654cc56c7727482c036a35a141a55fb181282251`), which supersedes the votes of `review-astra-gcc-vrp.md` on this.

**Built in** package K2d: `tests/v8/K2d-NOTES.md`.

## A3. The place of the block in a program with `include` (A2, L10)

**Added:** if a program has C headers, the block comes before them and once more behind them:

```c
#include <string.h>          /* the last one of ok's own */

                             /* the block of A2 */
#include "breadmix/bm_ctl.h" /* those of the program, each once, in its order */
#include "breadmix/bm_mix.h"

                             /* the block of A2 again */
```

A program without `include` has the block once, and the C of A2 byte for byte.

**Why.** Behind the headers alone, a `static inline` function in one of them is not protected in the emitted file, and GCC does not inline it into the emitted functions, whose options are others. Before the headers
alone, a header that ends with `#pragma GCC reset_options` or `optimize ("no-wrapv")` takes the protection away from the emitted functions. The first block is for the functions of the headers, the second for those of `ok`.
So the block may reach functions of C headers, inside this one file. That goes beyond the condition of A2 that the options reach no code of the host, and both reviewers accepted it.

**Conditions of the reviews:**

1. `wrapv.without_block`, which the comparisons use, wants the block exactly once without C headers and exactly twice with them; before the first one only comments, directives and the includes of `ok`, with `<string.h>` and an
   empty line at the end; between the two only `#include "…"` lines with valid paths and one empty line; behind the last one no `#include` and no other part of a block. It takes out the copies and nothing else.
   A header with the name `wrapv.h` is no part of a block.
2. The paths between the blocks are those of the program, each once, in its order. No header has a block.
3. Tests that fail without the second block: one of the wrong functions in a program with a header that ends in each of the two ways above, with GCC 14 to 16, the block alone, `-O2` and `-O3`.
4. The guide says what the block reaches, that a header leaves the options as it found them, and that a header forced in with `-include` is not covered.
5. BreadMix, and every build that we control, keeps both flags for all its C.

**Approved by** both reviewers on 2026-12-24: `review-fable-k3c-questions.md`, question 2 (sha256 `a852a34e8ea111cfcb2caff7d050667f06aa2e05b2d98e70e758320bfe7159ca`),
and `review-astra-k3c-questions-2.md` (sha256 `cfb063ba5b48cb0da4a623ba4db19179858a7bddca13e420e1c4d297e60b2afe`), which supersedes question 2 of `review-astra-k3c-questions.md`.

**Built in** package K3c: `tests/v8/K3c-NOTES.md`.

## A4. `extern handle const` (L13)

**Added to L13:**

> `extern handle const NAME;` declares a borrowed handle that is `const NAME *` in C wherever it stands: as a parameter, a result, a field and a `let`. The word stands once, between `handle` and the name, and at no use
> of the handle. In all else it is a handle like `extern handle NAME;`, which is `NAME *`. A program has one declaration of a name, and there is no conversion between the two kinds.

```ok
extern handle const bm_json;
extern fn bm_json_get(v: bm_json, key: Text) -> nullable bm_json;    // const bm_json *(const bm_json *, const char *)
```

**Why.** `const` is a part of the exact type that L13 compares. BreadMix's 12 readers of a document take and give `const bm_json *`, so with a handle that is a `bm_json *` none of them could be bound, and an adapter
would have to cast the `const` away from what it gives back. With the word it is the other way round: a function that changes the object cannot be bound for such a handle, because its type does not fit. The two functions of that
header which are not const, for parsing and freeing, stay in C anyway.

**Conditions of the reviews:**

1. One declaration for each name, in the shared module: no second one, plain or const, and no `const` where the handle is used.
2. No conversion in either direction, neither by itself nor written. A type that C uses both ways is declared plain, and its readers get reviewed adapters in C, which add `const` without a cast. If both values have to go around,
   the C header gives the struct a second typedef (`typedef H H_read;`), and the two names are two handles; only a reviewed C function goes from the plain one to the const one, and nothing goes back.
3. The C compares the full prototype, `_Generic(&fn, ...)` in a `_Static_assert`, and refuses a mismatch of a parameter or of the result in both directions. A member of a view is compared by its address: `h: H` of a
   const handle needs a `const H **`, and `h: const H` a `const H *const *`. No cast, no comparison by value, and the struct can be incomplete.
4. Such handles are set by C only, make a state not plain, and cannot be looked into, stored or returned; L13 and L23 hold for them.
5. `nullable` is independent of the word, for parameters, results and fields, with `is_null`. A `NULL` for one that is not nullable is status 8: at the entry, as a result, when a field is read, and before a call that would get it.

**Approved by** both reviewers on 2026-12-24: `review-fable-port-waves.md`, section 5 (a) and section 8 (sha256 `b0a66c1c03b6158d49480e11a02a45edd13113d8a94631bbcb648657aa0464cc`),
and `review-astra-k3d-handles.md` (sha256 `a1e6f4d44d2b31e7c3f944c5e74ae7996841c51784afe4a1a1153dbbf01be1af`).

**Built in** package K3d: `tests/v8/K3d-NOTES.md`.
