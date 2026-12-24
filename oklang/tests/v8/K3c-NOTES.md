# K3c: views of C structs and C constants

Item L10 of the proposal, for `ok` and `ok-opt`: `include`, `extern const`, `extern state`, `state … as`, and the types `Size`, `Char` and `Void`. The guide describes it ("What C declares").
`src/ok.c` went from 5,784 to 6,101 lines. Nothing of K3d is here: `extern fn` and `extern handle` are errors that name `const` and `state`.
Built on `df1308c`, the tip of K3b.

## The conditions, and where they are met

All that name K3c, or L10, in the five files of the task; first the list, so that a missing one can be seen.

| Condition | Where it is met |
|---|---|
| **Proposal, row K3c:** every negative test of L10, on both compilers and for macOS types | `VIEWS` and `CONSTANTS` in `view_cases.py`: 151, of which 127 are wrong. `views` compiles the C and the header with `$CC` (GCC and Clang) and the header as C++; `targets` compiles all of them for arm64 and x86-64 macOS and for a target with 32 bits |
| L10, tests: wrong width, wrong dimension, `const`, `_Atomic`, `volatile`, bit-field, union members, `size_t` as `U64`, forged includes | the same; `size_t` as `U64` is in `TARGETS`: Linux accepts it, macOS and 32 bits do not. Includes: 33 refused ones in `DECLARATIONS` |
| **Astra v2, K3c:** address, size, base and offset alignment | `print_view`: `OK_IS` on the address, `OK_SIZE`, two alignments. Cases: packed structs with one member at 0, `packed, aligned(2)`, `#pragma pack` |
| singleton flexible member | `float a[]` alone in a view, with one and two dimensions: "incomplete type" from both compilers. The `sizeof` for each field does it; without it Clang accepts one |
| hidden union | two members of a union without a name: refused (`OK_APART`). One alone: accepted, and `VIEWS` pins that |
| audit of direct members | a duty: "What the C compiler cannot see", 1, in the guide. `views.ok` shows a view with the duties next to it |
| extern constants are integers, with an explicit `U64` mapping | `OK_IS_INT` is a list of integer types, so `0.5`, `2.0f` and pointers are refused although the cast to `int64_t` would make a number of them. `UINT64_MAX` is written as -1, and the guide says so; `0xFFFFFFFFu` as -1 is refused |
| byte views | `BYTES_HEAD` … `NOT_TAKEN`: 103 arguments and calls that are taken, 53 that are not |
| types that depend on the target | `TARGETS`, nine targets, among them `-fshort-enums`; `small` *runs* a program with a 32-bit `size_t` |
| **Astra v2, text to L10:** `sizeof` for every field, also in a view with one; exact dimensions; no promise that a union without a name is found; `value` and `data` of `bm_ctl_msg` through C | as above; the guide promises nothing; `views.h` has both unions, and `mx_message` gets the value as a number |
| **Fable v2, K3c-1:** the duty is in the guide, and a test pins what the compilers accept | guide, duty 1; the two rows of `VIEWS` with "K3c-1" in a comment, for a struct and a union without a name, with GCC, Clang, C++, macOS and 32 bits. The lint is P3b-1 |
| **Fable v2, K3c-2:** which arguments a `Void[]` or `Char[]` parameter takes: buffers of numbers, counted in bytes; never states | `holds`, `count_bytes`; guide, "Size, Char and Void"; the tables above; `edges` for a number of bytes that is no `Int` (status 1); results in `TWINS` and `random_views.py` |
| **Fable v2, K3a-1,** for an extern state: refused by `=`, `clear`, `copy`, `var`, `var […]` | `NOT_PLAIN` in `view_cases.py`: 22 statements, with a view, one in a state, in an array and behind a pointer, and with a state that is plain but for the view in it; no switch of the compiler. `OKLANG_NOT_PLAIN` stays for handles |
| **Astra G0, K3c:** the real address types, dimensions, sizes, alignment with the base, flexible members alone, hidden unions; direct members that are in no union, where assertions cannot tell | above |
| no flattened rows | nothing changed: an array with several dimensions is no argument, also not of a `Void[]` (`m.f` in `NOT_TAKEN`) |
| no byte view of descriptors | a `Void[]` takes no array of buffer fields, no state, no `Bool`; a view cannot say that a pointer is a number (`void *` as `Size` and `U64`: refused) |
| `Size` is not `U64` | `ty_size`: status 4 when it is read, status 4 when it is stored; `edges`, on 64 and on 32 bits |
| one view, and an explicit mapping of constants | a struct has one state in a program: `parse_tag` (also `as`); two headers with different views of one struct stop the C compiler (`OK_VIEW_`). Over several units: `ok graph`, K4a |
| **Astra G0-K2c, K3c:** "unchanged", the same list | above |
| **Fable G0:** no condition names K3c. P7-G0-1 and K3d-G0 are about kernels behind states | `same_loops`: the three kernels called with a view's buffer fields are the same C as with buffers, and vectorized |

