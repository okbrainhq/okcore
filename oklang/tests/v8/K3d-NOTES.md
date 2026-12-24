# K3d: functions and handles of C

Item L13 of the proposal, for `ok` and `ok-opt`: `extern fn`, `extern handle` and `nullable`, with the approved `extern handle const` ([ADDENDA.md](../../proposals/v0.8/ADDENDA.md), A4). The guide describes it ("Functions of C").
`src/ok.c` went from 6,119 to 6,496 lines. Nothing of K4a or K4b is here: `extern rt fn` is an error that names what can stand after `extern`.
Built on `3d758c8`, the last commit of K3c with code, and then put on `oklang-v08` at `0af1a0f`, where K3c is merged (`4013252`) and the reviews are filed. No older code changed between the two.

**No syntax goes beyond the approved texts.** What was open in them is under "Where the text was open".

## The conditions, and where they are met

All that name K3d, or L13, in the files of the task; first the list, so that a missing one can be seen. The tests are `externs.py` (tables in `extern_cases.py`), `random_externs.py` (model in `extern_model.py`), the C programs `extern_host.c` and `externs.c`, and `accessors` in `gcc_bounds.py`.

| Condition | Where it is met |
|---|---|
| **Proposal, row K3d:** ABI fixtures | `signatures`: each of 77 types of an `extern fn` against each of 66 types of C, as a parameter, and 19 as a result: 6,336 signatures, 120 of them right, in the C, in the header, and for both macOS targets. `functions`: 43 whole prototypes. `extern_host.c`: what arrives and what comes back |
| guide examples of adapters: result through a one-element buffer, union, NULL | guide, "What must stay an adapter in C", and the example: `node_int` with `out: mut I64[1]`, `event_bits`, `node_text` |
| **L13, tests:** every kind of parameter | `xh_numbers` (14 at once), `xh_bytes`, `xh_three`, `xh_digest`, `xh_work` … in `extern_host.c`; random signatures in `random_externs.py` |
| wrong headers | `signatures`, `functions`, and 106 handles in a view |
| each check failing before C is entered | `NOT_CALLED` in `extern_host.c`: the functions count how often they run; the result keeps 77 or its old text; all memory is compared in the random tests |
| null handles | `handles` in `extern_host.c`: an entry, a field, a result, a `let`, an argument, for plain, nullable and const ones |
| shared lengths | `xo_pair`, `xo_three` with one, two and three buffers of one length; the ends of all types that a length can have |
| **Astra v2, K3d:** invalid inputs never enter C | above |
| shared counts derive from views | the call cannot write the count; `gen_count` takes it from the pointer and length that go to C; slices, arrays, buffer fields and bytes of a `Text` in `buffers` and in the random programs |
| handles and Text cannot escape | 108 refused statements (`STATEMENTS`, `NOT_PLAIN`): no store, `var`, result, comparison, conditional expression, record, table, copy. A `Text` result can only be one that stays for ever (L2): a duty, guide, "What a binding promises", 5 |
| nullable checks, and adapters obey L23 | `needs_null_test`; the adapters in `externs.h` and `extern_host.h` |
| **Astra v2, text on L13:** policy is not a type check; a name that the linker replaces | guide, "What a binding promises". `extern rt fn` is K4b's. Bound functions are called by their C names, so a spy replaces them (`provider.c` in `two_programs`) |
| **Fable v2, K3d-1:** a plain handle read from a field is checked when it is read; NULL is 8 | `take`; `xo_field`, also `xo_field_to_any`, where the parameter would take NULL |
| **Astra G0, K3d:** treat calls as potentially mutating through any alias | nothing is kept over a call (`load`); `extern_model.py` lets each function change numbers behind handles, states and buffers that often are the same memory, and the program has to see it; `xo_seen`, `xo_loop`, `xo_tree` |
| validate linked counts, extents, minimums, nullability and handle and Text lifetimes before C entry; no borrowed escape | above |
| C spies, result-slot sentinels, re-entry | `extern_host.c`: `struct xh_log`, 77 in the result, `AGAIN` and `AGAIN_TRAP` |
| **Astra G0-K2c, K3d:** "unchanged", the same list | above |
| **Fable G0, K3d-G0:** kernels behind states measured with this compiler | not in this package: a benchmark in BreadMix's lane, before K4a. `same_loops` of K3b and K3c still pass, so the kernels are the same C |
| **Astra, const handles, 1:** one declaration for each name; no use-site qualifier, no pair, no conversion | `DECLARATIONS`: one name declared twice, in every mix of handle, const handle, record, state, `as` and constant, and `const` and `mut` at every wrong place. `STATEMENTS`: 13 conversions by `let` and by arguments, both ways |
| a second typedef in C for both kinds | `xh_node` and `xh_tree` in `extern_host.h`, with `xh_view` as the one way |
| `_Static_assert` on the full prototype, both directions, parameters and result | `const` rows of `FUNCTIONS`, and the matrix |
| view members by address: `h: H` is `const H **`, `h: const H` is `const H *const *`; incomplete pointee | `MEMBERS`: 96 combinations of qualifiers on both sides, and ten others |
| C-set only, not plain, not inspected, not stored, not returned | `STATEMENTS`, `NOT_PLAIN` |
| `nullable` on arguments, results and fields, `is_null`; trap 8 at the entry, on a result, on a field, and before a call | above; both kinds in `random_externs.py`; `TEXTS` has the lines of the C |
| no call on failure | above |
| **Test ask 1 (Astra), 2 (Fable):** a `static inline` of a header: full warnings, C and C++, no second declaration in either file, no call left with both flags | `inline` and `not_declared_again`; `nm` finds none of six functions with `-O2` and `-O3`, with the block alone and with both flags |
| **2, 3:** one file with only `extern` declarations in two programs, linked | `two_programs`: two C files, a provider, a driver that calls both; each object defines its own `ok_fn_` names and nothing else |
| **3, 4:** an enum as parameter and result as `U32`, Linux GCC and Clang, Clang for both macOS targets, an incompatible one refused | `enums`; also `I32` for one with a negative value, and `-fshort-enums` refused |
| **Fable, port waves, section 5 (a), 5 (b), section 8** | the four rows above; a declaration file alone is still refused by `check`, `emit` and `header` |
| **Both, K3c question 2:** an accessor with the shape of PR 126313, called from OkLang: 3, no call left in a loop, the machine code of the block alone that of both flags | `accessors` in `gcc_bounds.py`, see below |
| **K3c's chat:** do not declare a function of a C header again | `print_bindings` compares the type; `not_declared_again` |
| K3a-1 with real programs for handles | `NOT_PLAIN`: 20 statements |

