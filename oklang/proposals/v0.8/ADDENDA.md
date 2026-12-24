# Addenda to the approved proposal

`oklang-proposal-v2.md` was approved on 2026-12-23 and stays as it was then (sha256 `bb897f382b892fdde0c9c1c7c7b6a1e9cee06af9d93a74a027c502271c5edc83`). What was added later is here, one entry for each
addition: the item that it belongs to, what was added, why, who approved it and when. Where the two differ, the entry counts.

| | Item | Addition | Approved |
|---|---|---|---|
| A1 | L10 | `const` for a field of an `extern state` | 2026-12-24 |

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

<!-- A2: the block of `#pragma GCC optimize` in the emitted C and its place before and behind the program's includes (K2d, K3c stage two). -->