### The conditions on `const` (reviews of 2026-12-24, both for `rate: const U32`)

`src/ok.c` did not have to change for any of them. The entry in the proposal is `proposals/v0.8/ADDENDA.md`, A1.

| Condition | Where it is met |
|---|---|
| **Astra 1, Fable 3:** only in an `extern state`, once, after `:` and before the `mut` of a buffer field | `parse_field_type`, the only place that knows the word there. 61 more refused programs in `DECLARATIONS` and `FUNCTIONS`: `mut const`, twice, `mut` on seven types that are no buffer (each with and without `const`), `const` at every other place in a field; in a `state`, a `state … as`, a record, a constant, a table, a parameter, a result, a `let`, a `var`, a `host fn` |
| **Astra 1:** the exact type of the address, all dimensions, both directions of a mismatch; no volatile, atomic or bit-field | `member_types`: 3,016 members, 256 of them right. 14 types with 0 to 3 dimensions and 6 qualifiers, against a view with and without `const`; other dimensions with `const` on both sides or on none; pointers to 6 types with 3 qualifiers behind the pointer and 6 of the pointer, against the 4 ways to write the field. The C compiler has to name exactly the wrong ones, in the C and in the header. `VIEWS` has const bit-fields, flexible members and unions, and a const that comes from a typedef |
| **Astra 1:** `fixed` protects inline storage, nested fields and arrays too, against a `ref`, slices, `copy` and `fill`, `mut` arguments | `routes`: up to 102 statements on each of 17 ways to a view (a parameter, a state, an array, behind a pointer, a `ref`, two of them, a view in a view), with the word on the member and on a whole view inside another: 1,678 refused programs, each with "is const in C". Without the word, `ok check` takes all of them, so nothing else refuses them |
| **Astra 1:** a protected length need not be const in C | `length` in `PROTECTED`, `VIEW_C` |
| **Fable 2:** no right to keep a value | "Two reads" below; `hosts` and `const_is_no_promise` |
| **Fable 1, Astra 2:** the three lines side by side; `Size`, `Char` and `Void[]` | guide, "Const members" |
| **Fable 4:** a sentence for L10 | `ADDENDA.md`, A1 |

**Two reads.** `let a = d.rate; drop vh_tick(h); return a * 1000 + d.rate;` with `rate: const U32`, from both emitters:

```c
    const int64_t ok_t1 = ok_p_d->rate;
    int64_t const ok_v_a = ok_t1;
    (void)ok_v_a;
    int64_t ok_t2 = 0;
    if (ok_host_vh_tick(ok_v_h, &ok_t2) != 0) return OK_HOST;
    (void)ok_t2;
    const int64_t ok_t3 = (int64_t)ok_v_a * (int64_t)INT64_C(1000);
    const int64_t ok_t4 = ok_p_d->rate;
```

`view_host.c` changes the const members in `vh_tick`: a number, a `Bool`, an array, a const struct, an index and a `Size`, read before and after, in a `ref` and in loops. An index is tested with the new number (status 3), and so is a `Size` (4).
The struct is from `malloc`, where C allows this: only an object that is *defined* with a const type must not change. `const_is_no_promise` compares the C of 42 programs with the C without the word: the
functions are the same bytes, but for `const` in the type of a `ref` to a const member.

**What K3b handed over:** `Size` as a length (`ok_size_extent`), `Void[]` and `Char[]` as elements, the C name of a field (`field_name`, the only place that knows `f_`), and `Member.fixed` for const members.

## What was added

| Syntax | Meaning |
|---|---|
| `include "breadmix/bm_ctl.h";` | `#include` in the C and in the header, once for each path, in the order of the program |
| `extern const BM_MAX_TRACKS = 64;` | an `Int` constant; the C compares it with the one of that name |
| `extern state bm_ctl_msg { frame: U64, … }` | a view of `struct bm_ctl_msg`: any direct members, in any order |
| `rate: const U32` | in a view: the member is const in C, and can only be read |
| `state Mixer as bm_mixer { … }` | the emitted struct is `struct bm_mixer`, with the names of the fields as they are |
| `Size`, `Char` | `size_t` and `char`, for fields of states and elements of buffers. `Size` can be a length |
| `Void[]`, `mut Void[]` | `void *` with a length in bytes: a buffer field or a parameter |