## What was added

| Syntax | Meaning |
|---|---|
| `extern fn NAME(p: TYPE, …) -> TYPE;` | a function of C, called with its own signature. No `->`: no result |
| `p: T[] len n`, `p: mut T[] len n` | in it: a buffer whose number of elements is the parameter `n`, which the call does not write |
| `p: T[16]`, `p: mut T[16]` | in it: a buffer with at least 16 elements |
| `extern handle NAME;` | the type `NAME`: a borrowed `NAME *` |
| `extern handle const NAME;` | the same with `const NAME *` |
| `nullable NAME` | for a parameter, a result, a field and a `let`: it can be `NULL` |
| `is_null(h)` | also for a nullable handle, from wherever it comes |

**No status code is new:** 3 for a buffer that is too short, or not as long as the other one with its length; 4 for a number or a length that does not fit, and for a `Size` result that is no `Int`; 8 for a `NULL` that must not be one.

## The C

```c
fn f(d: Desk, x: mut F32[], y: F32[]) { let n = find(d.root, "a"); mix(x, y, 0.5); }

    const node *const ok_t1 = ok_p_d->root;                       /* a plain handle, read from a field */
    if (ok_t1 == NULL) return OK_HOST;
    const char *const ok_t2 = "a";
    const node *const ok_t3 = (find)(ok_t1, ok_t2);
    const node *const ok_v_n = ok_t3;                             /* nullable: nobody has asked yet */
    (void)ok_v_n;
    if (ok_n_y != ok_n_x) return OK_INDEX;                        /* one length for both */
    if (ok_n_x < 0 || ok_n_x > 4294967295) return OK_NARROW;      /* C has given us x, so its length can be anything */
    (mix)(ok_v_x, ok_v_y, (uint32_t)ok_n_x, (float)0x1p-1f);
```

