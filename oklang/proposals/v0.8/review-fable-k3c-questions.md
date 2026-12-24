# Fable's vote on the two questions of K3c

Read-only. K3c at `23fc914` (code `cb928b5`), `oklang-v08` at `6205def`, both exported to `/var/tmp` and built there; GCC 16.2.1, Clang 23.1.5. Scratch is removed. Each statement is marked **tested**, **read** (in the code or the tests, not run) or **reasoned**.

## Question 1: `rate: const U32` in a view

**Approved, with conditions.**

What I checked:

- **Tested, both directions, GCC and Clang:** a view of a struct with `const` members written through typedefs (`typedef const uint32_t cu32`, `const row4`, `typedef const struct in cin`), a const length of a buffer field and a `const char[8]` compiles from `ok` and `ok-opt` with `-Wall -Wextra -Wpedantic -Wshadow -Wcast-qual -Werror`. Seven wrong views are refused by both compilers with the message that names the member: five that leave the word out, one that has it for a member that is not const, and `const mut F32[]` for a `float *` that is not const.
- **Tested:** `ok` refuses seven stores to such fields (`=`, an element, a field of a const struct, a const length, `fill`, a `ref` and a store through it), each with "const in C".
- **Read:** `Member.fixed` only decides whether a place can be changed (`fixed_note`, `check_step`, the test in the assignment). No range and no preflight uses it.
- **Read, not run:** K3c's own tables (`view_cases.py`) have these cases and more.

Why this and nothing else (reasoned): without the word there are two ways. Accepting both kinds of member loses the check that L10 asks for, as the notes say. Refusing every const member needs no syntax, but then a const member needs a C accessor. The word is small, it stands where `mut` stands, and it is checked from both sides.

Conditions:

1. **The word is about the member, never about what a pointer points to.** `const float *p` is `p: F32[]`, `float *const p` is `p: const mut F32[]`, `const float *const p` is `p: const F32[]`. A C reader takes `const F32[]` for the first. The guide has one sentence on this; it needs these three lines side by side.
2. **`const` gives the emitter no right to keep a value.** A const field is read where the program reads it, like every other field, also across a call of C code (K3d). It is read-only for the program and nothing more.
3. **It stays where it is:** only in an `extern state`, before the type, once. Not in `state`, `state … as`, parameters or records. K3c refuses all of these today (read).
4. **L10 gets the sentence** in the proposal's list of changes, so the syntax is not only in the notes of a package.

If Astra does not want the word: refuse every const member (the assertion without the word does that already) and use accessors.

**BreadMix does not need it today (tested by a scan).** `oklang-port` at `e0466b0`, all C under `include/` and `src/`: 322 structs and unions with 2,175 members, none of them const, and no typedef of a const type. The only two hits are `bm_audio_block.in` and `.out`, which are pointers to const pointers and not const members; K3c cannot view them anyway. So the port loses nothing if the word is taken out, and nothing in P-packages depends on this vote.

## Question 2: the place of K2d's block

**`before_program_includes`, and the same block once more behind the program's includes.**

```
#include <…>            ok's own
                        block
#include "dir/x.h"      the program's, in its order
                        block again, only if the program has includes
…everything else
```

A program without `include` has the C of today, byte for byte.

Tested with GCC 16.2.1, `-O2`, `-O3` (the first table also `-Os`); the header function has the shape of PR 126313 and is called from the emitted file:

| Place of the block, block alone | header function inlined | header function with `n = 0` | emitted function with `n = 0` |
|---|---|---|---|
| after all includes (K3c as built) | no, a call is left | **0, wrong** | 3 |
| before the program's includes | yes | 3 | 3 |
| before, and the header ends with `#pragma GCC reset_options` or `optimize ("no-wrapv")` | no | 3 | **0, wrong** |
| before and behind, the same header | yes | 3 | 3 |
| any place, with both flags on the command line | yes | 3 | 3 |

- The same on the real C of K3c (`ok` and `ok-opt`, a view, one of the 99 shapes, the block put in by a script): "after" leaves the header function wrong, "before" and "before and behind" have 3 everywhere, and `-DOK_NO_GCC_WRAPV` is wrong everywhere, as a control.
- **Machine code:** "before and behind" with the block alone is the same as with both flags, and the same as "after" with both flags (`-O2`, `-O3`, both emitters, one small program). With "after", the block alone is another program than the one BreadMix builds.
- A header with a pair of `push_options` and `pop_options`, or with `#pragma GCC target`, changes nothing. With a clean header the second block changes no byte of machine code.
- System headers behind the block (`stdatomic.h`, `immintrin.h`, `math.h`, `stdlib.h`, `pthread.h`, atomics, a union and an SSE accessor): no warning that the block causes at `-O0` to `-Os`, with `_FORTIFY_SOURCE=2` (from `-O1`), `-flto` and Clang; no call left at `-O2`, `-O3`, `-Os`.
- Not tested: GCC 14 and 15, and a header of BreadMix.

Why (reasoned): the pragma only defines what was undefined, so header code that is right computes the same with it. It reaches the functions of the named headers inside this one file, and no other C. That goes beyond Astra's condition that the options do not reach host functions, so it needs her vote. In return the tests, the benchmarks and BreadMix build one machine code, and an accessor of K3d is protected where only the block is there.

Conditions:

1. **`wrapv.without_block` checks:**
   - the block is there once if the C has no `#include "…"`, and twice if it has;
   - before the first block: only comments and directives, every include is one of ok's `<…>`, and the text ends with `#include <string.h>` and an empty line, as today;
   - between the two blocks: only `#include "…"` lines and one empty line;
   - behind the last block: no `#include` and none of the marks;
   - it takes out every copy and nothing else.
   Today's function refuses both orders for a program with includes (tested), so it changes in any case.
2. **`views.py`** checks that the paths between the blocks are those of the program, in its order, each once, and that a header has no block.
3. **Tests that fail before and pass after, GCC 14 to 16, block alone, `-O2` and `-O3`:**
   - K3c, stage two: one of the 99 shapes in a program that includes a header ending with `#pragma GCC reset_options`, and one with `optimize ("no-wrapv")`: status 3. A compiler that leaves the second block out must fail it.
   - K3d: an accessor with the shape, called from OkLang: status 3, no call left in a loop, and the machine code of the block alone equal to that of both flags.
4. **The guide** says that the block reaches `static inline` functions of the named headers in this file, and that a header leaves GCC's options as it found them, else its functions are not inlined.
5. **BreadMix keeps both flags** for all its C. Nothing here replaces them.