**No status code is new.** 4 is also a `Size` that is no `Int`. **Limits:** 256 headers in a program, 256 fields in a view.

## How a view is in C, and how it is checked

There is no struct of our own: the C type of a view is `struct NAME`, and a path is a member access, `ok_p_io->track_in[ok_v_t][0]`. For each field the C and the header have:

```c
OK_LAYOUT((OK_IS(&((struct t *)0)->p, const float **) || OK_IS(&((struct t *)0)->p, float **)) && OK_SIZE(struct t, p) == sizeof(const float *), "member 'p' of struct t has another type than in OkLang: F32[]");
OK_LAYOUT(offsetof(struct t, p) % OK_ALIGNOF(void *) == 0 && OK_ALIGNOF(struct t) % OK_ALIGNOF(void *) == 0, "member 'p' of struct t is not aligned");
OK_LAYOUT(OK_APART(struct t, p, b)
    && OK_APART(struct t, p, a), "member 'p' of struct t shares memory with another field of the view");
```

- `OK_IS` is `_Generic` on the address. In C++, which has none, it is `true`: there the header compares names, sizes, alignment and overlap, and constants by value. The emitted C is always compiled as C.
- A guard `OK_VIEW_t` with a hash of the view, as for states.
- **A state with a view in it** has a size that only C knows. `OK_LAYOUT` then says that each field comes right after the one before it (`OK_AFTER`), and that the whole has at most 2^31 - 1 bytes. All other states have the numbers they had.
- **`Char[]` and `Void[]` inside a function are a `uint8_t *`.** The first line of the function converts the parameter (`ok_p_x` to `ok_v_x`), `load_buffer` the pointer in a state, `gen_view` an array of `Char`. So indexes, slices, fast copies and helpers are those of `U8`. `gen_arg` converts back, and counts bytes with the checked multiplication.
- A `Char` that is no element of a buffer is read as `(uint8_t)p->c` and stored through `*(uint8_t *)&p->c`. So nothing depends on the sign of `char`.
- **`Size`:** a read is `const uint64_t t = p->n; if (t > INT64_MAX) return OK_NARROW;`, in every copy of a loop. A store asks `ok_fits_size` unless the value is known to be 0 to 65535, which is all that C promises about a `size_t`.
- The `#include` lines of the program come after ours, before everything else that is written, and in the header before `extern "C"`.

## Where the text was open, and what I chose

1. **How a view says that a member is const.** L10 only says that such a member "matches only `const T *` and is then read-only in the view", and `ok` cannot see it. So the view says it: `rate: const U32`. A const member without the word is refused by the C compiler, and the word without a const member too. This is the one bit of syntax that the proposal does not have. The other reading, to accept both and to leave it to
   the C compiler whether a store compiles, loses a check: a pointer to a const member that is passed as `mut` is only a warning in C. **Approved by both reviewers on 2026-12-24**, see above.
2. **`const` on a buffer field** is about the pointer (`float *const p`), since `mut` is about the elements.
3. **A name for `Size`, `Char` and `Void`** is only there below the first `include`, `extern` or `as` of a program, as `clear` is below a state. Records of these names come first (L24.2). So no older program has another message.
4. **Where these types can be:** fields of all states (the structs of all are shared with C) and elements of buffer parameters. Not in `var` arrays, tables, records and values.
5. **A `Void[]` has no elements**, no `copy` and no `fill`; it is passed to a function with a `U8[]`. A `copy` between `Char` and `U8` is refused, since L21 wants one type; a function with two `U8[]` does it.
6. **A `Size` that is a length, behind a `NULL`:** the length is 0 and nobody looks at the field: L4.2 has "0 if the pointer is NULL". With a pointer, a value that is no `Int` is status 4, where the length is read: before the index is tested.
7. **`to = from;` and `copy` move a `Size` without a test,** as bits, like every number in a state. It is tested when it is read.
8. **The number of bytes** of a buffer whose length is a lie can be too large for an `Int`: status 1, before the call.
9. **A `Char` is no length.** `Bool` is no number, so a `Bool[]` is no argument of a `Void[]`.
10. **`_Alignof` of the struct** must be a multiple of that of each field: "suitable base alignment".
11. **`extern const` is a computed `Int`,** `= OTHER * 2` too. Its C constant must be of an integer type; an `enum` constant is one.
12. **Names of C** that start with `ok_` or `OK_` are refused for structs and constants: a view of `struct ok_st_S` would get around the protected lengths of the state `S`, and `struct ok_host` must stay incomplete. Words of C are refused where a name goes to the C as it is.
13. **One state for one struct** in a program, whether `extern` or `as`. The same path in two `include` lines is no error.
14. **`struct NAME` needs the tag:** a `typedef struct { … } NAME;` cannot be viewed. BreadMix's public structs all have one.
15. **A header without a function:** views and constants can be a module of their own, without a function, as records can.
16. **The place of the `#include` lines** is after the ones that `ok` writes. K2d puts its block after them, too. Both reviewers have decided on 2026-12-24 that the block comes before the lines of the program and again behind them: stage two.