- **A binding** is one line in the C and in the header, `OK_LAYOUT(OK_IS_FUNCTION(NAME, RET (*)(TYPES), RET (*)(struct ok_nothing *)), "another type in C: …")`. `OK_IS_FUNCTION` is `_Generic(&NAME, …)` with the exact type, and a second one with a type that no
  function has: `int f();` fits every type, so it fits that one too, and is refused. In C++ it is `true`. The function is never declared, so a `static inline` one gives no warning with the second block of K2d.
- **A handle** has a guard `OK_HANDLE_NAME` that is 0 or 1 for const, so two files cannot disagree, and a check that the name is a type.
- **The call is `(NAME)(…)`,** so a macro with the name of the function is not used instead: its type would not have been compared.
- `take` receives what C gives, a member or a result, with the same tests for both. `gen_buffer` gives a pointer and a length for a `host fn`, a `fn` and an `extern fn`.
- **A `char` argument** is stored through a `uint8_t *`, as in views: C does not say what a cast of 200 to a signed `char` is.
- A program that has an `extern fn` or a handle parameter gets no `main`.

## Where the text was open, and what I chose

1. **The order of the tests.** L13 says that all come before the call. All arguments are computed first, from left to right, then the tests come in the order of the parameters, each length at its own place. The same goes for a nullable handle that is passed to a `fn` or a `host fn`.
2. **`Int` in an `extern fn` is refused.** L13 has storage types, and C has no `Int`; `I64` says which type it is. Records, `Host`, `File`, `Bytes` and `Samples` are refused too, as they are not in the list of L13.
3. **A `U64` can be a length.** K3b refuses it for a buffer field, which is read. This one is only written, and every length fits.
4. **`T[16]` with `len n` is refused,** as is a `len` that is a constant or an expression: L13 has the two forms and no third.
5. **No arrays and no buffers of handles.** L13 has a parameter, a `let` and a field. L4.1 lists handles behind the arrays, not in them. A state with one handle in it can be in an array, and has the same bytes, which is enough for states of OkLang. In a view of
   a C struct, `h *a[8]` needs an accessor. BreadMix has one such member that a port could meet, `w[BM_EXPORT_MAX_FILES]` in `src/export/export.c`, a file that stays in C.
6. **A conditional expression gives no handle,** as it gives no buffer: it is not in the list of L13. An `if` statement with two calls does it. This and 5 can be allowed later without changing a program.
7. **`let f: h = x;` tests a nullable `x`.** L13 says "passing it where a plain `H` is expected"; a `let` with a plain type is such a place, and else there would be no way to a plain name but a function call. The other way, a plain one as nullable, is allowed everywhere.
8. **`is_null` of a plain handle is refused,** with a message that says what to declare: it would always be `false`, or stop before it can say anything.
9. **A handle is a plain or a const one with the name of a typedef.** A struct that is a state in the same program under that name, `extern state NAME` or `state … as NAME`, cannot be a handle as well: "one declaration of a C type" (L9). With a second typedef it can.
10. **The entry test of a plain handle is in every function,** also where only OkLang calls it: the C function is the same for everyone.
11. **`Char[]` and `Void[]` with a least length** count bytes, as with `len`.
12. **`drop` of a result tests it** like any other use: a `Size` that is no `Int`, a `NULL` for a plain handle or a `Text`.
13. **A file with only declarations** is still no program: `ok` refuses it when it is the given file, with a longer message if it has an `extern fn`. `check_fn_name` and the limits count functions of C like others.
14. **A name of C that is a built-in function of v0.7** (`sync`, `min`, …) cannot be bound, since it cannot be the name of any function in a file with several. An adapter with another name can.
15. **The header in C++ says nothing about functions.** An address of an overloaded function, as those of `<math.h>` are there, would be an error for a right binding, and an `enum` is another type than its number.

