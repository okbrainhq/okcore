# K3b: buffer fields, protected lengths, `ref`, and what C owes a call

The rest of item L4 of the proposal, all of L22 that needed it, and L23 as text and as tests, for `ok` and `ok-opt`. The guide describes it ("Buffer
fields", "Names for a state in a state", "What C owes a running call"). It was built on K3a (`0c5997e`) and then put on top of K2d
(`6205def`), see "On top of K2d". `src/ok.c` went from 5,543 to 5,797 lines.
The C of the four kernels of G0 is byte for byte that of `6205def`, from both compilers, and so are messages, C and headers of all older programs
but four, which have the start of a buffer field in them ("Expectations that changed").

## What was added

| Syntax | Meaning |
|---|---|
| `mem: mut F32[] len size` | a buffer field: a pointer of the C program. `T` is a number in memory or a state above; `mut` is about the elements |
| `out: mut F32[8][2][] len cfg.frames` | an array of them, with 1 to 3 dimensions; all have one length |
| `len 64`, `len N * 2`, `len size`, `len cfg.frames` | the length: an `Int` constant of 1 or more, a field of this state, declared above or below, or a field of a state in it |
| `m.out[k][s][i]`, `m.items[i].buf[j]` | a path through them, to read, to assign and as an argument |
| `len(m.mem)`, `m.mem[a..b]`, `copy`, `fill`, `f(m.mem)` | as for every buffer |
| `is_null(m.out[k][s])` | whether the pointer is `NULL`. A built-in name only in a program with a buffer field |
| `ref t = m.trk[i];` | a name for a state in a state, to the end of the block |

**The length in use** is 0 if the pointer is `NULL` or the length is negative. **No status code is new:** 3 is an index or a slice.

## How it is in C

```c
typedef struct ok_st_Mixer {
    ok_st_Track f_trk[64];
    float *f_out[4];              /* out: mut F32[4][] len block; const float * without mut */
    uint32_t f_block;
} ok_st_Mixer;
```

An access, here `m.out[b][i]`:

```c
if (ok_v_b < 0 || ok_v_b >= INT64_C(4)) return OK_INDEX;
float *const ok_t40 = ok_p_m->f_out[ok_v_b];
const int64_t ok_t41 = ok_extent(ok_t40, ok_p_m->f_block);   /* p && n > 0 ? n : 0 */
if (ok_v_i < 0 || ok_v_i >= ok_t41) return OK_INDEX;
const float ok_t42 = ok_t40[ok_v_i];
```

- `put_steps` goes from the root outwards. At an index behind a buffer field it reads the pointer and the length **once for this access** (`load_buffer`, the only
  place that does), tests the index with that, and goes on from the pointer. So the test and the access are about the same two values. Nothing is kept for the next
  access, not even in one expression. An argument gets the two temporaries.
- For an assignment all of that comes after the value (L22.3); for a read or an argument after the indexes and the ends of the slice (L22.2).
- **`ref`** is `ok_st_Track *const ok_v_t = &ok_p_m->f_trk[ok_v_i];`, or a pointer to `const`. There is still no `restrict`.
- **`OK_LAYOUT`** knows both sizes of a pointer: `ok` computes every offset for 8 and for 4 bytes, and where they differ the C has
  `(sizeof(void *) == 8 ? 168 : 156)`. The header is checked with Clang for ARM, MIPS and RISC-V with 32 bits. The guard hashes the `len` and the `mut`.

## How a length is protected

`find_length` marks **the field of the state with the buffer** that the length starts with (`Member.fixed`): the length itself, or the state in which it is. `check_field` gives a
place behind a marked field the read-only type, and the authority to change something is in the type everywhere since K2 and K3a. So
assignment, `clear`, `copy`, `fill`, `mut` arguments, host functions, `ref`, and all paths, arrays and buffers around it need no rule of their own. Only an assignment to the length
itself, whose type is `Int`, asks for the mark (`check_assign`). The other half is that a state with a buffer field is not plain, so nothing around a length is ever copied over.

**Two authorities:** `type_in` passes the one of the root on to numbers, states and arrays, but a buffer field has its own type, with its own `mut`. The pointer itself has none: there is no
assignment for it.

## Loops

A buffer field is never part of a preflight: `prove_index` is not asked (`pre.open`), `is_path` keeps it out of groups, `varies` says yes, `outer_bound` takes a length only from a
parameter. The index stays tested in the fast copy too. A test looks for that in 15 loops, with a loop around, with `ref`, and with `len` and `is_null` in the loop.

**K3b-G0, the idiom of the mixer:**

```ok
fn mix_add_ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) {
    for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); }
}
fn block(m: mut Mixer, b: Int, t: Int) {
    ref c = m.trk[t]; let n = m.block;
    mix_add_ramp(m.out[b], c.buf[0], c.start, c.step, c.pos, n);
}
```

```c
    float *const ok_t30 = ok_p_m->f_out[ok_v_b];
    const int64_t ok_t31 = ok_extent(ok_t30, ok_p_m->f_block);
    float *const ok_t32 = ok_v_c->f_buf[INT64_C(0)];
    const int64_t ok_t33 = ok_extent(ok_t32, ok_v_c->f_frames);
    ...
    if ((ok_e = ok_fn_mix_add_ramp(ok_t30, ok_t31, ok_t32, ok_t33, ok_t34, ok_t35, ok_t36, ok_v_n)) != OK_OK) return ok_e;
```

The kernel is **the same text** as in a program that only has buffers (the test compares it), so it has the same fast copies: one for `mix_add` and `mix_scale`, two for `mix_add_ramp`, and
none has a test in it. `ok` and `ok-opt`, `-O3`, x86-64, from the reports of the compilers; `V` is a copy that is vectorized, in the order fast, (fast with sums in 64 bits,) checked:

| Loop | GCC 16.2.1 | Clang 23.1.5 |
|---|---|---|
| `mix_add`, `mix_scale` with buffer fields, and with buffers | `V-` | `VV` |
| `mix_add_ramp` with buffer fields, and with buffers | `VV-` | `VV-`, and once `VVV`: `ok-opt` with fields |
| the field in the loop: `m.out[b][i] = m.out[b][i] + m.in[i] * gain` | `-V` | `VV` |
| the same with a ramp | `---` | `VV-` |
| the same with `U8` or with `I32` elements (one copy) | `-` | `-` |

So a field used in the loop itself keeps, in each pass and for each time it is there, two loads, the test for `NULL` and below 0, and the test of the index. For `F32` a C compiler may move them
out of the loop, since a store to a `float` changes no pointer and no integer; for `U8` and `I32` it cannot. The guide says to pass the field to a function. No timings: the machine is shared.

## Where the text was open, and what I chose

1. **"Can only be read"** for a state on the way to a length: with `len cfg.frames` *nothing* in `cfg` can be changed there, also not `cfg.gain`. L4.2 can be read as only forbidding the ways that hit the length.
   The strict reading needs no search for what a write covers. The same state type elsewhere (`other: Cfg`) is not protected.
2. **`U64` is refused as a length.** L4.2 makes a negative length 0, and L2 says that lengths are never reinterpreted; a `U64` of 2^63 or more would be both. K3c's `Size` has to say what it does.
3. **`Bool`, `F32` and array elements** are no lengths, and the path of a length goes through states only, not through an array or a buffer.
4. **A constant length** is 1 or more, as every size, and not more elements than memory has bytes. It can be an expression, as a size can.
5. **A name that is a constant and a field** after `len` is an error, not a choice.
6. **`mut` on a field without `[]`** is an error.
7. **`Bool[]` as a buffer field** is an error: L2 has no `Bool[]`. `Bytes` and `Samples` are no fields: `mut U8[]` is.
8. **`is_null` takes a buffer field only,** not a parameter or a slice: L4.2 gives it to these. A parameter gets the pointer, but a function cannot ask for it; the caller does, as in the guide.
9. **An array of buffer fields** is no argument except of `len`, and has no slice, as arrays with several dimensions in K3a.
10. **A `ref` needs at least one step,** so `ref t = m;` is an error, and its root can be a parameter, a local state, **a local array of states**, or another `ref`. A buffer parameter
    (`x[i]`) is no fixed array and is refused like a buffer field. L4.6 has only "fields and fixed arrays".
11. **`t = other;` with a `ref`** copies, as with a `mut` parameter: L4.9 has "both places", and "cannot be bound again" is about the name.
12. **A `ref` below a read-only root** is allowed and read-only.
13. **Messages:** where the length is why something cannot be changed, the message says so and names the field, also through a `ref`.
14. **Old programs:** `ref NAME =` is only a statement if a state is declared above, `is_null` only a name if a buffer field is.

Nothing in L4, L22 or L23 was found to be contradictory. Nothing of L23 needed a check in the compiler, which L23 excludes.

## The conditions

| Condition | Where it is met |
|---|---|
| **Astra v2, K3b:** protected ancestors | `LENGTH` in `field_cases.py`: 43 refused statements; `find_length`, `check_field` |
| `ref` authority | choices 10 to 12; 32 refused programs, 6 functions in `TWINS`, `ref` in `random_fields.py` |
| alias and re-entry traces, every live pin through cleanup | `fields.c`: `AGAIN` and `AGAIN_TRAP`, with a count of the running calls of each store. The outer call keeps its pin while an inner one, which has the same store and another, returns, traps, or is followed by a trap of the outer one; what only the inner one had can move at once |
| no conflicting concurrent reads or writes, valid extents, all C routes, not just lint | "What C owes a running call" in the guide, 2, 4 and 6; the names and the counter are called a help there, not a proof |
| counterexamples of L23 | below |
| **Fable K3a-1:** a real refused program for `=`, `clear`, `copy`, `var`, `var […]` | `NOT_PLAIN` in `field_cases.py`: 30 statements without a switch, and `STILL_FINE` next to them. `OKLANG_NOT_PLAIN` stays for handles and C structs (K3c, K3d) |
| `copy` in "protected lengths by every route" | `LENGTH`: assignment, `copy` of numbers, states, slices and all that is around, `clear`, `fill`, `mut` arguments (state, array, slice), a host function, `ref`, `ref` of a `ref`, a nested state, an array of states, a buffer of states, a parameter `mut M[]` |
| **Astra G0, K3b:** not hoisted or grouped as if they were parameters | `prove_index` is not reached; `compiled_text`, "Nothing about a buffer field is in a test before a loop" |
| descriptors read again on each use | `load_buffer`; `compiled_text`, "The order"; `fd_again` in `fields.ok`: after C has made a buffer shorter, `NULL`, negative or moved it |
| effective length 0 on `NULL` or below 0 | `ok_extent`; `lengths` in `buffer_fields.py`: 7 types, at their ends, with and without a pointer |
| `is_null` preserved | it tests the pointer, never the length: `lengths`, `TWINS`, `mix_io` |
| each field access checked, preflight only for a resolved view that is a parameter | above |
| the length and its ancestors protected by every route | above |
| descriptor and element authority apart | `type_in`; `k` in `TWINS` is read-only and is written through; the `Io` of `mix_io`; 24 refused programs |
| `ref` bound once, and only through fixed paths | `check_ref`, `gen_ref`; `TWINS`: the index changes after the `ref`, in a name and in a field |
| overlapping activations, aliases, C re-entry, pins through cleanup | `fields.c` |
| name-based scans do not say that referenced storage is constant | no such scan is asked: `is_path` comes first in `preflight_expr`, `varies`, `group_element`; `outer_bound` needs `E_VAR` |
| **Astra K2c, K3b:** a field spelling never licenses `outer_bound` | as above; the function with `len(m.tab)..v` in `TWINS`, where `tab` is `NULL` |
| **Fable K3b-G0** | "Loops"; `same_loops` in `buffer_fields.py`, both emitters, both C compilers |

**The counterexamples of L23** are functions in `fields.ok`, and `fields.c` is the C side:

| Case | Test |
|---|---|
| `g(a.mem[0..n], b)`, a and b the same, and C moves the memory of b | `fd_outer`. A C function that asks first says no (`resize`, the count is not 0). One that moves it anyway: `fields moved 1` is a use after free, which AddressSanitizer reports; the test wants the report |
| equal dynamic indexes; two owners of one memory | `fields moved 2`, `fields moved 3`: the same |
| C gets there by a call inside the call | `AGAIN`: refused while the outer call runs, allowed for what only the inner one had |
| a field is used again after C broke the rule | `fd_again`: shorter is status 3, `NULL` and negative are length 0, moved memory is found. This is the second line of defence; it is no promise for a view that exists |
| a view that exists keeps its length after C made the field shorter | last test of `main`: nothing sees it. A duty of C |
| allowed: C writes elements and fields, fails after a write, grows memory of its own | `WRITE`, `FAIL`, `PRIVATE` |

## Tests

`make test` and `make fuzz` run them for both emitters, with GCC and Clang, with sanitizers, `-O2` and `-O3`, with the builtin and the portable helpers.

- **`buffer_fields.py`** with `field_cases.py`: 170 refused programs and the 30 above; 13 valid ones; the layout of 83 states against structs written by hand, the model, C++, and targets with small pointers;
  36 functions written twice; a mixer with the outputs of `bm_mix_io`; lengths; `fields.ok`; text of the C; the loops above; limits, the guide, changed programs.
- **`mix_io`:** 22 output and work buffers in two states, one of them read-only, from one memory: the same buffer, parts that overlap, and `NULL`, against the model of all memory.
- **`field_model.py`** is the reference. It extends `state_model.py` by pointers: in its memory they are numbers of targets, and the C program puts real pointers there and
  checks afterwards that they are the same. Every block of memory is an allocation of its exact size, also when buffers share it, so AddressSanitizer sees each access beyond it.
- **`random_fields.py`:** random nested states with buffer fields in the programs of `random_states.py`: paths through up to 16 steps and several pointers, `ref`, `is_null`, loops over a field. The
  memory of a call keeps L23: buffers share memory with each other and with arrays in states, never with a pointer or a length.
- Each function runs as it is, without fast copies, without narrow ones, and as two compilers with less of a preflight write it (nothing before the loop around; no preflight).

**Planted faults:** 82 in the new parts of `ok.c`, one at a time, against `buffer_fields.py`, `random_fields.py`, `states.py` and `random_states.py`. The first run found 65. Of the other 17, 11 were gaps, and there are tests for
them now: the largest length that the compiler assumes (too small by one, or for a constant), a `len` of a field as the start of an inner loop and as an index of a fast copy, whether an open index counts in the decision to write a nest twice (two), the
order of two paths in an assignment of states behind pointers, `NULL + 0` in a slice, a hint about a length where it is not the reason, a hint for `bytes(t)`, and `len N.k` where `N` is a constant too. So 76 are found.
The last 6 change nothing: `group_element`, `varies` and `length` without their question about a buffer field (nobody gets there with one, or what they say then is only more careful than needed), a condition of the parser that could not fail and is gone, elements behind a
pointer that keep the name of its field, and a search for a type in a list where the other one never is.

Some of the 76 were stopped by a warning or an error of the C compiler, not by a wrong result. Three more were planted for that, so that the C is clean: `is_null` that asks the length in use, no test at all behind
a buffer field, and a `ref` that is a copy of the state. `buffer_fields.py` finds all three by wrong results or memory errors. Together: 85 planted, 79 found, 6 that change nothing.

One fault of my own came up in a comparison of 1,196 programs of the older tables and 119 files with the compiler of `0c5997e` (and again with that of `6205def`, with the same four differences): a `bytes(t)` where a `mut` buffer is needed ended the compiler, because the
new hint looked for a place in it. The tables of `buffers.py` have that program.

## Expectations that changed

1. `state_cases.py`: `x: mut F32[]` and `x: mut A` have other messages, since `mut` can begin a field now; the first at the `]`, where the length is missing. (`x: F32[]` and `x: A[2][]` keep place and text, and the text goes on.)
2. `tests/run.sh` counts 17 examples in `GUIDE.md`, not 15.
3. `malformed.py` has tokens for buffer fields and `ref`, so the changed programs for a seed are others than before.
4. `random_states.py` asks a method which states are plain. Its programs are the same.

No status, result or other message that a test expected is another one.

## What K3c and K3d can rely on

**A view of a C struct (K3c)** with a buffer field: `parse_length` and `find_length` need nothing but `Member`s, and also accept a length in a state inside, whatever kind of state that is. What changes is the C name: `f_` is written in
`put_steps`, `find_length` (`c_length`), `print_field` and `print_state`. `Size` as a length: `find_length` takes `TK_STORED` with an `Int` as value and refuses `U64` by `is_u64`; `load_buffer` hands the field to an
`int64_t` parameter, so a `size_t` above the largest `Int` must be dealt with there. `Void[]` and `Char[]` are new elements for `buffer_type`. `bytes32` and `align32` are only needed where `ok` lays out the struct itself.
A state with `const` members, or a view that nobody can write to, can use `Member.fixed`: it is "only C changes this" and nothing more; `fixed_note` has the text for a length.

**Handles as fields (K3d):** `plain = false` in `parse_state`; `check_is_null` accepts a buffer field, by `is_buffer_field`, and is the place for handles; `known_builtins` decides from when on `is_null` is a name. `load` reads a value to a
temporary at its place in the order, which is what "checked when read" (K3d-1) needs.

**`extern fn` (K3d):** `gen_view` gives a pointer and an effective length for every kind of buffer argument, in temporaries, so linked lengths and minimum sizes can be compared before the call. An empty view of a field can have a pointer that is not `NULL`.

**`PATH += e` (L18):** `put_steps` gives the place once, as text without side effects; the temporaries of a buffer field in it are those of this statement.

## The error of GCC that the first gate found, and K2d

The first gate of K3b, before K2d, failed with GCC in `make fuzz`: one of 300 programs of `random_fields.py`, seed 1, with `ok` and `-O3`. Program 272 gets an empty buffer and has to stop with status 3 at a slice
`x[1..len(x)]`; GCC went on, and read and wrote in front of the buffer. The C was right.

- **It is GCC PR tree-optimization/126313.** The pass `ifcombine` makes one test of two and drops the one for the empty buffer; VRP only supplies the range that it uses wrongly. So `-fno-tree-vrp`, with which I had
  seen the right result, takes away the range and not the cause. GCC 14.1 to 16.2 have it, 10.5 to 13.4 and trunk do not, nor has Clang. It is older than K3b and K2, and needs no states.
- **It is repaired by K2d,** in the emitted C: every `.c` has a guarded `#pragma GCC optimize ("wrapv", "wrapv-pointer")` behind its includes, for GCC 14 to 16. See [K2d-NOTES.md](K2d-NOTES.md).
- **The proof that the failure was this error and nothing else:** the same step of `make fuzz` passes with plain GCC 16.2.1 now ("Gate"). With `CC="gcc -DOK_NO_GCC_WRAPV"`, so without the block, the same step fails again, in the
  `-O3` build only (here the program crashes); and if only the C of program 272 in that build is compiled with the block, all 29,627 calls are right.

## On top of K2d

The three commits of K3b were rebased onto `6205def`. The part of `src/ok.c` that is K3b's did not change (`git range-diff`), so the planted faults were not run again.

- **What collided:** the line of `README.md` about these tests, and the steps of `test` and `fuzz` in the `Makefile`. Both sides are kept; K3b's tests run before `gcc_bounds.py` and `shapes.py`.
- **Builds of the new tests:** none has flags of its own. `buffer_fields.py` takes `BUILDS` from `records/run.py`, and `random_fields.py` takes `VARIANTS` from `random_buffers.py`, by way of `random_states.py`. So with sanitizers they
  have `-O1 -DOK_NO_GCC_WRAPV` since the rebase and still report a signed overflow (`gcc_bounds.py` tests these flags), and `-O2` and `-O3` build the C with the block, as it is emitted. No line of them had to change.
- **Comparisons with an older compiler:** none of the new tests has one. `compare.py` and `tests/records/run.py` go through `wrapv.without_block`.
- **The table of vectorized loops** above is the same with the block.

**The test that K2d could not have** is `fields` in `gcc_bounds.py` (`make test`). A buffer field, `s.b` or `s.t[i].w[k]`, goes to a function of the wrong shape:

```ok
fn callee0(x: mut U8[]) { sink(x[1..len(x)]); x[clamp(1, 0, len(x) - 1)] = 9; }
fn callee1(x: mut U8[]) { sink(x[0..1]); x[clamp(1, 0, len(x) - 1)] = 9; }
```

The stored length is 0 or -1 with a pointer that is not `NULL`, then 1, 2 and 3, and also 0 and 2 with `NULL`. Status and all memory are compared with the model. Both emitters, builtin and portable helpers, all modes of `gcc_bounds.py`.

| GCC 16.2.1, length 0 and -1 | Result |
|---|---|
| as emitted, with the flags alone, and with both | status 3, no byte changed, in every build |
| `-DOK_NO_GCC_WRAPV`, `-O0`, `-O1`, sanitizers (plain C is right) | the same (without the calls with `NULL`) |
| `-DOK_NO_GCC_WRAPV`, `-O2`, `-O3`, `-Os` (plain C is wrong) | wrong in all 12 builds: status 0, and a byte in front of the buffer is written |

- **Two functions and not one,** because of one build: `callee0`, the one that was asked for, is wrong in 11 of the 12. With `-Os`, `ok-opt` and the builtin helpers GCC happens to build it correctly, and `callee1` wrongly. The test wants
  that at least one is wrong exactly where plain C is, and `callee0` always with `-O2` and `-O3`.
- **The function has to stay a function.** If GCC inlines it, it knows from `ok_extent` more about the length, and only 4 of the 12 builds are wrong. So these builds have a declaration with `noinline` in front of the C (`-include`); the C itself is
  as emitted. The same calls also run without it. In a real program a function that is large or called often is not inlined either.
- With Clang 23.1.5 plain C is right, and nothing is wrong in any build.

## Gate

On `9588b26`, each target alone in its own clean copy of that commit, with plain GCC 16.2.1 20260810 and Clang 23.1.5, for `ok` and `ok-opt`. The numbers are exit statuses. After it only this file changed.

| Target | GCC 16.2.1 | Clang 23.1.5 |
|---|---|---|
| `make test` | 0 | 0 |
| `make test-v5`, `test-v6`, `test-v7` | 0, 0, 0 | 0, 0, 0 |
| `make fuzz` | 0, with `random_fields.py --programs 300 --cases 100 --seed 1` for both emitters | 0 |
| `make toolchain` | 0: AFFECTED (GCC PR 126313), protected | 0: AFFECTED by the error with floats, as before; not by the other one |

The four kernels of G0 give the C, headers and messages of `6205def` byte for byte, from `ok` and `ok-opt`.