Nothing in L10 was found to be contradictory.

## What the port will meet

- With the real headers of `oklang-port`, views of `bm_ctl_msg`, `bm_mixer_config`, `bm_mix_io`, `bm_model` with its tracks, sends and inserts, `bm_output_ref`, `bm_ring_tx`, `bm_ring_span`, `bm_spectrum`, `bm_meter_snapshot`, `bm_insert_slot` and `bm_insert_pool`
  compile with GCC and Clang without a warning, and pass the type check for both macOS targets. (By hand; the tests have `views.h` with the same shapes.) `bm_ring_tx` as `U64` passes on Linux and is refused there: the canary of P0-3 works.
- **`bm_audio_block.in` and `.out` cannot be viewed:** they are pointers to pointers, and there is no buffer of buffers. The C driver has to hand the channels over one by one, or in a struct like `bm_mix_io`.
- `extra_inserts` and `in_map` are structs without a name: accessors, as the proposal says.
- **The block of K2d and `static inline` functions of C headers:** with `#pragma GCC optimize ("wrapv", …)` GCC does not inline a function that was compiled without it into one with it, and a header that comes before the block has such functions.
  Measured with GCC 16.2.1 on a small accessor in a loop, `-O2` and `-O3`: a call is left; with the two flags for the whole build, as BreadMix will have them, none is. It matters for the accessors of K3d.

## Tests

`make test` and `make fuzz` run them for both emitters, with sanitizers, `-O2` and `-O3`, with the builtin and the portable helpers.

- **`views.py`** with `view_cases.py`: 197 refused declarations, 53 arguments, and 73 statements that would change a length or a const member by some route, or copy a view; the views and constants above; the layout of 85 structs; 54 functions written twice; `Size` and `Char` at their ends and beyond; what is in the C; warnings; limits, each with one more; the example of the guide; changed programs.
- **`view_model.py`** is the reference. It extends `field_model.py`: `States.fields` has all members of a C struct in the order of C, `States.view` what the program sees. Hidden members have random contents and are compared like everything else, so a store that hits one is found.
- **`random_views.py`:** the programs of `random_fields.py`, whose states are now views with up to four hidden members, in another order, some const, some as `as`, next to ordinary ones; a C header for each program. `Char` and `Void` buffers go to functions with a `U8[]`, and numbers of all integer types to ones with a `Char[]` or a `Void[]`.
- **`views.ok` with `views.h` and `views.c`:** a mixer as BreadMix will write it, against the same in C, all bytes equal in 300 blocks: messages with unions, a block with up to 14 outputs that share buffers or are `NULL`, meters with an `enum`, names, spans of a ring; `struct mx_mixer` is only declared in the header and defined by the program.
- **`view_host.ok` with `view_host.h` and `view_host.c`:** const members that C changes during a call, and a host function with a view as `mut` and as read-only, a `Char[]`, `mut Char[]`, `Void[]`, `mut Void[]`,
  `Size[]` and `mut Size[]`: every pointer and length that C gets, slices, a `NULL`, a length that is no `Int`, what C stores, and a failure of the host.
- **`small`:** a program without a C library that runs with a 32-bit `size_t` (`-m32`). If such programs do not run on a machine, the test says so.

**Planted faults:** 96 in the new parts of `ok.c`, one at a time, against `views.py` and, if that found nothing, `random_views.py`, with Clang. The first run found 89, one of them only with a random program: a length in a state inside whose fields have other names in C than those around it. The other 7 were gaps, and there are tests for them now: a store to a `Size` that is known not to be negative, on 32 bits (two); the lower end of the range of a `Size`, which decides whether a division by it is tested;
a state that is not plain only because of the view in it; the pointer for two neighbours in a `Char[]`; and constants and headers in the guard of a header (two). So 96 are found, and none changes nothing.
Many are stopped by the C compiler and not by a wrong result, since an assertion or a type is what they break.

**Stage 1.5:** 24 more, all about `const` and the host function, one at a time against `views.py` with Clang: 24 are found. Three of them only by the tests of this stage: `const` lost for an array with three dimensions, a const value that is read
again where the program has read it already, and one that is kept over a call.