Nothing in L13 was found to be contradictory.

## The accessor and GCC PR 126313

`accessors` in `gcc_bounds.py`: `header_shape(x, n)` and `header_state(b)`, `static inline` functions with the shape of the error, called from OkLang once and in loops, with 0 to 3 elements, for both emitters, both kinds of helpers, six modes, three endings of the header and four sets of flags.

- As emitted, and with both flags: the result is 3 for an empty buffer, no byte is changed, and with `-O2` and `-O3` neither name is in the assembly.
- The assembly with the block alone is byte for byte that with both flags, in all 60 pairs of builds without a sanitizer.
- Without the first block, `header_state` writes in front of the buffer and gives 0 with GCC 16.2.1, `-O2` and `-O3`; also with neither block nor flags. So the test sees the error.
- **`header_shape` called with a length from `ok` is right even then:** ok tests that length before the call, and GCC knows more about it. A length that the accessor reads from memory itself is the dangerous case, and that is the usual one in BreadMix.

## Tests

`make test` and `make fuzz` run them for both emitters, with sanitizers, `-O2` and `-O3`, with the builtin and the portable helpers.

- **`externs.py`** with `extern_cases.py`: 134 refused declarations, 108 refused statements, 16 programs over several files; what is said above; layouts with 8 and 4 bytes for a pointer; the C of 23 calls line by line; lengths and numbers of 32 and 64 bits that a C compiler could warn about; limits, each with one more; the example of the guide; changed programs.
- **`extern_host.c`** with `extern_host.ok`: spies, as above, and L23. What a function may do: change numbers, grow memory that nobody has a view of, call OkLang again, also with a trap inside. What it must not do: a shorter length, a `NULL`, memory that moves: where no view was kept,
  the field is read again and the tests hold; a view or a handle that is kept is seen by AddressSanitizer (`moved 1`, `moved 2`).
- **`externs.c`** with `externs.ok`: `bm_json_get`, `bm_json_len`, `bm_json_at`, `bm_json_num`, `bm_json_bool`, `bm_json_int` on `const bm_json *`, a writer whose text moves with each call, `bm_file_pread` that reads in small pieces and fails, `bm_db_to_gain` and `bm_param_is_automatable`
  as `static inline`, and `ex_msg_bits` with a view of `bm_ctl_msg`: 3,000 random documents, 30,000 messages, against the same in C, all bytes equal.
- **`extern_model.py`** is the reference. It reads the declarations itself and writes each function twice, in C and in Python: it mixes all that it gets into one number, reads behind each pointer, and changes a number behind each one that is not const.
- **`random_externs.py`:** the programs of `random_views.py`, whose states have handles too, with 6 to 9 functions for each program. A handle mostly points to a state that the program has as well.

**With the real headers of BreadMix** (`oklang-port` at `0b128da`, by hand): 22 functions of `bm_json.h`, `bm_platform.h`, `bm_types.h` and `bm_source_fade.h`, three plain handles and a const one compile with GCC and Clang without a warning, also with `-Wconversion`, and pass
BreadMix's type check for both macOS targets.