One fault of my own came up in `views.py`: `fill(m.name, 200)` for an array of `Char` had a cast without parentheses, `(uint8_t *)p->name[k] = …`, which no C compiler takes. The random programs had no `fill` or `copy` of `Char` and `Size`; they do now.

## Expectations that changed

1. `compare.py`: `include` and `extern` at the start of a declaration are in `NEW`, the list of what v0.7 refuses and a later version need not; four more programs on both sides of that line.
2. `malformed.py` has tokens for views, so the changed programs for a seed are others than before.
3. `run.py`, `random_fields.py`, `field_model.py`: a method, a class and a function that `views.py` and `random_views.py` replace. The programs, calls and results of the older tests are the same; for `random_fields.py` compared byte by byte.

No status, result or message that a test expected is another one. 1,546 older programs (the tables of the tests of K1a to K3b, all `.ok` files, 60 random ones): output, messages and status of `check`, `emit`, `header`, `check-v1` and `emit-v1` are those of `df1308c`, from both emitters.
**The C of the four kernels of G0 is byte for byte that of `df1308c`,** from both emitters, and so are their headers.

## What K3d and K4a can rely on

**`extern fn` (K3d)** comes into `parse_extern`, next to `const` and `state`; a name of C goes through `check_c_name`. `is_alike` and `holds` say which argument a `Void[]` or a `Char[]` takes; `gen_arg` gives the pointer in the type of the parameter and the length in *its* elements, so `data: Void[] len n` gets bytes. A `Size` parameter needs `put_narrow(&ty_size, …)`, and a `Size` result the test in `load`.
Parameters of C functions can be `struct NAME *`: that is the type of a view already. `OK_IS` compares a pointer with a type, also one to a function. A call of C code can change every field: nothing is assumed about one.

**Handles as fields (K3d):** a member `bm_file *f` needs a case in `parse_field_type` and in `member_type`; `const` and the checks of `print_view` come with it. `plain = false`, as for a view.

**Adapters:** a value in a union is a number that C gives (`bits` in `views.ok`).

**Units (K4a):** `includes`, the views and the `extern` constants are printed for the whole program, whether a file uses them or not. For a unit, the views in the types of its functions, and what these contain, are needed; so are all constants that are a size in them. The guards `OK_VIEW_` and `OK_ST_` have the hashes that two units have to agree on. `ok graph` finds two views of one struct by `Record.tag`, which every view and every `as` has. `MAX_RECORDS` counts views, too.

**`PATH += e` (L18):** a `Size` and a `Char` are read by `load`, and stored as in `gen_path_assign`.

## Gate, stage one

**The gate with plain GCC is still to come.** K3b waits for the repair of GCC PR 126313 (K2d), and K3c is built on K3b. What ran, each target in a clean copy of `77edbff` (this file is the only change after it), each for `ok` and `ok-opt`:

| | Clang 23.1.5 (`CC=clang`) | GCC 16.2.1 with `-fwrapv -fwrapv-pointer`, a working aid and not the gate |
|---|---|---|
| `make test` | 0 | 0 |
| `make test-v5`, `test-v6`, `test-v7` | 0, 0, 0 | 0, 0, 0 |
| `make fuzz` | 0 | 0 |

The numbers are exit statuses. `tests/fuzz.py` takes `CC` as the name of one program, so GCC with the two flags was a script that adds them to `/usr/bin/gcc`. Programs in `tests/run.sh` that call `gcc` by name had GCC without them.

With plain GCC, only the new tests ran: `views.py`, and `random_views.py` with 300 programs for each emitter, seed 1: exit status 0. That says nothing about the known failure in `random_fields.py`.

**Stage two:** `git rebase --onto oklang-v08 df1308c` once K2d and K3b are merged, then all targets with plain GCC and with Clang. The rest of its work is in the reviews of the block of K2d.

## Stage 1.5

Only tests, the guide and `ADDENDA.md`; `src/ok.c` is that of `cb928b5`, so the C of every program is, too, and what the gate above says about older programs stays true. The full gate is part of stage two.

The tests that were touched ran in clean copies of `db2a898` (this file is the only change after it), with Clang 23.1.5 and with plain GCC 16.2.1, without extra flags. Exit statuses:

| | Clang | GCC |
|---|---|---|
| `views.py`, as in `make test` | 0 | 0 |
| `views.py --rounds 600 --seed 1`, as in `make fuzz` | 0 | 0 |
| `random_views.py`, for `ok` and for `ok-opt` (not touched) | 0, 0 | 0, 0 |