**Planted faults:** 123 in the new parts of `ok.c`, one at a time, against `externs.py` and, if that found nothing, `random_externs.py`, with Clang. The first run had 115 and found 97. Of the other 18, two change nothing: the alignment of a pointer to a handle in the place of that of a `void *`,
and a comparison of two names that can only be equal if they have one length. 16 were gaps, and there are tests for them now: the range of a result, too narrow at either end (three), what is known about the length of a constant slice, of an array as bytes and of a `Size[2]` (three), a known length that does not fit, or fits a `size_t`
only on most targets (two), the width of the end of a slice, the size of a handle where a pointer has 4 bytes, a state of a hidden module in a signature, a prototype of ok's own for a function of C, the guard of a header with an `extern fn`, the comment about `ok_out`, and the texts of two statuses. Eight more were planted
after that, seven of them in the place of some that the C compiler had stopped in `ok.c` itself: found. So 121 are found, all of them by `externs.py`.
The compiler that leaves out the first block of K2d is found by `accessors`.

**One fault of my own** came up with other seeds of `random_externs.py` than the usual one: the length of a constant slice that does not start at 0, `x[8..16]`, was a temporary that nobody used where nothing had to be tested, and C compilers warn about that. `compiled_text` in `externs.py` has such slices now.

## Expectations that changed

1. `view_cases.py`: the message for what cannot stand after `extern` names `handle` and `fn` now. Two rows, `extern fn f(a: Int) -> Int;` and `extern handle h;` as errors of that kind, are gone: `DECLARATIONS` in `extern_cases.py` has what they are now (the first one is refused for its `Int`). A row with `extern rt fn` is new.
2. `views.py`: `guide` leaves out examples of the guide without a function of their own. There were none; now there is `store_c.ok`, which `externs.py` compiles with the file that uses it.
3. `malformed.py` has tokens for functions of C and handles, so the changed programs for a seed are others than before.
4. `gcc_bounds.py`: the folder of a header may exist already; `headers` and `accessors` both make it.

No status, result or message that a test expected is another one, but for that one message. 2,658 older programs (the tables of the tests of K1a to K3c, all `.ok` files, 360 random ones): output, messages and status of `check`, `emit`, `header`, `check-v1` and `emit-v1`, from both emitters, are those of `3d758c8`,
but for the same message.
**The C of the four kernels of G0 is byte for byte that of `3d758c8`,** from both emitters, and so are their headers.

## Gate

Each target in a clean copy of `40c4adf`, on top of `oklang-v08` at `0af1a0f`; this file is the only change after it. Each for `ok` and `ok-opt`, with plain GCC 16.2.1 and with Clang 23.1.5. Exit statuses:

| | GCC 16.2.1 | Clang 23.1.5 |
|---|---|---|
| `make test` | 0 | 0 |
| `make test-v5`, `test-v6`, `test-v7` | 0, 0, 0 | 0, 0, 0 |
| `make fuzz` | 0 | 0 |
| `make toolchain` | 0 | 0 |

An earlier run of the gate failed in `make test` and `make fuzz`: older tests took the example of the guide, which is two files, for programs of one file. The guide changed for that, and no test.

Beside the gate, `random_externs.py` with 250 programs and 60 calls each, for the seeds 21 and 31 to 34, both emitters and both C compilers: no difference and no warning. The C of 2,750 more random programs compiles with both, for both emitters, without a warning.

## What K4a and K4b can rely on

**One resolver (L9).** An `extern fn` is a `Fn` with `external` in `fns`, a handle a `Record` with `handle` in `records`: both have a `module`, so what a file sees is decided as for everything else. `Module.nexternal` says how many functions of a file are those of C; a file with `nfns == nexternal` is one with only declarations.

**`ok unit`.** `print_bindings` and `print_handle` print all of the program, used or not. A unit needs the functions of C that its own functions and its `inline` ones call, and the handles in signatures and states that it prints. Nothing depends on the order but that a type stands before its first use: handles and states come in the order of `records`, bindings behind them.
A bound function has no `ok_fn_` name, no prototype and no body, so two units that bind the same one never define anything twice (`two_programs`).

**`ok graph`.** For "more than one declaration of a C type, C function or C handle": `Record.tag` for views and `as`, `Record.name` for a handle, `Fn.name` with `external`. Inside one program `ok` refuses these already. Over several, `OK_HANDLE_NAME` and `OK_VIEW_NAME` stop the C compiler only where two headers meet.

**`private` and `inline` (L9):** `parse_function(external)` reads the modifiers of a function; the order of L24.6 is `extern` first. An `inline fn` may call an `extern fn`: it has no body to hide.

**Ranges between units.** The result of an `extern fn` has the range of its type in both emitters. That is what L9 wants for a call into another unit, too: `Type.lo` and `.hi`, in `check_call`.

**`rt fn` (L17).** `extern rt fn` comes into `parse_extern`, where `rt` is an error now, and needs a mark in `Fn`. All calls of C go through `check_call` and `gen_extern_call`. Not a call: a handle, `is_null`, and the tests before a call; they are all allowed in an `rt fn`.

**Trap locations (L20).** New ways out of a function are the ones through `put_trap` in `put_null_test`, `take`, `gen_count`, `gen_number` and `gen_extern_call`, and one line in `print_function`, the test of a plain handle at the entry, which is written with `printf`: its line is that of the function. In a unit the status of a `host fn` stays apart;
an `extern fn` has none.

**`PATH += e` (L18):** a handle is no number. `x[i] += f(i)` with an `extern fn` keeps the rule: the place first, then the call.

**`export fn` (L14)** needs a natural signature. `parse_c_type`, `parse_c_buffer`, `link_lengths` and `c_type` read and write one; a handle as a parameter has the same C type, and its test at the entry is there. **`defer` (L15)** needs an `extern fn` without a result, whose arguments are plain handles: `is_handle(t) && !t->nullable`.

## What a BreadMix port can rely on

The guide's section "Functions of C" is written to work from without `ok.c`. In short:

- **A file `X_c.ok` for each C header,** with the `include`, the constants, views, handles and functions, and no function of its own. Any number of modules can `use` it, in one object each. `ok check` works on the modules that use it, not on the file itself.
- **`extern handle const bm_json;`** for the readers of a document. Their `v` can be `NULL` by contract, so bind `v: nullable bm_json`, and the results of `bm_json_get` and `bm_json_at` as `nullable bm_json`: then chains need no test. `bm_json_parse` and `bm_json_free` are not bound.
- **Mixed types** (`bm_mixer`, `bm_replay_log`): a plain handle, and a one-line `static inline` adapter for each reader.
- **`bm_json_str` and `bm_json_strn` cannot give a `Text`:** the document is freed one day. An adapter copies or compares. `bm_strerror` can.
- **`bm_file_pread` and `_pwrite`** bind as they are. Their errors are results: test for `< 0`.
- **`bm_db_to_gain`, `bm_fade_gain_after`, `bm_param_is_automatable`** bind as they are, and are inlined. `nm -u` sees `powf` behind the first one.
- **Unions of `bm_ctl_msg`:** `ex_msg_bits` in `externs.h` is the shape: the bits as a `U32`, then `f32_from_bits`.
- **A function that gives a pointer to a struct with a view** (`bm_ctlq_peek`) needs an adapter that copies it into a state of the caller: a result is no state.
- **`bm_mixer` and other states that OkLang defines with `as`** are not complete in the C headers that the program includes. C that looks into them is a `.c` file that includes the header of `ok header`.
- **The names of parameters in an `extern fn`** cannot be those of a handle, a state or a constant that the file sees.
- **Realtime code:** an `extern fn` is not marked yet. Until K4b, `nm -u` and the review say what the audio thread reaches (S3). An accessor without a bound can wait; no tool sees that.
- **Both GCC flags stay on for all C of BreadMix:** see "The accessor", and what K3c found about headers that switch options off.
- A plain handle in a field is tested each time it is read. In a loop, give it a name first.
