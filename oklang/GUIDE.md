# OkLang guide (v0.8-dev)

OkLang is a tiny typed language. **A file holds one function, or several that
call each other** (see [Several functions](#several-functions)), and can declare
[records](#records) and [constants](#constants) for them. It can use the functions, records and
constants of [other files](#modules). The `ok` tool type-checks it and translates it to C11. A function computes its result from its
parameters. It can also change buffers and use open files, but only those that a
C caller passes in: it cannot open files or allocate memory. For everything else it
calls [host functions](#host-functions), which the C program defines.

## Complete example

```
// parking.ok: fee in cents
fn parking_fee(minutes: Int, vehicle: Text, member: Bool) -> Int {
    let hours = (minutes + 59) / 60;          // round up
    if minutes <= 15 or vehicle == "bike" {
        return 0;
    }
    if vehicle == "truck" and not member {
        return hours * 900;
    } else if member {
        return hours * 250;
    }
    return hours * 400;
}
```

```
./ok check parking.ok                 # type-check only, prints the signature
./ok emit parking.ok > parking.c      # translate to C (only if the file is valid)
cc -std=c11 parking.c -o parking
./parking 130 car false               # prints: 1200
./ok header parking.ok > parking.h    # only for C programs: declares the functions
```

A second example, with a buffer and a file. Only C code can call it (see
[Embedding](#embedding-optional)):

```
// stamp.ok: store the sum of a record's bytes, modulo 256, in its last byte
fn stamp(file: File, record: Bytes, offset: Int) -> Int {
    let last = len(record) - 1;
    if last < 0 { return -1; }
    if read_at(file, record, offset, len(record)) != len(record) { return -1; }
    var sum = 0;
    for i in 0..last {
        sum = sum + record[i];
    }
    record[last] = sum % 256;
    if write_at(file, record, offset, len(record)) != len(record) { return -1; }
    return sync(file);
}
```

## Syntax

```
file   := { use } { fn | record | state | const | host | include | extern }  at least one fn or host
use    := "use" NAME ";"
const  := "const" NAME "=" ( TEXT | expr ) ";"     see Constants
        | "const" NAME ":" ETYPE "[" expr "]" "=" "[" expr { "," expr } "]" ";"
host   := "host" "fn" NAME "(" NAME ":" "Host" { "," NAME ":" PTYPE } ")" [ "->" TYPE ] ";"
record := "record" NAME "{" NAME ":" FTYPE { "," NAME ":" FTYPE } "}"
FTYPE  := "Int" | "Bool" | "F32" | "F64"
state  := "state" NAME [ "as" NAME ] "{" NAME ":" STYPE { "," NAME ":" STYPE } "}"
include := "include" TEXT ";"                      see What C declares
extern := "extern" "const" NAME "=" expr ";"
        | "extern" "state" NAME "{" NAME ":" [ "const" ] STYPE { "," NAME ":" [ "const" ] STYPE } "}"
        | "extern" "handle" [ "const" ] NAME ";"
        | "extern" "fn" NAME "(" [ NAME ":" CTYPE { "," NAME ":" CTYPE } ] ")" [ "->" CTYPE ] ";"     see Functions of C
STYPE  := ( ETYPE | "Bool" ) DIMS                 ETYPE can be a state above
        | HANDLE
        | [ "mut" ] ETYPE DIMS "[" "]" "len" ( expr | NAME { "." NAME } )     a buffer field
DIMS   := [ "[" expr "]" [ "[" expr "]" [ "[" expr "]" ] ] ]
fn     := "fn" NAME "(" [ NAME ":" PTYPE { "," NAME ":" PTYPE } ] ")" [ "->" TYPE ] block
CTYPE  := ETYPE | "Bool" | "Text" | HANDLE | "mut" NAME       a number, a state above, ...
        | [ "mut" ] ETYPE "[" ( "]" "len" NAME | expr "]" )    a buffer with its length; not as a result
HANDLE := [ "nullable" ] NAME                     the name of a handle
TYPE   := "Int" | "Text" | "Bool" | "F32" | "F64" | NAME     the name of a record; of a 'let' also HANDLE
PTYPE  := TYPE | HANDLE | "Bytes" | "Samples" | [ "mut" ] ETYPE "[" "]" | "File" | "Host" | [ "mut" ] NAME     a state
ETYPE  := "U8" | "I8" | "U16" | "I16" | "U32" | "I32" | "U64" | "I64" | "F32" | "F64" | NAME     of an element; the name of a state
        | "Size" | "Char" | "Void"                only for C, below an include, an extern or an "as"
block  := "{" { stmt } "}"
stmt   := "let" NAME [ ":" TYPE ] "=" expr ";"
        | "var" NAME [ ":" ( "Int" | "Bool" | "Text" | "F32" | "F64" ) ] "=" expr ";"
        | "var" NAME ":" ETYPE "[" expr "]" ";"   an array
        | "var" NAME ":" NAME ";"                 a state
        | PLACE "=" expr ";"
        | "ref" NAME "=" PLACE ";"                a name for a state in a state
        | "if" expr block [ "else" ( block | if-stmt ) ]
        | "for" NAME "in" expr ".." expr [ "step" expr ] block
        | "while" expr block                      only with a Host parameter
        | ( "break" | "continue" ) ";"            only in a loop
        | NAME "(" [ expr { "," expr } ] ")" ";"  a function without a result
        | "drop" NAME "(" [ expr { "," expr } ] ")" ";"   one with a result
        | "return" [ expr ] ";"                   no value in a function without a result
expr   := "if" expr "then" expr "else" expr
        | operators, literals, PLACE, "(" expr ")" and calls
          NAME "(" [ expr { "," expr } ] ")"; see Expressions
        | PLACE "[" expr ".." expr "]"            a slice, only as an argument
        | NAME "{" NAME ":" expr { "," NAME ":" expr } "}"
PLACE  := NAME { "[" expr "]" | "." NAME }        more than one step only in a state
```

- `let`, `var`, assignments, calls, `return`, `break`, `continue`, `use`, `const`, `include`, `host fn`, `extern fn` and `extern handle` end with `;`. Blocks always
  use `{ }`. No `;` after the `}` of a block, a function, or the declaration of a record or a state.
- `// ...` comments run to the end of the line. There are no block comments.
- Names: letters, digits, `_`; not starting with a digit; at most 63
  characters; case-sensitive.
- Reserved words (not usable as names):
  `fn let if then else return true false and or not Int Text Bool`
- `var for while in step break continue drop record state const use host include extern as handle nullable mut ref Bytes Samples File Host`, the types `F32 F64 U8 I8 U16 I16
  U32 I32 U64 I64 Size Char Void` and the built-in function names are not reserved. `let len = len(buf);` is valid: in an expression, a name followed by
  `(` always means a function, and any other name a variable or parameter.

## Several functions

A function can call the functions **above it in the same file**. The last one is
usually the one that the C program needs, and the others help it:

```
// levels.ok: brighten and stretch the first count pixels of an RGB8 image
fn level(value: Int, white: Int, lift: Int) -> Int {
    return clamp(value * 255 / white + lift, 0, 255);
}

fn u16(buf: Bytes, at: Int, big: Bool) -> Int {     // a 2-byte number, big- or little-endian
    return if big then buf[at] * 256 + buf[at + 1] else buf[at] + buf[at + 1] * 256;
}

fn levels(pixels: Bytes, header: Bytes, count: Int, lift: Int) -> Int {
    let white = u16(header, 2, true);
    if white == 0 { return -1; }
    for i in 0..count {
        pixels[3 * i] = level(pixels[3 * i], white, lift);
        pixels[3 * i + 1] = level(pixels[3 * i + 1], white, lift);
        pixels[3 * i + 2] = level(pixels[3 * i + 2], white, lift);
    }
    return count;
}
```

- A function cannot call itself or one that is defined further down, so there is
  no recursion.
- A call needs exactly one argument per parameter, of exactly its type. Nothing
  is converted. For a `File` parameter the argument is the name of a `File` parameter of the
  calling function, and for a [buffer](#buffers) the name of one, a slice or an array.
- Arguments are evaluated once each, from left to right, before the call. `Int`,
  `Bool` and `Text` are passed by value.
- A buffer is not copied: what the called function stores in it, the caller sees
  afterwards. The same buffer can be passed for two parameters, which are then
  two names for the same elements.
- **A runtime error in a called function stops the calling functions too**, with
  the same status. Elements and file data written before it stay written.
- A result must be used, for example in `let done = fill(buf, 0);`. To throw it away on purpose,
  write `drop fill(buf, 0);`. Only [functions without a result](#functions-without-a-result) are
  called as `fill(buf, 0);`. Like everything else, a call
  on the right of `and` / `or` or in a branch of a conditional expression runs
  only when it is needed.
- Function names must differ from each other. In a file with several functions,
  none can have the name of a built-in function of v0.7: `len`, `read_at`, `write_at`, `sync`,
  `add_fits`, `min` or `clamp`. A function with the name of a newer one, such as `max`, `sqrt` or `wrap_add`,
  is used instead of it wherever it is visible, also if its parameters do not fit the call. There is no
  overloading.
- Names of parameters and variables belong to one function; another function
  can use them again.

### Functions without a result

A function that only changes buffers, or calls others that do, needs no result. It has no `->`:

```
// meter.ok: keep the largest value of each of 8 lanes
fn raise(peaks: Bytes, lane: Int, value: Int) {
    if value <= peaks[lane] { return; }     // no value after 'return'
    peaks[lane] = value;
}

fn meter(peaks: Bytes, samples: Bytes) {
    for i in 0..len(samples) { raise(peaks, i & 7, samples[i]); }
}
```

- The end of the body returns. `return;` returns earlier.
- **A call of such a function is a statement:** `raise(peaks, 0, 9);`. It cannot be part of an
  expression.
- For a function with a result it is the other way round, so that no result is lost by accident:
  `sync(file);` is an error, and `drop sync(file);` throws the result away. `drop` needs a call.
- A runtime error in it stops the calling functions, as with every function.

## Constants

```
const LANES = 8;
const LANE_MASK = LANES - 1;            // computed by the compiler
const CHUNK = 1 << 16;
const DONE = "done";

fn chunks(size: Int) -> Int { return (size + CHUNK - 1) / CHUNK; }
```

- A constant is declared outside the functions, **above** everything that uses it. It is an `Int`,
  a `Text` or a float, and has no type annotation. [Tables](#tables-of-constants) have one.
- An `Int` constant is made of `Int` literals, other constants, parentheses, the operators
  `+ - * / % & | ^ << >> ~`, `wrap_add` and `wrap_mul`. There are no other calls, comparisons or
  `if` in it. A `Text` constant is one literal, and so is a float, with or without a `-`:
  `const FLOOR = 1e-10;`. [Its type](#floats) is that of each place where it is used.
- **What would be a runtime error is a compile error in a constant**, for example an overflow. The
  same expression in a function still stops the function when it runs.
- A use of a constant is exactly the same as a literal with its value.
- Its name must differ from the other constants, records, parameters and variables that are visible.
  It can be that of a function or a field.
- [Modules](#modules) share constants like functions: a file sees those of the modules that it names
  itself. Two modules can have different constants with one name, but one file cannot use both modules.

### Tables of constants

A table has elements of one [type](#buffers), and says how many:

```
const HEX: U8[16] = [48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 97, 98, 99, 100, 101, 102];
const WINDOW: F32[4] = [0.25, 0.75, 0.75, 0.25];

fn hex(value: Int, out: mut U8[]) {
    for i in 0..len(out) { out[i] = HEX[(value >> (4 * (len(out) - 1 - i))) & 15]; }
}

fn smooth(x: F32[], at: Int) -> F32 {
    var sum: F32 = 0.0;
    for i in 0..len(WINDOW) { sum = sum + x[at + i] * WINDOW[i]; }
    return sum;
}
```

- It is used like a read-only buffer: `HEX[i]`, `len(HEX)`, `HEX[0..4]`, or as an argument for a `U8[]`.
- Each element is what a constant can be: a computed `Int`, or one float literal with or without a `-`. One that does not
  fit the type is a compile error, and so is a wrong number of them. A table has 1 to 4096 elements.
- An index that is always valid, such as `HEX[v & 15]`, is not tested when the program runs.

## Modules

`use NAME;` makes the functions, records, [states](#states) and [constants](#constants) of the file `NAME.ok`
available, as if they were declared at the top of this file:

```
use edit;           // edit.ok, in the same directory

fn star(old: Edit) -> Edit { return apply(old, Change { rating: 5, clear: false }); }
```

- The `use` lines come first in a file, before every function, record and constant. Any file
  can be a module; it needs no mark. One without functions, only with records and constants, can be
  a module too.
- A module is only a name: no path, no `.ok`, no quotes. Its file is in the directory of
  **the file given to `ok`**, and is a regular file, not a symbolic link.
- **Only what a file declares itself, or a module that it names itself, is visible in
  it.** If `edit.ok` has `use rules;`, this file still needs its own `use rules;` to
  call a function of `rules.ok`. It can hold a value of a record type that it cannot
  name, for example with `let`, and read its fields.
- **Names of functions, and those of records and states, are unique in the whole program**, visible or not:
  they become names in C. There are no prefixes and no renaming.
- Each module is loaded once, also if several files use it, and before the files that
  use it. Two modules cannot use each other, directly or in a longer circle.
- Give `ok` the file at the top, not each module. `ok emit` writes one C file with the
  functions of all modules in it, and `ok header` declares them all. Both depend on
  every file of the program.
- So a module **with functions** can be part of only one of the C files that are linked
  into a program; otherwise these functions are defined twice. A module with only
  records, states, constants, [host functions](#host-functions) and [what C declares](#what-c-declares), `extern fn` included, can be part of any number.

## Records

A record is a value with named `Int`, `Bool`, `F32` and `F64` fields. Use it to pass values that
belong together, and to return more than one:

```
// edit.ok: rate a photo; a new top rating also picks it
record Edit { rating: Int, pick: Bool }

record Change { rating: Int, clear: Bool }

fn valid(rating: Int) -> Bool { return rating >= 0 and rating <= 5; }

fn apply(old: Edit, change: Change) -> Edit {
    if change.clear { return Edit { rating: 0, pick: false }; }
    if not valid(change.rating) { return old; }
    let pick = old.pick or change.rating == 5;
    return Edit { rating: change.rating, pick: pick };
}
```

- A record is declared outside the functions, **above** everything that uses it. It
  has 1 to 64 fields. A field is `Int`, `Bool`, `F32` or `F64`; there are no `Text`, buffer or
  nested record fields and no default values.
- **A literal gives every field, with its name, in the order of the declaration.**
  The values are evaluated once each, from left to right.
- `name.field` reads a field of a parameter or `let`. It works only on a name:
  instead of `apply(a, b).pick`, write `let e = apply(a, b);` and then `e.pick`.
- **A record never changes.** There is no `old.rating = 3;` and no `var` with a
  record. Make a new one with `let`, and copy the fields that stay the same:
  `Edit { rating: 3, pick: old.pick }`.
- Records can be parameters, results, `let` values and the branches of a
  conditional expression. They are passed by value. Two records with the same
  fields but different names are different types.
- `==` and `!=` do not accept records; compare the fields.
- A parameter, variable or loop index cannot have the name of a record declared
  above it. Fields can have any name, for example that of a variable.

## States

A state is memory with named fields that a function can change: what a program keeps from one call to the next. It is a struct in
C, which belongs to the C program:

```
// ramp.ok: gains that move to a new value over some samples
state Ramp { target: F32, start: F32, step: F32, pos: I32, len: I32 }
state Track { on: Bool, channels: U8, gain: Ramp, send: Ramp[8][2], out: F32[256] }
state Mixer { frame: U64, trk: Track[64], mix: F32[256] }

fn now(r: Ramp) -> F32 {
    return if r.pos >= r.len then r.target else r.start + r.step * f32(r.pos);
}

fn move_to(r: mut Ramp, target: F32, samples: Int) {
    let from = now(r);
    r.target = target;
    r.start = from;
    r.step = (target - from) / f32(max(samples, 1));
    r.pos = 0;
    r.len = samples;
}

fn add(out: mut F32[], in: F32[], r: Ramp) {
    let start = r.start; let step = r.step; let pos = r.pos;     // before the loop: see below
    for i in 0..len(out) { out[i] = out[i] + in[i] * (start + step * f32(pos + i)); }
}

fn mix(m: mut Mixer, n: Int) {
    fill(m.mix, 0.0);
    for t in 0..64 {
        if not m.trk[t].on { continue; }
        add(m.mix[0..n], m.trk[t].out[0..n], m.trk[t].gain);
        m.trk[t].gain.pos = m.trk[t].gain.pos + n;
    }
    m.frame = m.frame + n;
}
```

- **Fields** have the types of elements, `U8` to `I64`, `F32` and `F64`, or are a `Bool` or a state that is declared above. Each can be an array with
  a fixed size and up to 3 dimensions: `send: Ramp[8][2]` has 8 rows of 2, as in C. There is no `Int`: write `I64`. A `Text`, a record
  and the state itself cannot be fields. Memory that is not in the state is reached through a [buffer field](#buffer-fields).
- **A parameter `r: Ramp` is read-only, `r: mut Ramp` can be changed.** Both stand for the memory of the caller, and nothing is copied. The first name
  decides for all that is in the state: nothing in a read-only one can be stored to, or passed on as `mut`. Only what is behind a
  [buffer field](#buffer-fields) has a rule of its own.
- **A path** such as `m.trk[t].send[k][0].target` names a place in a state, with up to 16 fields and indexes. A number or a `Bool`
  there is read and stored like an element of a buffer: an `Int` that does not fit stops the function.
- **States and arrays on a path can be arguments**: `now(m.trk[t].gain)`, `add(m.mix, …)`, `m.trk[t].send[k]` for a `Ramp[]`. Buffers of
  states are `Ramp[]` and `mut Ramp[]`. An array with more than one dimension is only passed row by row.
- **A state is no value:** it cannot be a result, a `let`, a field of a record, or compared.
- An index in a path must be in its array, or the function stops with a runtime error, and it does so before anything is read, stored or passed. One
  that is certainly valid, as `t` above, is not tested when the program runs.

### Copying, clearing and local states

| Statement | Effect |
|---|---|
| `to = from;` | copies everything in a state to another one of the same type. A state can be copied to itself |
| `clear(state);` | stores 0, 0.0 or `false` in every field |
| `copy(to, from);` | also for buffers and arrays of states |
| `var r: Ramp;` `var some: Ramp[4];` | a state of the function itself, or an array of them, with 0 in every field each time the declaration is reached |

- **`to = from;` changes what is in `to`.** If `to` is a parameter, the memory of the caller has the new contents; the name does not
  stand for something else.
- **These need a plain state:** one of numbers, `Bool`, arrays, and other plain states. A state with a buffer field is not plain, and nor is one that
  such a state is in, because a copy would have the same pointers, and only the C program sets those.
- Local arrays and states share the [64 KiB](#arrays) of a function. Large states belong to the C program. Declare one before a loop and not in it,
  unless the zeros are needed again.

### Buffer fields

A state can have buffers that the C program allocates: a pointer in the state, and its length.

```
// mixer.ok: the buffers of a mixer, and what the sound card gives for one block
state Gain { target: F32, start: F32, step: F32, pos: I32, len: I32 }
state Track { buf: mut F32[2][] len room, room: U32, gain: Gain }
state Mixer { trk: Track[64], sum: mut F32[2][] len room, room: U32 }
state Block { frames: U32, in: F32[64][2][] len frames, out: mut F32[2][] len frames }

fn add_ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) {
    for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); }
}

fn mix(m: mut Mixer, io: Block) {
    let n = io.frames;
    for side in 0..2 { fill(m.sum[side][0..n], 0.0); }
    for t in 0..64 {
        ref track = m.trk[t]; ref g = track.gain;           // names for two states in m: see below
        for side in 0..2 {
            if is_null(io.in[t][side]) { continue; }        // not connected
            copy(track.buf[side][0..n], io.in[t][side]);
            add_ramp(m.sum[side], track.buf[side], g.start, g.step, g.pos, n);
        }
        g.pos = min(g.pos + n, g.len);
    }
    for side in 0..2 {
        if not is_null(io.out[side]) { copy(io.out[side], m.sum[side][0..n]); }     // io is read-only, its buffer is not
    }
}
```

- **`NAME: T[] len LENGTH`** is a buffer of `T`, a number in memory or a state. `mut` says that its elements can be changed. `F32[64][2][]` is
  an array of 64 by 2 buffers, which all have the length `LENGTH`. Several fields can have the same one.
- **The length** is an `Int` constant, a field of this state, or a field of a state in it (`len cfg.frames`), of a type up to `I64` but not `U64`.
- **Use it like any other buffer:** `track.buf[side][i]`, `len(io.out[0])`, a slice, `copy`, `fill`, and as an argument. An array of buffers is no argument.
- **`is_null(field)`** says whether the pointer is `NULL`. Then the buffer has no elements, whatever the length says, and nor has it if the length is below
  0. So `len` can be 0 where the field with the length is not.
- **Only the C program sets the pointer and the length.** There is no assignment to a buffer field. The field with the length can only be read, in
  every variable of that state, and so can a state in which it is: with `len cfg.frames`, all of `cfg` is read-only there.
- **The `mut` of a buffer field decides alone about its elements.** They can be changed also if the state is a read-only parameter, as `io.out` above, and without `mut` they
  cannot, also if the state can be changed.
- **Pass a buffer field to a function that has the loop**, as `add_ramp` above. There it is a parameter, and the loop is as fast as with every other
  buffer. In a loop that uses the field itself, `m.sum[side][i]`, each pass reads the pointer and the length again and tests the index, once for
  each time the field is there: a store, a call, or the C program could have changed what is around it. Some C compilers can still
  vectorize a simple loop of that kind, and others cannot; do not count on it.

### Names for a state in a state

**`ref g = m.trk[t].gain;`** gives a name to a state inside another one, until the end of the block. It is used like a parameter: `g.pos`, `now(g)`, and `g.pos = 0;` if
the state it is in can be changed.

- The indexes are computed and tested once, here. If `t` changes later, `g` stays where it is.
- The path goes through fields and arrays of a state only, not through a buffer: write a function with a parameter for `m.items[i]`.
- The name cannot get another place. `g = other;` copies `other` into the state, as for a parameter.

### The order of things

```
// order.ok: every result is 1
state Count { n: I32, used: Bool[4] }

fn bump(c: mut Count) -> Int { c.n = c.n + 1; return c.n; }

fn old_value(c: mut Count) -> Int {
    c.n = 0;
    return c.n + bump(c);                       // 0 + 1: the left side is read before the call
}

fn same_memory(a: mut Count, b: mut Count) -> Int {
    let before = b.n;
    a.n = before + 1;                           // if a and b are the same state, b.n changes too
    return a.n - before;
}
```

- **A number is read when the program comes to it, and that value stays.** What a later call or store does to the field does not change it.
- An assignment computes the indexes on the left side, then the value; then the indexes are checked, from left to right, then whether the value fits. So a
  function called on the right side has run, also if an index is wrong. The pointer and the length of a buffer field are read when its index is
  checked, each time.
- **Two names can stand for the same state, or for one inside the other.** Reads and stores happen where the program has them. C passes a
  state only as what it is: the same memory must not be two unrelated states, or a state and a buffer, except for an array in it.
- **Before a loop, copy the numbers that it needs into a `let`**, as `add` above does. A field can change at any time, so a loop reads
  it in each pass, and an index or a conversion with it is tested in each pass: `x[r.pos + i]` and `f32(r.pos + i)` are slow, with `pos` they
  are fast. The end of a loop is no problem: it is read once. Arrays in a state are as good as buffers: `m.mix[i]` with a loop index gets a loop
  without tests, like `out[i]`.

## What C declares

Most of what a program works on often exists in C already: a struct in a header, and the constants for its arrays. A program can use them as they are.
Take this header:

~~~c
/* deck/deck.h: what the C program gives to a deck */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DECK_CHANNELS 2
#define DECK_NOW UINT64_MAX              /* a frame: at once */

typedef enum deck_kind { DECK_GAIN, DECK_MUTE } deck_kind;

struct deck_msg {
    uint64_t frame;
    deck_kind kind;
    union { float f; uint32_t u; } value;
};
struct deck_block {
    const uint32_t rate;                 /* set once */
    uint32_t frames;
    const float *in[DECK_CHANNELS];      /* NULL: silent */
    float *out[DECK_CHANNELS];
    char title[32];
    size_t dropped;
};
struct deck;                             /* defined by the OkLang program */
~~~

```
include "deck/deck.h";                                  // deck.ok: a gain and a mute, on its structs

extern const DECK_CHANNELS = 2;
extern const DECK_NOW = -1;                             // all 64 bits
extern const DECK_MUTE = 1;

extern state deck_msg { frame: U64, kind: U32 }         // value is a union: its bits come as a number
extern state deck_block {
    frames: U32, rate: const U32,
    in: F32[DECK_CHANNELS][] len frames, out: mut F32[DECK_CHANNELS][] len frames,
    title: Char[32], dropped: Size
}

state Deck as deck { gain: F32, mute: Bool, last: deck_msg, next: U64 }

fn message(d: mut Deck, b: mut deck_block, msg: deck_msg, bits: Int) {
    if msg.frame != DECK_NOW and msg.frame < d.next { b.dropped = b.dropped + 1; return; }
    if msg.kind == DECK_MUTE { d.mute = bits != 0; } else { d.gain = f32_from_bits(bits); }
}

fn add(out: mut F32[], in: F32[], gain: F32) { for i in 0..len(out) { out[i] = out[i] + in[i] * gain; } }

fn run(d: mut Deck, b: deck_block) {
    if d.mute or text_is(b.title, "off") { return; }
    for c in 0..DECK_CHANNELS {
        if not is_null(b.in[c]) and not is_null(b.out[c]) { add(b.out[c], b.in[c], d.gain); }
    }
    d.next = d.next + b.frames;
}
```

| Declaration | Meaning |
|---|---|
| `include "deck/deck.h";` | the C of this program, and its header, have an `#include` with this path. The header must leave the compiler's options as it found them, see [GCC 14 to 16](#gcc-14-to-16) |
| `extern const NAME = VALUE;` | an `Int` constant that C has too, as a macro or in an `enum`. Used like every other [constant](#constants), also as a size |
| `extern state NAME { ... }` | **a view** of `struct NAME`, which C defines: some of its members, in any order |
| `state NAME as TAG { ... }` | an ordinary [state](#states) that is `struct TAG` in C, which no header defines. Its fields have their own names there, without `f_` |
| `extern fn NAME(...) -> TYPE;` | a function of C with the signature that it has there: see [Functions of C](#functions-of-c) |
| `extern handle NAME;` | a pointer to a `NAME` of C that only C looks into: see [Handles](#handles) |

They stand next to the other declarations, above their first use, and can be in a [module](#modules). A good place is one module for each C header.

- **`ok` does not read C, so the C compiler compares the two.** The emitted C and the header have a `_Static_assert` for each constant and each field. A
  value, a type, the size of an array, a `const` or a name that is wrong stops the C compiler, and the message names it. So does a field that is `volatile`,
  `_Atomic`, a bit-field, a part of a packed struct, or an array without a size, and two fields that share memory.
- **A view says only what the program needs.** Other members stay as they are: no program can read, change, copy or clear them. So a view cannot be copied with `=`,
  cleared, or be a `var`, and nor can a state with one in it. In all else it is a state: a parameter `deck_block` or `mut deck_block`, a field, an element
  of an array or a buffer, a place for a `ref`, with paths, [buffer fields](#buffer-fields) and the same checks.
- **Types** are exactly those of C: a `U32` is a `uint32_t` or what is the same type, and no `int`. An `enum` is a `U32` or an `I32`: the C compiler says which one. A
  struct in the struct has a view of its own, which is declared above and used as the type.
- **`const` before the type** says that the member itself is const in C, and has to be there if it is, and only then. See [below](#const-members).
- **A constant** is a number of any integer type in C. One of a `uint64_t` from 2^63 on is written as the `Int` with the same 64 bits, as in a [`U64`](#buffers): `UINT64_MAX` is -1.
- The path of a header has letters, digits, `_`, `-`, `.` and `/`. It is relative, and no part of it starts with a `.`. Which directories are searched is up to the C compiler. A
  header that several files name is included once.
- A name that starts with `ok_` belongs to the C that `ok` writes, so no struct or constant of C can have one. There is one view of a struct in a program, or one state that defines it.

### Const members

`rate: const U32` views a `const uint32_t rate`. The word stands once, after the `:` and before a `mut`, in an `extern state` and nowhere else.

**It is about the member, never about what a pointer points to.** That is what `mut` says, or its absence:

| In C | In the view | The elements |
|---|---|---|
| `const float *p` | `p: F32[] len n` | can only be read |
| `float *const p` | `p: const mut F32[] len n` | can be changed |
| `const float *const p` | `p: const F32[] len n` | can only be read |

- A view can ask for less than C allows: `p: F32[]` also fits a `float *p`, and `p: const F32[]` a `float *const p`. The `const` is never optional: it has to be there if the
  member is const, and must not be if it is not. The C compiler refuses both mistakes, for arrays of every dimension too.
- **A const field can only be read, with all that is in it**: numbers, arrays, and states with their fields. No assignment, `copy`, `fill`, `clear`, `mut` argument or `ref` gets around
  that. What is behind a pointer is not in it. No pointer and no length can be assigned, with or without the word; a length does not have to be const in C.
- **It says nothing about when the number changes.** C code can still change such a member, for example a host function that owns the struct. So a const field is read where the program reads
  it, each time, like every other one. If one value is to be used throughout, keep it in a `let`.
- With the [types of C](#size-char-and-void) it means the same: a `const Size` is read with the same test (status 4) and can be a length, a `const Char` is 0 to 255 and cannot. A `const mut Void[]` is a
  `void *const` to bytes that can be changed, and a `const Void[]` one to bytes that cannot. Passed on as a `U8[]`, a `Void[]` or `Char[]` stays what it is: without `mut`, or
  as an array in a const field, it is never a `mut U8[]`.

### Size, Char and Void

Three types are only there for C. They are known below the first `include`, `extern` or `as` of a program.

| Type | In C | Use |
|---|---|---|
| `Size` | `size_t` | a field, or the elements of a buffer: an `Int` from 0 on. **What is no `Int`, 2^63 or more, stops the function when it is read** (status 4), and nothing below 0 or too large for a `size_t` can be stored. It can be the length of a buffer field |
| `Char` | `char` | the same: a number from 0 to 255, also where a C compiler has a signed `char` |
| `Void[]` | `void *` | a buffer of bytes, as a buffer field or a parameter. Its length is in bytes, and it has no elements of its own |

- **`Char[]` and `Void[]` can be passed as a `U8[]`**, and `mut` ones as a `mut U8[]`: `text_is(b.title, "off")`, or a function that reads bytes. So a program looks into
  a `void *` with a function that has a `U8[]`.
- **A parameter `Char[]` or `Void[]` takes a buffer or an array of numbers of every type**, and its length is then the number of bytes: `f(x)` with 8 elements of `F32` gives it 32. It takes no
  buffer of states, no array of `Bool`, and no array of buffers: nobody gets at a pointer, a length or a state byte by byte.
- `copy` and `fill` take a `Char[]` and a `Size[]`, but no `Void[]`; both sides of a `copy` have one type, as always.
- A `Size` as the length of a buffer field is read, and tested, whenever the buffer is used, unless its pointer is `NULL`: then the length is 0, whatever it says.
- Arrays with `var`, tables, records and values do not have these types: use `U8` and `I64`.

### What the C compiler cannot see

These are duties of who writes a view, as [those of a call](#what-c-owes-a-running-call) are of the C program. List them next to it.

1. **A view names direct members of the struct only.** It names no member of a union, and no member of a union or a struct that has no name itself: C lets a program write
   `s.u` for `struct { union { float f; uint32_t u; }; }`, and one such member looks like any other field. For what is in a union, write a C function that gives it as a number.
2. All that a view shows has a valid value before the first call: a `Bool` is 0 or 1, and nobody has forgotten to set a length.
3. Behind a buffer field are as many elements as its length says, and behind a `Void[]` plain bytes: no pointers, no structs with a view, and no `Bool`.
4. Nothing that a program can write to is a part of something that it cannot see: a counter, a lock or a pointer of the C program.
5. Two C types can be the same type for the compiler, for example `size_t` and `uint64_t` on Linux, but not on macOS. So the C has to be compiled for each target, and
   `Size` is right for a `size_t` on all of them.
6. Every C file that uses the struct is compiled with the same flags. A C++ compiler that reads the header compares sizes and places, but not the types.

## Functions of C

A program can call a function that C has already, with the signature that it has there. This header is what the examples use:

~~~c
/* deck/store.h: settings, files and levels of a C program */
#ifndef DECK_STORE_H
#define DECK_STORE_H
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct node node;                       /* a parsed document: all readers take and give const pointers */
const node *node_get(const node *v, const char *key);           /* NULL: there is none */
double node_num(const node *v, double dflt);                    /* dflt: v is NULL, or no number */
bool node_int(const node *v, int64_t *out);

typedef struct file file;
int64_t file_read(file *f, void *to, size_t n, uint64_t at);    /* how many bytes; below 0: an error */
const char *file_error(int code);                               /* a text that is always there */

struct event { uint64_t frame; uint16_t kind; union { float gain; uint32_t bits; } value; };

static inline float db_to_gain(float db) { return db <= -60.0f ? 0.0f : powf(10.0f, db * 0.05f); }

/* Adapters, for what cannot be bound as it is. */
static inline uint32_t event_bits(const struct event *e) { return e->value.bits; }
int64_t node_text(const node *v, char *to, size_t size);        /* copies the text: its length, or -1 */
#endif
~~~

`store_c.ok`, one file with everything that `deck/store.h` gives to OkLang:

```
include "deck/store.h";

extern handle const node;                                       // const node *
extern fn node_get(v: nullable node, key: Text) -> nullable node;
extern fn node_num(v: nullable node, dflt: F64) -> F64;
extern fn node_int(v: nullable node, out: mut I64[1]) -> Bool;
extern fn node_text(v: nullable node, to: mut Char[] len size, size: Size) -> I64;

extern handle file;                                             // file *
extern fn file_read(f: file, to: mut Void[] len n, n: Size, at: U64) -> I64;
extern fn file_error(code: I32) -> Text;

extern state event { frame: U64, kind: U16 }
extern fn event_bits(e: event) -> U32;
extern fn db_to_gain(db: F32) -> F32;
```

`strip.ok`, a program with `use store_c;`:

```
use store_c;

state Strip as deck_strip { gain: F32, color: I64, name: Char[16], name_len: U8, take: nullable file }

fn load(s: mut Strip, root: node) -> Bool {
    let v = node_get(root, "strip");
    if is_null(v) { return false; }
    var color: I64[1];
    s.gain = db_to_gain(f32(node_num(node_get(v, "gain_db"), 0.0)));
    s.color = if node_int(node_get(v, "color"), color) then color[0] else -1;
    s.name_len = max(node_text(node_get(v, "name"), s.name), 0);
    return true;
}

fn read_all(f: file, to: mut U8[], at: Int) -> Int {
    var done = 0;
    for pass in 0..len(to) {
        let got = file_read(f, to[done..len(to)], at + done);   // the length comes from the slice
        if got < 0 { return got; }                              // a failure is a result, and no runtime error
        done = done + got;
        if got == 0 or done == len(to) { break; }
    }
    return done;
}

fn header(s: Strip, h: mut U8[]) -> Int {
    if is_null(s.take) { return 0; }
    return read_all(s.take, h, 0);                              // tested once more here, since the type says that it can be NULL
}

fn on_event(s: mut Strip, e: event) { if e.kind == 1 { s.gain = f32_from_bits(event_bits(e)); } }
```

### How to bind a function

`extern fn` repeats the prototype of the C function, with its own name and the same parameters in the same order. The C compiler compares the two: see
[below](#what-the-c-compiler-compares).

| Parameter or result in C | In the `extern fn` | In the call |
|---|---|---|
| `uint8_t`, `int8_t`, ... `uint64_t`, `int64_t`, `size_t`, `char` | `U8`, `I8`, ... `U64`, `I64`, `Size`, `Char` | an `Int`. **One that does not fit stops the function (status 4), and C is not called.** A `U64` has the 64 bits of the `Int`, as in a buffer |
| `int`, `unsigned`, an `enum` | `I32`, `U32`; the C compiler says which one an `enum` is, mostly `U32` | an `Int` |
| `float`, `double`, `bool` | `F32`, `F64`, `Bool` | the same |
| `const char *` | `Text` | a `Text`. As a result, only a text that is never changed and never freed; `NULL` is status 8 |
| `const T *p` with its length `n` | `p: T[] len n, n: Size` | **a buffer, and nothing for `n`** |
| `T *p` with its length `n` | `p: mut T[] len n, n: Size` | the same with a buffer that can be changed |
| `uint8_t out[20]`, `int64_t *out` | `out: mut U8[20]`, `out: mut I64[1]` | a buffer with **at least** that many elements, else status 3 |
| `const void *p`, `const char *p` with a length in bytes | `p: Void[] len n`, `p: Char[] len n` | a buffer of numbers of any type; `n` is its number of bytes |
| `const struct s *p`, `struct s *p` | `p: s`, `p: mut s` | a [state](#states), also a [view](#what-c-declares) or one with `as` |
| `h *p` | `p: h` or `p: nullable h`, with `extern handle h;` | a [handle](#handles) |
| `void` as the result | no `->` | the call is a statement |

- **A buffer never goes to C without its length.** `len n` names the parameter that is the length, which can stand before or behind the buffer and has a type of integers. The call does not write it: ok takes
  it from the buffer or the slice, in elements. If it does not fit the type of `n`, that is status 4. Several buffers can have one length, `out: mut F32[] len n, in: F32[] len n, n: U32`: if theirs
  differ, that is status 3. To pass less, pass a slice.
- **Everything is tested before the call.** All arguments are computed, from left to right. Then they are tested in the order of the parameters. If a test fails, the function stops, and C is never called.
- **What the function gives** is an ordinary value: a `U8` is known to be 0 to 255, a `Size` from 2^63 on is status 4, and a `Bool` is a `Bool`. Whatever says "it did not work" is up to the program. A result has to be used, or
  thrown away with `drop`.
- An `extern fn` can be called anywhere, also without a `Host`, by every function below it. It can be `static inline` in the header. An empty buffer can be a `NULL` in C.
- Its name and those of its types go to C as they are; names of parameters are only for the reader, and cannot be those of a handle, a state or a constant that the file sees. There is no `Int` in it, no record, no `Bytes` and no `Samples`: write `I64`, a state, `mut U8[]`.
- **One file for each C header, with only declarations in it.** Every program can `use` it, also several programs that are linked together: it defines nothing. `ok` does not take it by itself, since a program needs a function.
  A file that is changed there is checked with the first program that uses it.

### Handles

`extern handle file;` makes the type `file`, which is a `file *` in C. The program passes it on, and nobody but C knows what it points to. The struct can be incomplete.

- **It is borrowed.** A handle comes from C: as a parameter, a field of a state, or the result of an `extern fn`. It can have a name with `let`, and be an argument. That is all: it cannot be returned, stored in a state,
  put into a `var`, compared, or made. So no copy lives longer than the call that got it. A state with a handle in it cannot be copied, cleared or be a `var`; only C sets the field.
- **A `file` is never `NULL`, a `nullable file` can be.** For a plain one that is tested wherever it comes from C: a parameter when the function starts, a field each time it is read, a result when it is there. `NULL` is status 8.
- `is_null(h)` asks for a `nullable` one. It can be passed where a plain one is needed, or get a plain name with `let f: file = s.take;`: then it is tested there, and `NULL` is status 8 before anything is called. A plain
  one is good for a `nullable` parameter too. An `if is_null(h) { ... }` does not change its type.
- **`extern handle const node;`** is a `const node *` wherever it stands: as a parameter, a result, a field and a `let`. A function of C that changes the object takes a `node *`, and the C compiler refuses to bind it. That is what it is
  good for: most readers of a document take and give const pointers.
- **There is one declaration for a name,** plain or `const`, and no way from one kind to the other. If C uses a type both ways, declare it plain, and write a small function in C for each reader, which needs no cast:
  `static inline float mixer_level(mixer *m) { return bm_mixer_level(m); }`. If both kinds have to go around in a program, give the struct a second name in C, `typedef struct node node_edit;`, declare
  `extern handle node_edit;` as well, and one C function `const node *node_view(node_edit *n) { return n; }`. The way back does not exist.
- In a view, `take: file` fits a member `file *take`, and `take: const file` a `file *const take`, as for [every field](#const-members). `root: node` fits a `const node *root`.
- There are no buffers and no arrays of handles, and a conditional expression does not give one: use an `if` statement with a call in each block.

### What must stay an adapter in C

An adapter is a small C function in front of one that cannot be bound, or must not. Put it `static inline` into a header of its own if it only reads, else into a C file.

| In C | The adapter |
|---|---|
| a struct as a value or a result, a pointer to a pointer, `...`, a pointer to a function | takes and gives numbers, states and buffers |
| a result that points to a struct with a view, `const struct event *next(queue *q)` | copies it into a state of the caller, `to: mut event`, and says whether there was one |
| a second result, `bool node_int(const node *v, int64_t *out)` | none: bind `out: mut I64[1]`, and pass a `var out: I64[1];` |
| a member of a union, or of a struct without a name | gives it as a number: `event_bits` above, with `f32_from_bits` in OkLang |
| a number that several threads use | reads or writes the atomic with the right order |
| a text that is freed or changed later, or no text for `NULL` | copies it into a buffer (`node_text`), or compares it: a `Text` that C gives has to stay for ever |
| a length that is no number of elements: frames of two channels, an end pointer, a size of all rows | takes the number of elements, tests it and computes the rest |
| `NULL` for a buffer with a length of 0 is not allowed, or `NULL` means something of its own | tests the length first, or is a function with another name for that meaning |
| a function that is not safe for *every* value of its types: an index without a test, a `float` that becomes an `int`, an `enum` with a `switch` that has no `default` | tests that first, and gives an error as its result |
| memory that must not overlap: `restrict`, `memcpy` | copies in the right order, or refuses it |
| a lock, or whatever else has to be given back | **none.** A runtime error between the two calls would leave it locked. C takes it before the call into OkLang and gives it back after that |
| a function that closes, frees, keeps or hands over the object, or moves memory of which a state has a view | **none. This stays in C,** before or after the call into OkLang |

A function that needs to look into a state which OkLang defines (`state Mixer as bm_mixer`) stands in a C file that includes the header of `ok header`; in a header that the program includes, the struct is not complete yet.

### What a binding promises

The C compiler knows the types. The rest is up to who writes the `extern fn`, and to the review of that file:

1. **The function is safe for every call that OkLang can make:** all values of its types, empty buffers, and buffers and states that are the same memory or overlap.
2. **It keeps [what C owes a running call](#what-c-owes-a-running-call):** it keeps no pointer that it got, and nothing that the running functions have is freed, moved, or gets another length, also not through a handle or another pointer. It can change numbers in
   everything that is `mut` or behind a handle, and the program sees that where it reads them again; what has a name with `let` stays as it was.
3. What it stores is valid, also if it fails: a `Bool` is 0 or 1. It has a result of its type in every case, and it returns: no `longjmp` and no `exit` over the functions that are running.
4. A parameter that must not be `NULL`, for example one with `__attribute__((nonnull))`, is no `nullable` handle, and no buffer that can be empty.
5. A `Text` that it gives is never changed and never freed. A handle that it gives is valid until the call into OkLang that got it has returned.
6. If the audio thread calls it, it does not wait, allocate or log.

### What the C compiler compares

The emitted C and the header have this for each `extern fn`, and stop with the message if the type is not exactly that one: number and order of parameters, widths, `const`, levels of pointers, the result.

```c
OK_LAYOUT(OK_IS_FUNCTION(file_read, int64_t (*)(file *, void *, size_t, uint64_t), int64_t (*)(struct ok_nothing *)), "another type in C: extern fn file_read(f: file, ...) -> I64");
```

- A `const` that is missing on one side is another type, in both directions, and so is a prototype without parameters, `int f();`, which says nothing. A `const` of the parameter itself does not matter, nor does a `typedef` for the same type.
- A name that no header declares stops the C compiler, too. The function is not declared again, so it can be `static inline`, and a macro with its name does no harm: the call is `(file_read)(...)`.
- C++ has no `_Generic`, so there the header compares nothing of a function. The emitted C is always compiled as C.
- Two C types can be the same one: `Size` and `U64` on Linux. On macOS they are not, so the C has to be compiled for each target.

### What a call costs

- The call itself, and nothing else for a handle, a `Bool`, a float, a `Text` or a state. Nothing is copied.
- One test for each number that does not surely fit: `v & 255` for a `U8`, a constant, or a `let` with a known range need none. One for each buffer after the first with the same length or with a least length, and
  one for the length itself. Of what is known when the program is compiled, such as the size of an array, nothing is tested.
- One test for each plain handle that is a parameter, is read from a field or comes from C, and for each `nullable` one that is passed as a plain one; for a result that is a `Size`, too. Give a handle a name before a loop.
- **A `static inline` function is inlined,** also by GCC 14 to 16: in a loop whose tests all went [before it](#variables-and-loops) nothing is left of the call but what the function does. A function in another file is a call in each pass, and no C compiler makes vectors
  of such a loop. In a hot loop, give the whole buffer to one C function, or write the kernel in OkLang.
- After a call, fields of states and elements of buffers are read again. A number that stays the same belongs into a `let`.

## Host functions

A host function is declared in OkLang and defined in the C program. With them a program
can do what the language cannot: wait, ask a database, answer a request. The C program
passes its state as a `Host`. These two files send waiting jobs until the C program stops.

`flow_sync.ok`, what the C program provides:

```
record Job { found: Bool, id: Int, size: Int }

host fn sync_stopping(ctx: Host) -> Bool;
host fn sync_next(ctx: Host, after: Int) -> Job;                // the first job with a larger id
host fn sync_send(ctx: Host, id: Int, buffer: Bytes) -> Int;    // 0, or -1 if it did not work
host fn sync_wait(ctx: Host, seconds: Int) -> Int;              // ends early if there is work, or to stop
```

`op_sync.ok`, the rules and the control flow:

```
use flow_sync;

fn sync_delay(failures: Int) -> Int { return min(60, 1 + failures * failures); }

fn sync_run(ctx: Host, buffer: Bytes) -> Int {
    var last = 0;
    var sent = 0;
    var failures = 0;
    while not sync_stopping(ctx) {
        let job = sync_next(ctx, last);
        if not job.found {
            let woken = sync_wait(ctx, 60);
        } else if job.size > len(buffer) {
            last = job.id;                    // never fits: skip it
        } else if sync_send(ctx, job.id, buffer) == 0 {
            last = job.id;
            sent = sent + 1;
            failures = 0;
        } else {
            failures = min(failures + 1, 10);
            let woken = sync_wait(ctx, sync_delay(failures));
        }
    }
    return sent;
}
```

- `host fn` declares a function without a body, **above** the functions that call it.
  Its first parameter is a `Host`. The others can have any type. The result is an `Int`,
  a `Bool`, a float or a record, not a `Text`, or there is none: `host fn log(ctx: Host, code: Int);`. Parameters can be states, too.
- **A `Host` is only passed on.** It is a parameter of a function, never a variable, a
  field or a result. It cannot be compared, or made from an `Int`. A normal function can
  have a `Host` parameter in any place, and calls host functions only if it has one.
- A call is like any other: arguments from left to right, once each, and the call happens
  exactly when the expression is evaluated, even if its result is not used. A buffer can
  have other elements afterwards.
- **An ordinary failure is a result**, for example -1 or a record with a `Bool`. The C
  function can also fail as a whole: that is a runtime error (status 8), and stops all
  calling functions.
- A host function has the C interface that OkLang gives it, and is written for this program. A function that exists already
  in C, with a signature of its own, is an [`extern fn`](#functions-of-c), and needs no `Host`.

### while

`while condition { ... }` evaluates the `Bool` condition before every pass, with all host
calls in it, and ends when it is `false`. The body may run zero times. Only a function with
a `Host` parameter can contain a `while`, because nothing else could end some of them.

- `break;` ends the loop and `continue;` goes on with the condition, as in every
  [loop](#variables-and-loops). The end of a function with a result needs a `return` even after
  `while true { ... }`.
- Use `for` wherever the number of passes is known at the start, and ask in it whether to
  stop: `for i in 0..n { if sync_stopping(ctx) { return i; } ... }`. `while` is for waiting,
  and for work that goes on until the program ends.

### Applications

By convention, an application starts in `fn app_main(ctx: Host) -> Int`; the C program
calls `ok_fn_app_main` after its own setup. There are no function values and no lookup by
name: to run an OkLang function later, or for a request, OkLang passes an `Int` tag to a
host function such as `host fn on_request(ctx: Host, path: Text, tag: Int) -> Int;`, and
the C program calls the function that belongs to the tag.

## Types and literals

| Type   | Values                         | Literals                    |
|--------|--------------------------------|-----------------------------|
| `Int`  | signed 64-bit integers         | `0`, `42`, `-7`, `0xFF`     |
| `F32`, `F64` | floats with 32 and 64 bits | `0.5`, `1e-10`, `-2.5e3` |
| `Bool` | truth values                   | `true`, `false`             |
| `Text` | byte strings                   | `"go"`, `""`, `"a \"b\""`   |

- `Int` range: `-9223372036854775808` to `9223372036854775807`.
- `0x` starts a hexadecimal literal, with digits in upper or lower case. The largest one is
  `0x7FFFFFFFFFFFFFFF`, the largest `Int`.
- `Text` literals are on one line, in double quotes, at most 1024 bytes. The
  only escapes are `\"`, `\\`, `\n`, `\t`.
- **Nothing is converted by itself.** [Functions](#between-int-f32-and-f64) convert between `Int`, `F32` and
  `F64`; there are no other conversions.
- The name of a [record](#records) is a type too. Its literals look like
  `Edit { rating: 3, pick: true }`.

These types are **borrowed**: only a parameter can have them, and the
caller keeps owning what is behind them.

| Type      | What the caller passes                     | Use                                   |
|-----------|--------------------------------------------|---------------------------------------|
| `T[]`     | [buffer](#buffers) that the function only reads | `buf[i]`, `len(buf)`             |
| `mut T[]` | buffer that it can change                  | also `buf[i] = v;`                    |
| `Bytes`   | the same as `mut U8[]`                     | also file calls                       |
| `Samples` | the same as `mut I16[]`                    |                                       |
| `File`    | open file                                  | `read_at`, `write_at`, `sync`         |
| `Host`    | its own state                              | calls of [host functions](#host-functions), `while` |

A borrowed name cannot be returned, copied with `let`, compared or assigned. It
can be passed to another function.

## Variables and loops

- `let x = expr;` never changes. `var x = expr;` holds an `Int`, a `Bool`, a `Text`, an `F32` or an `F64`
  that `x = expr;` can replace by another one of the same type. Parameters and loop indexes cannot be
  assigned.
- `for i in A..B { ... }` runs the body with `i` equal to `A`, `A + 1`, and so on
  up to `B - 1`; when `B <= A` it does not run. `A` and `B` are `Int`
  expressions, each evaluated once, before the first pass. Changing a `var` used
  in them does not change the loop.
- `for i in A..B step S { ... }` counts in steps: `A`, `A + S`, `A + 2 * S`, and
  so on, as long as `i` is below `B`. `S` is evaluated once, after `A` and `B`.
  Without `step` it is 1. A step of 0 or less stops the function with a runtime
  error, even if the loop would not run. Going past `B` never overflows, so any
  positive step is fine. There is no counting down; use `B - 1 - i`.
- `i` is visible only in the body. A `var` or `let` in the body starts afresh on
  every pass.
- `break;` ends the innermost loop, and `continue;` its current pass. `return` leaves the loop and
  the function. Nothing can follow one of them in the same block.
- Every `for` ends, because its number of passes is fixed at the start.
- `while` exists only in functions with a `Host` parameter; see [while](#while). Elsewhere, give the
  loop a limit. This one gives the position of the first 0, or `len(buf)`:

```
fn first_zero(buf: Bytes) -> Int {
    var at = 0;
    for pass in 0..len(buf) {
        if buf[at] == 0 { break; }
        at = at + 1;
    }
    return at;
}
```

## Buffers

A buffer is a row of numbers in memory that belongs to somebody else. The type of a parameter says what they are,
and whether the function can change them:

```
// mix.ok: add a stereo recording to two channels, with a fade
fn add(channel: mut F32[], samples: I16[], side: Int, start: F32, step: F32) {
    for i in 0..len(channel) {
        channel[i] = channel[i] + f32(samples[2 * i + side]) / 32768.0 * (start + step * f32(i));
    }
}

fn mix(left: mut F32[], right: mut F32[], samples: I16[], at: Int, start: F32, step: F32) {
    let part = min(len(left), len(right));
    add(left[0..part], samples[2 * at..2 * (at + part)], 0, start, step);
    add(right[0..part], samples[2 * at..2 * (at + part)], 1, start, step);
}
```

| Elements | Read as | Can store |
|---|---|---|
| `U8` `U16` `U32` | `Int` | 0 to 255, 65535, 4294967295 |
| `I8` `I16` `I32` | `Int` | -128 to 127, -32768 to 32767, -2147483648 to 2147483647 |
| `I64` | `Int` | every `Int` |
| `U64` | `Int` with the same 64 bits | every `Int` |
| `F32` `F64` | `F32`, `F64` | all of that type |

- **`T[]` is read-only, `mut T[]` can be changed.** A read-only buffer cannot be stored to, nor passed where a `mut` one is
  needed; the other way round is fine. `Bytes` is `mut U8[]` and `Samples` is `mut I16[]`, and either spelling fits the other.
  In new code, write the types with brackets: they say who changes what.
- The types of elements are not types of values: a parameter, `let` or result is an `Int`, never a `U8`.
- `len(buf)` is the number of elements, not of bytes.
- `buf[i] = value;` stores a number. An `Int` is never truncated or clamped.
- An index below 0 or not below `len(buf)`, or a value outside the element's
  range, stops the function with a runtime error. The index is computed first,
  then the value; then the index is checked, then the value's range.
- **An element of a `U64` from 2^63 on reads as a negative `Int`**: the largest one is -1. `==`, `!=`, `wrap_add`, `wrap_mul` and the bit
  operators do not care, but `<`, `/`, `>>` and `f64(...)` take it for negative. Ask for special values, such as -1 for "all bits set", before comparing.
- Two names can stand for the same elements, or for overlapping parts of one buffer. Every read and store happens where the
  program has it, so a store through one name is seen through the other.

### Slices

`buf[from..to]` is a view of a part of a buffer, from the element `from` up to the one before `to`. **It can only be an argument
for a buffer**, and nothing is copied: what the called function stores in it is in the buffer.

- The function stops with a runtime error unless `0 <= from <= to <= len(buf)`. So `buf[n..n]` is empty, also at the end, and
  `buf[0..len(buf)]` is the whole buffer. Both ends must be there.
- Arguments are complete, with these checks, one after the other: in `f(a[x..y], g(b))` the slice is
  checked before `g` is called.
- A buffer that is passed on whole needs no slice. Slices of slices go through a function.

### Copying and filling

| Call | Effect |
|---|---|
| `copy(to, from);` | stores all elements of `from` in `to`. Both have the same type of elements, and a runtime error stops the function if they do not have the same length |
| `fill(buf, value);` | stores one value in all elements. It has to fit, also if `buf` is empty |

Both are statements, and take arrays, slices and tables: `copy(line[0..n], block);`. In a `copy` the two parts can overlap, as if `from` was
read completely first.

### Arrays

`var NAME: T[SIZE];` declares an array, for example a work area or a small state. It is used like a `mut T[]`:

```
// biggest.ok: how often the most frequent byte occurs
fn biggest(data: U8[]) -> Int {
    var counts: U32[256];                    // all 0
    var most = 0;
    for i in 0..len(data) {
        counts[data[i]] = counts[data[i]] + 1;
        most = max(most, counts[data[i]]);
    }
    return most;
}
```

- **All elements are 0 each time the declaration is reached.** That takes time, so declare an array before a loop and not in it,
  unless the zeros are needed again.
- The size is computed by the compiler like an [`Int` constant](#constants): `var work: F32[2 * LANES];`. There is one dimension.
- The arrays of a function have at most 64 KiB together. They are on the stack of the C program, next to those of the functions that called it.
- An array lives until the end of its block. It can be passed on, but not assigned as a whole or returned: `copy` it into a buffer.
- An index that is always valid is not tested when the program runs: `counts[data[i]]` above, or `window[i & 7]` for 8 elements.

### Bytes and Text

| Call | Result |
|---|---|
| `bytes(text)` | the bytes of a `Text` as a `U8[]`, without the 0 at its end. Only an argument, like a slice |
| `text_len(buf)` | the number of elements before the first 0 |
| `text_is(buf, text)` | `Bool`: whether the elements before the first 0 are those of the `Text` |

- `buf` is a `U8[]`. **If there is no 0 in it, `text_len` and `text_is` stop the function with a runtime error;** they never read past its end.
- `len(bytes(text))` is the length of a `Text`.
- **There is no way from a buffer to a `Text`.** A `Text` never changes and always ends with a 0, and nobody can promise that for
  a buffer. Copy into a buffer instead, or compare with `text_is`.

```
// command.ok: which command is in a message of 32 bytes
const GO = 1; const STOP = 2; const UNKNOWN = -1;

fn command(message: U8[]) -> Int {
    let word = 8;                                   // it starts here, and ends with a 0
    if text_is(message[word..32], "go") { return GO; }
    if text_is(message[word..32], "stop") { return STOP; }
    return UNKNOWN;
}

fn answer(message: mut U8[], text: Text) {
    fill(message, 0);
    copy(message[0..len(bytes(text))], bytes(text));
}
```

## Int functions

| Call               | Result                                                            |
|--------------------|-------------------------------------------------------------------|
| `add_fits(x, y)`   | `Bool`: `true` if `x + y` fits in `Int`; never a runtime error    |
| `min(a, b)`        | the smaller one                                                   |
| `max(a, b)`        | the larger one                                                    |
| `abs(x)`           | `x` without its sign; a runtime error for the smallest `Int`      |
| `clamp(x, lo, hi)` | `lo` if `x < lo`, `hi` if `x > hi`, otherwise `x`                 |
| `wrap_add(a, b)`   | the lowest 64 bits of `a + b`: wraps around, never a runtime error |
| `wrap_mul(a, b)`   | the lowest 64 bits of `a * b`, in the same way                    |

- All arguments are `Int`, and all are evaluated, from left to right. `min`, `max` and `abs` also take
  [floats](#functions-of-floats).
- `clamp` with `lo > hi` stops the function with a runtime error.
- `wrap_add` and `wrap_mul` are for hashes and checksums, for example
  `hash = wrap_mul(hash ^ buf[i], 1099511628211);`.

This loop goes through a buffer in blocks. The last one may be shorter:

```
for start in 0..count step size {
    let block = min(size, count - start);
    ...
}
```

## Bits

The bit operators work on the 64 bits of an `Int` in two's complement, so -1 has all bits set.

| Operator   | Result                                                                       |
|------------|------------------------------------------------------------------------------|
| `a & b`    | the bits that are set in both                                                |
| `a \| b`   | the bits that are set in one of them, or in both                             |
| `a ^ b`    | the bits that are set in only one of them                                    |
| `~a`       | all bits of `a` changed: `-a - 1`                                            |
| `a << n`   | `a * 2^n`; a runtime error if that does not fit in an `Int`                  |
| `a >> n`   | `a / 2^n`, rounded down, so the sign stays: `-7 >> 1` is `-4`                |

- **A shift count that is not 0 to 63 stops the function** with a runtime error of its own. It is
  tested before the overflow of `<<`.
- **Next to another operator that computes an `Int`, a bit operator needs parentheses**, on both
  sides, whichever comes first: `(a << 8) | b`, `(x + 7) & 0xF8`, `(~a) & b`, `x & (-x)`. Only a series
  of the same one does not: `a | b | c`, computed from left to right. A negative literal such as `-1` is no
  operator. Comparisons, `and`, `or` and `not` need none: `flags & 4 != 0 and ready`
  means `((flags & 4) != 0) and ready`.
- For `Bool` there are `and`, `or`, `not` and `!=`.

`Int` is signed and has 64 bits. What needs 32 bits, or 64 without a sign, takes a mask:

```
// bits.ok: what other languages do with unsigned numbers
const U32 = 0xFFFFFFFF;

// v is 0 to 0xFFFFFFFF in the functions with 32 bits, and n is 0 to 31
fn rotate_left32(v: Int, n: Int) -> Int { return ((v << n) | (v >> (32 - n))) & U32; }
fn add32(a: Int, b: Int) -> Int { return (a + b) & U32; }
fn multiply32(a: Int, b: Int) -> Int { return wrap_mul(a, b) & U32; }      // the product need not fit an Int

// 64 bits of two halves, each 0 to 0xFFFFFFFF. The result is negative if the highest bit is set.
fn join64(high: Int, low: Int) -> Int { return wrap_mul(high, 0x100000000) | low; }

// a >> n that brings in zeros and not copies of the sign, for n from 0 to 63
fn shift_right64(a: Int, n: Int) -> Int {
    return if n == 0 then a else (a >> n) & (0x7FFFFFFFFFFFFFFF >> (n - 1));
}
```

## Floats

`F32` is a C `float`, `F64` a C `double`:

```
// level.ok: turn 16-bit samples down with a fade, and give the largest result
const FULL = 32768.0;

fn from_db(db: F32) -> F32 { return if db <= -150.0 then 0.0 else pow(10.0, db * 0.05); }

fn level(samples: Samples, from: F32, to: F32) -> F32 {       // in dB
    let start = from_db(from);
    let step = (from_db(to) - start) / f32(max(len(samples), 1));
    var peak: F32 = 0.0;
    for i in 0..len(samples) {
        let x = f32(samples[i]) / FULL * (start + step * f32(i));
        peak = max(peak, abs(x));
        samples[i] = round_sat(x * FULL, -32768, 32767);
    }
    return peak;
}
```

- They can be parameters, results, `let`, `var`, fields, constants and the elements of [buffers](#buffers).
- **`+ - * /`, a prefix `-` and comparisons need two operands of the same type**: an `F32` with an `F64`, or a
  float with an `Int`, is an error. There is no `%`, and the [bit operators](#bits) are for `Int` only.
- **Every operation has the precision of its type.** An `F32` is not computed as an `F64` and rounded
  later, and `a * b + c` is rounded twice, as written.
- **Float arithmetic never stops a function.** Results are those of IEEE 754, rounded to nearest, ties to
  even: `0.0 / 0.0` is a NaN, `1.0 / 0.0` is infinite, and very small numbers lose precision before
  they become 0. There are two zeros, `0.0 == -0.0`, and `-x` is not `0.0 - x`.
- **A NaN is not equal to anything**, not even to itself, and `<`, `<=`, `>` and `>=` with it are `false`.
  Ask with `is_nan(x)`. Which of the many NaNs an operation gives is not specified.

### Float literals

A float literal has digits on both sides of a point, an exponent, or both: `0.5`, `1e-10`, `2.5e3`. There is
no `.5`, `5.`, `1E3`, `1e+3` or `0.5f`.

**It has no type of its own.** It gets the type of what it is used with:

```
const TENTH = 0.1;

fn types(x: F32, y: F64, ready: Bool) -> F32 {
    let a = TENTH * x;                       // F32, because x is
    let b = y * TENTH + 0.5;                 // both F64
    let c = max(if ready then x else 0.0, 1.0);       // F32
    let d: F32 = sqrt(2.0) * 0.5;            // F32, because of the annotation
    let e = 0.5;                             // nothing decides: F64
    let f = f32(TENTH);                      // F64, and then converted
    return if b < e then a + c else d + f;   // e is an F64 now, like b
}
```

- The operands of an operator, the two values of `if … then … else …`, and the arguments of `min`, `max`,
  `pow` and `copysign` decide for each other, on both sides. If all of them are literals, the place that
  the result is for decides: an annotation, a parameter, a result, a field, or the variable of an
  assignment. If there is none, they are `F64`.
- A comparison gives a `Bool`, which says nothing about its operands: `0.1 + 0.2 == 0.3` compares `F64`.
  The argument of `f32(…)` or `f64(…)` does not get the type of the result.
- An `Int` never becomes a float: write `x * 2.0`, not `x * 2`.
- The digits are rounded once, directly to the type. So `0.1` as an `F32` is C's `0.1f`, and `f32(0.1)` is C's
  `(float)0.1`. A few numbers differ between the two, for example `1.0000000596046448`.
- A literal that is too large for its type is an error, and so is one that would become 0 and is not.

### Between Int, F32 and F64

| Call | Result |
|---|---|
| `f32(x)`, `f64(x)` | the nearest value of an `Int`, or of the other float type. An `F64` that is too large for `F32` becomes infinite |
| `trunc(x)` | the `Int` without the fraction: `trunc(-1.9)` is -1 |
| `round_even(x)` | the nearest `Int`; from the middle, the even one: 2 for `1.5` and for `2.5` |
| `round_sat(x, lo, hi)` | the same, but never below `lo` or above `hi`; `lo` for a NaN |
| `f32_bits(x)` | the 32 bits of an `F32` as a signed `Int`: `f32_bits(-0.0)` is -2147483648 |
| `f32_from_bits(i)` | the `F32` with these bits, for `i` from -2147483648 to 4294967295 |

- `trunc` and `round_even` stop the function with a runtime error if there is no such `Int`: for a NaN, an
  infinite number, and below -2^63 or from 2^63 on.
- **`round_sat` never stops**, and is the one for samples. `lo` and `hi` are constants from -2^51 to 2^51, for
  example `round_sat(x * 8388608.0, -8388608, 8388607)` for 24 bits. A loop with it can be
  vectorized.
- `f32_bits(x) & 0xFFFFFFFF` is the pattern without a sign, and `f32_from_bits` takes both forms. It stops the
  function if `i` has more than 32 bits. A number that is only passed on, stored and converted with these
  two keeps every bit, also a NaN.

```
// f32le.ok: numbers of a file or a message, 4 bytes each, the lowest first
fn get_f32(buf: Bytes, i: Int) -> F32 {
    return f32_from_bits(buf[4 * i] | (buf[4 * i + 1] << 8) | (buf[4 * i + 2] << 16) | (buf[4 * i + 3] << 24));
}

fn put_f32(buf: Bytes, i: Int, x: F32) {
    let bits = f32_bits(x);
    for k in 0..4 { buf[4 * i + k] = (bits >> (8 * k)) & 255; }
}
```

### Functions of floats

| Call | Result |
|---|---|
| `abs(x)` `sqrt(x)` `floor(x)` `ceil(x)` | as in C |
| `round(x)` | the nearest integer, from the middle away from 0, as a float: `round(2.5)` is 3.0 |
| `min(a, b)` `max(a, b)` | `b` if `b < a` (for `max`: if `b > a`), otherwise `a` |
| `sin` `cos` `tan` `tanh` `exp` `exp2` `expm1` `log` `log1p` `log2` `log10` `(x)`, `pow(x, y)` | those of the C library |
| `copysign(x, y)` | `x` with the sign of `y` |
| `is_nan(x)` `is_finite(x)` | `Bool` |

- The arguments are `F32` or `F64`, two of them have the same type, and that is the type of the result.
- **`min` and `max`: put the value that can be a NaN second.** `min(1.0, x)` is 1.0 if `x` is a NaN, and
  `min(x, 1.0)` is a NaN. If both are equal, the first one is the result, also of `0.0` and `-0.0`. C's `fmin` and
  `fmax` are slower and ignore a NaN on both sides.
- To keep a float between two others, write `min(max(lo, x), hi)`; `clamp` is for `Int`.
- **`sin`, `pow` and the others from the C library can give other last bits on another system.** They are the
  same as in a C program on the same system: `F32` calls `sinf`, `F64` calls `sin`. All other results in
  this section are the same everywhere.

### Floats in C

C leaves more open about floats than OkLang does. **Compile the emitted C, and all C that should give the same bits, with
`-ffp-contract=off`,** and without `-ffast-math` and the options in it. Otherwise GCC may compute `a * b + c` with one
rounding. The emitted C stops the compiler with an `#error` for what it can see: a `float` or `double` with
another format or with extra precision (32-bit x86 without `-mfpmath=sse`), and `-ffast-math`,
`-ffinite-math-only`, `-funsafe-math-optimizations`, `-freciprocal-math`, `-fno-signed-zeros` or
`-frounding-math` (Clang: only the first two). It cannot see `-ffp-contract`. (For Clang
the C turns that off itself, but not if the option says `fast`.) The program also has to keep the default rounding mode, and must not set "flush to zero".

Programs that call a function of the table above need `-lm` when they are linked.

**Clang 23.1.5 has an error here, in C as in OkLang:** with `-O1` and more it takes `0.0 / f32(n) * 0.1` for 0.0, also if `n` is 0 and the result is a NaN. Then `is_nan` gives
`false`, and `trunc` does not stop the function. `make toolchain CC=...` says whether a C compiler has it.

### GCC 14 to 16

All releases of GCC from 14.1 to 16.2 have an error (GCC PR tree-optimization/126313) that with `-O2`, `-O3` and sometimes `-Os` can drop a test. In
OkLang terms: after `x[1..len(x)]`, `x[0..1]` or an unused `x[0]`, an index such as `min(1, len(x) - 1)` was read or written in front of
an empty buffer, and the function returned 0 and not 3. It is an error of plain C, so other C can have it too.

- **The emitted C protects itself.** For these versions of GCC it has a `#pragma GCC optimize` with `wrapv` and `wrapv-pointer` behind its own includes, and
  with them GCC does not make this error. They change no result: the C never relies on a signed overflow. Other compilers skip these lines.
- **It also reaches the `static inline` functions of the C headers that the program names with [`include`](#what-c-declares),** in this one file. The block stands before these headers and
  once more behind them. So such a function is protected here, and GCC can inline it into the emitted functions. In other C that includes the same header it is not protected.
- **A header must leave GCC's options as it found them:** put `#pragma GCC push_options` before a change and `pop_options` behind it. If a header ends with `#pragma GCC reset_options`
  or `#pragma GCC optimize ("no-wrapv")`, the second block still protects the emitted functions, but not functions in headers that come after that one, and those may not be inlined.
- **A header that is forced in is not covered.** With `gcc -include file.h`, where `file.h` is the one of `ok header`, the C headers of the program are read before the block, and their guards skip them later.
  Such a build needs both options on the command line.
- **Build the emitted `.c` as a file of its own** and do not `#include` it in other C: then the options reach no other C file, in particular
  no host function that is defined in one. For the same reason the header of `ok header` does not have them. Define host functions in a `.c` file, and not `static inline` in a header that the program includes: GCC then warns that
  the options of the two declarations are not the same. An [`extern fn`](#functions-of-c) can be `static inline`, since the emitted C does not declare it again.
- **All other C needs `-fwrapv -fwrapv-pointer`** with these versions: host functions, the C that calls OkLang, and C that an `ok` without this block has emitted.
  GCC's manual calls such a pragma a means for debugging. So give both to the emitted C as well, where you control the build:

```
gcc -std=c11 -O3 -ffp-contract=off -fwrapv -fwrapv-pointer -DOK_NO_MAIN -c file.c
```

- `make toolchain CC=...` says whether a C compiler has the error and whether the emitted C is right with it. `python3 tests/v8/toolchain.py --scan -O2 -- FILE.c...` names functions of
  other C, built without the two options, that need a look.
- `-DOK_NO_GCC_WRAPV` switches the block off. It is there to show the error and for sanitizers, and is no way to build a program.
- **GCC's UBSan does not report a signed overflow where these options are on**, so not in the emitted C either. To look for one, use Clang, or GCC with `-O1` or `-O0`, `-DOK_NO_GCC_WRAPV` and neither
  option: the error needs `-O2`.

## Files

| Call                                 | Result                                         |
|--------------------------------------|------------------------------------------------|
| `read_at(file, buf, offset, count)`  | bytes read into `buf` from `buf[0]`; -1 on an error |
| `write_at(file, buf, offset, count)` | bytes written from `buf[0]`; -1 on an error    |
| `sync(file)`                         | 0 when the data is on storage; -1 on an error  |

- `buf` is a `Bytes`, a `mut U8[]`, a part of one or an array of `U8`. `write_at` does not take a read-only `U8[]` either. `offset` is a byte position in the file.
- `offset < 0`, `count < 0` or `count > len(buf)` stops the function with a
  runtime error before the file is touched.
- Each call makes one system call and repeats it only if a signal interrupted
  it. **The result can be smaller than `count`**: at the end of the file a read
  returns what is left, then 0. Compare the result with `count`.
- The cause of a -1 is not available.
- A result cannot be lost by accident, so `sync(file);` is an error: write
  `let status = sync(file);` or `if sync(file) != 0 { ... }`, or `drop sync(file);` if it does not matter.
- There are no paths. These functions reach only the files that were passed in.

## Expressions

A conditional expression has the form `if CONDITION then VALUE else VALUE`.
The condition and both branches are expressions, and both branches are required.
For example, with a `Bool` named `enabled`:

```
let value = if enabled then 10 else 0;
```

The checker requires a `Bool` condition and checks both branches, which must
have the same type (`Int`, `F32`, `F64`, `Bool`, `Text`, or one record). That type is the result type.
At runtime the condition is evaluated first, then only the selected branch:
`then` for `true`, `else` for `false`. The unselected branch is not evaluated
and cannot cause a runtime error.

Conditional expressions have the lowest precedence, below `or`. Parenthesize
one when using it as an operand in a larger expression, for example
`2 * (if enabled then 10 else 0)`. Without parentheses the `else` value extends
as far as it can: `if c then 1 else 2 + 3` means `if c then 1 else (2 + 3)`, and
`if a then 1 else if b then 2 else 3` is a chain.

Operators from lowest to highest precedence:

| Operators              | Operands        | Result | Notes                                 |
|------------------------|-----------------|--------|---------------------------------------|
| `if … then … else …`   | Bool, T, T      | T      | only the selected branch is evaluated |
| `or`                   | Bool, Bool      | Bool   | short-circuit                         |
| `and`                  | Bool, Bool      | Bool   | short-circuit                         |
| `not`                  | Bool            | Bool   | prefix; `not a == b` is `not (a == b)`|
| `==` `!=`              | same type: Int, F32, F64, Bool or Text | Bool | Text is compared by content |
| `<` `<=` `>` `>=`      | T, T            | Bool   | T is Int, F32 or F64                  |
| `&` `\|` `^` `<<` `>>`  | Int, Int        | Int    | left to right; mixed only with parentheses, see [Bits](#bits) |
| `+` `-`                | T, T            | T      | T is Int, F32 or F64; left to right   |
| `*` `/` `%`            | T, T            | T      | `%` only for Int; left to right       |
| `-` `~` (prefix)       | T               | T      | `~` only for Int                      |
| `( expr )`, literal, name, `name.field`, `buf[i]`, call | | |                          |

- Comparisons do not chain: write `a < b and b < c`, not `a < b < c`.
- `/` of two `Int` truncates toward zero and `%` takes the sign of the left side:
  `-7 / 2 == -3`, `-7 % 2 == -1`.
- Int arithmetic is checked. Overflow, and `/` or `%` by zero, stop the function
  with a runtime error. They never wrap around. [Float](#floats) arithmetic never stops it.
- Operands are evaluated left to right. The right side of `and` / `or` is
  skipped when the left side decides the result, so
  `b != 0 and a / b > 2` is safe, and so is `i < len(buf) and buf[i] == 0` when
  `i` is not negative.
- Use parentheses when `not` appears on the right of a comparison:
  `a == (not b)`.

## Rules the checker enforces

1. **Every path must end in `return`** with a value of the declared type, unless the function has
   no result.
   A statement after a `return`, `break` or `continue`, or after an `if`/`else` whose branches all
   end in one of them, is an "unreachable" error. A `for` or `while` may run zero times, so a
   `return` inside it is not enough.
2. Only a `var` can be assigned. A name cannot be defined twice while it is
   visible (no shadowing of parameters, loop indexes, constants or outer names).
3. A name defined inside `{ }` is visible only until the closing `}`.
4. A `let` or a `var` takes its type from its value, `F64` for float literals; a `var` cannot hold a record. An
   optional annotation (`let n: Int = x + 1;`) must match. A call has the return
   type of the function, and its arguments must have the types of the parameters.
5. An `if` condition must be `Bool` (`if n { ... }` with an Int is an error;
   write `if n != 0 { ... }`).
6. Only `let`, `var`, assignments, `if`, `for`, `while`, `break`, `continue`, `return`, calls of
   functions without a result and `drop` are statements.
7. Only a function with a `Host` parameter can contain a `while` or call a host
   function.

The block-form `if` statement is unchanged: it does not use `then`, and
`else` is still optional. For example:

```
fn grade(score: Int) -> Text {
    if score >= 90 { return "A"; }
    if score >= 75 { return "B"; }
    return "C";
}
```

## Not in the language

`&&`, `||`, `!` (use `and`, `or`, `not`); `+=`; `break` out of two loops; `while` without a
`Host`; a `var` with a record or a handle; `Bool` constants and computed float constants; changing, comparing or nesting records, field defaults,
updating a copy in one step, methods; built-in functions besides those of
[Int](#int-functions), [floats](#floats), [files](#files) and [buffers](#buffers); `clamp` and `%` for floats; buffers of `Bool`, `Text` or records,
arrays with more than one dimension or an initial value; keeping or returning a buffer or a slice, or setting a buffer field; keeping, returning, comparing or making a handle, and buffers or arrays of them; C functions with `...`, with a struct as a value or with a pointer to a function; recursion, calls
of a function defined further down, function values; paths, renaming or private names in
modules; `?:`; unsigned or narrow integers outside of buffers; allocation; opening or closing files; Text concatenation
or ordering (`<`), and a Text made of bytes; numbers in a Text; single quotes; `/* */`; brace-free bodies in
`if` statements (except `else if`).

## Compile errors

`./ok check FILE`, `./ok emit FILE` and `./ok header FILE` report the first problem on stderr as

```
FILE:LINE:COLUMN: error: message
```

(1-based; columns count bytes) and exit with status 1. `FILE` is the one with the problem,
which can be a module. A bad command line
exits with 2. On success `check` prints the signature of the last function of the given
file, for example `fn parking_fee(minutes: Int, vehicle: Text, member: Bool) -> Int`, and
`emit` prints the C program and `header` its C header; all exit with 0. `emit` and
`header` print nothing on stdout unless the whole program is valid.

## Running the compiled program

If the parameters of the last function are all `Int`, `Bool` or `Text`, the file
becomes a command-line program that runs that function. If it has a buffer, state, handle,
`File`, `Host`, `F32`, `F64` or record parameter, or returns a float, a record or nothing, there is no `main`; call
it from C as described under [Embedding](#embedding-optional). The same goes for every
program that declares a host function or an `extern fn`.

The program takes exactly one command-line argument per parameter, in order:

| Parameter | Accepted argument                                              |
|-----------|----------------------------------------------------------------|
| `Int`     | optional `-`, then decimal digits, within the Int range        |
| `Bool`    | exactly `true` or `false`                                      |
| `Text`    | anything, used as is (may be empty: `""`)                      |

It prints the result on one line: an Int in decimal, a Bool as `true` or
`false`, a Text as is.

| Exit status | Meaning                                                    |
|-------------|------------------------------------------------------------|
| 0           | result printed on stdout                                   |
| 2           | wrong number of arguments or an invalid argument           |
| 3           | runtime error: Int overflow, `/` or `%` by zero, a `step` that is not positive, `clamp` with `lo > hi`, a shift count that is not 0 to 63, a float without an `Int` value, `f32_from_bits` of more than 32 bits, or an index, slice or value that is wrong for an array, a state or a table |

On 2 and 3 a message goes to stderr and nothing is printed on stdout.

## Limits

Source at most 1 MiB; ASCII only outside Text literals and comments; at most 256
functions in a file and 32 parameters in a function; at most 256 records, states and handles, records with 64 fields and states with 256; at most
64 files, 1024 functions and 1024 records, states and handles in a program (host functions and functions of C count as functions); at most 256 C headers in a program; at most 1024 constants in a file and 4096 in a program, tables with at most 4096 elements among them; at most 64 KiB of arrays and states that a function declares; a state of at most 2147483647 bytes, not counting what is behind its buffer fields, arrays in it with 3 dimensions, and paths with 16 steps; at most 1024 names visible at once; nesting of blocks and
expressions at most 100 deep (each `else if` or nested conditional expression
adds a level), and at most 100 chained operators in one expression. Loops, `[ ]`
and calls count as nesting. File offsets and buffer lengths are 64-bit; Linux
transfers at most about 2 GiB in one call and returns the smaller count.

## Language versions

`check`, `emit` and `header` use v0.8. It is in development: what exists of it is described here. Every v0.2 to v0.7
program is a valid v0.8 program with the same results and runtime errors, and gives
the same C text as with v0.7, also if it uses the new words as names. So far, v0.8 added the
bit operators, hexadecimal literals, `wrap_add`, `wrap_mul`, `break`, `continue`, functions without a
result, calls as statements, `drop`, `var` with a `Bool` or a `Text`, constants, `F32` and `F64` with their literals and
functions, `max` and `abs`, buffers of all types, read-only ones, slices, arrays, tables of constants, `copy`, `fill`, `bytes`, `text_len` and `text_is`, states, `clear`, buffer fields, `is_null`, `ref`, `include`, `extern const`, `extern state`, `state … as`, `Size`, `Char`, `Void`, `extern fn`, `extern handle` and `nullable`; v0.7 added `use`,
`host fn`, `Host` and `while`; v0.6 added records and `ok header`; v0.5 added
several functions in a file and calls between them; v0.4 added `step`, `add_fits`, `min` and `clamp`; v0.3 added `var`,
assignment, `for`, `Bytes`, `Samples`, `File` and the other built-in functions.
`check-v1` and `emit-v1` apply the v0.1 rules: nothing from later versions, no
conditional expressions, one function, and `then` is an ordinary name. A v0.1
program that does not use `then` as a name is also valid in all later versions.

## Embedding (optional)

The emitted C contains the functions separately from the command-line wrapper.
Compile with `-DOK_NO_MAIN` to leave out `main`, and include the header that
`ok header` prints:

```
./ok header parking.ok > parking.h
./ok emit parking.ok > parking.c
cc -std=c11 -DOK_NO_MAIN -include parking.h -c parking.c
```

```c
#include "parking.h"
/* It declares, for the function above:
 * int ok_fn_parking_fee(int64_t minutes, const char *vehicle, bool member, int64_t *ok_out); */
```

`-include` is optional: it makes the C compiler stop if the header is not up to
date with the C file. What GCC 14 to 16 need for the C around it is under [GCC 14 to 16](#gcc-14-to-16). A file that uses `read_at`, `write_at` or `sync` then also needs
`-D_GNU_SOURCE` (or `-D_POSIX_C_SOURCE=200809L`) with `-std=c11`.

Every function of the file has this interface and can be called from C, not only
the last one. The same goes for the functions of [modules](#modules). Their names must
therefore be unique among all C files that are linked into one program: two that both
define `level` do not link.

| OkLang parameter | C parameters, in the same position                      |
|------------------|---------------------------------------------------------|
| `Int`            | `int64_t`                                               |
| `Bool`           | `bool`                                                  |
| `F32`, `F64`     | `float`, `double`                                       |
| `Text`           | `const char *`, NUL-terminated                          |
| `mut F32[]`      | `float *`, then `int64_t` length in elements            |
| `F32[]`          | `const float *`, then `int64_t` length in elements      |
| `Bytes`, `Samples` | `uint8_t *` or `int16_t *`, then `int64_t` length in elements |
| `File`           | `int`, an open file descriptor                          |
| `Host`           | `ok_host *`, not `NULL`                                 |
| a record `R`     | `const ok_rec_R *`, not `NULL`; it is only read         |
| a state `S`, `mut S` | `const ok_st_S *`, `ok_st_S *`, not `NULL`          |
| `S[]`, `mut S[]` | the same pointers, then `int64_t` length in states      |
| a view `V`, `mut V` | `const struct V *`, `struct V *`, not `NULL`; the same for `state V2 as V` |
| `Size[]`, `Char[]` | `const size_t *`, `const char *`, then `int64_t` length in elements |
| `Void[]`, `mut Void[]` | `const void *`, `void *`, then `int64_t` length in bytes |
| a [handle](#handles) `h`, `nullable h` | `h *`, or `const h *` with `extern handle const`. `NULL` for one that is not `nullable` is status 8, before anything else happens |

`U8` is `uint8_t`, `I32` is `int32_t`, and so on; `F64` is `double`. The last parameter, `ok_out`, points to the result: `int64_t`, `bool`, `float`, `double`,
`const char *` or `ok_rec_R`. A function without a result does not have it, but returns a status like
every other: `int ok_fn_raise(uint8_t *peaks, int64_t peaks_len, int64_t lane, int64_t value);`.
[Constants](#constants) are not in the header, but for the check of an `extern const`. For example, the `stamp` function above is

```c
int ok_fn_stamp(int file, uint8_t *record, int64_t record_len, int64_t offset, int64_t *ok_out);
```

A record is a struct with the fields in the order of the declaration, named
`f_FIELD`. `Int` is `int64_t`, `Bool` is `bool`, `F32` is `float` and `F64` is `double`:

```c
typedef struct {
    int64_t f_rating;
    bool f_pick;
} ok_rec_Edit; /* record Edit { rating: Int, pick: Bool } */

int ok_fn_apply(const ok_rec_Edit *old, const ok_rec_Change *change, ok_rec_Edit *ok_out);
```

```c
ok_rec_Edit photo = { .f_rating = 3, .f_pick = false };
const ok_rec_Change change = { .f_rating = 5, .f_clear = false };
if (ok_fn_apply(&photo, &change, &photo) != 0) return -1; /* photo is unchanged on an error */
```

- The function copies its record parameters before anything else, so `ok_out` can
  point to one of them.
- One C file can include the headers of several `.ok` files. Two files can declare
  the same record, with the same fields in the same order; it is then one C type. If
  the fields differ, the C compiler stops with an error.
- The header defines no names for the status codes.

A [state](#states) is a struct, too, with the fields in the order of the declaration and the layout that C gives it. Fields that are `U8` to `F64` have the C types of
elements, and arrays the same sizes in the same order:

```c
typedef struct ok_st_Track {
    bool f_on;
    uint8_t f_channels;
    ok_st_Ramp f_gain;
    ok_st_Ramp f_send[8][2];
    float f_out[256];
} ok_st_Track; /* state Track { on: Bool, channels: U8, gain: Ramp, send: Ramp[8][2], out: F32[256] } */

int ok_fn_mix(ok_st_Mixer *m, int64_t n);
```

- The header and the C check the size of each state and the place of each field when they are compiled. A C compiler that is told to lay out structs in
  another way, for example with `-fpack-struct`, stops with an error.
- A [buffer field](#buffer-fields) is a pointer: `out: mut F32[2][] len frames` is `float *f_out[2];`, and `in: F32[] len frames` is `const float *f_in;`. The length
  is the field that it names, in elements, or is only known to OkLang if it is a constant.
- The C program allocates a state, and sets it to 0 or to something else before the first call. A `Bool` in it must be 0 or 1. What has to stay
  as it is while the function runs is in [What C owes a running call](#what-c-owes-a-running-call).
- The bytes between the fields have no meaning: `clear` leaves them alone, and a copy may change them. So compare states field by field.
- Two files can declare the same state, as they can the same record, and the same view of a struct.
- [`state NAME as TAG`](#what-c-declares) is `struct TAG`, with the names of the fields as they are. In the header, the `#include` lines of the program come before everything else.

For each [host function](#host-functions), the header declares the C function that the
program has to define. The parameters follow the table above, and `ok_out` points to an
`int64_t`, a `bool`, a `float`, a `double` or a record; without a result there is no `ok_out`:

```c
/* host fn sync_next(ctx: Host, after: Int) -> Job */
int ok_host_sync_next(ok_host *ok_v_ctx, int64_t ok_v_after, ok_rec_Job *ok_out);
```

`struct ok_host` is declared, but never defined: do not define it either. A `Host` is a
pointer to a struct of the program, converted at the call and back in the host function:

```c
#include "op_sync.h"

struct sync_context { struct queue *queue; struct link *link; };

int ok_host_sync_next(ok_host *ctx, int64_t after, ok_rec_Job *ok_out) {
    struct sync_context *c = (struct sync_context *)(void *)ctx;
    return queue_next(c->queue, after, ok_out);
}

int sync_start(struct queue *queue, struct link *link, int64_t *sent) {
    static uint8_t buffer[65536];
    struct sync_context context = { queue, link };
    return ok_fn_sync_run((ok_host *)(void *)&context, buffer, sizeof buffer, sent);
}
```

- **Return 0 and store the result, or return anything else.** Every other status gives 8
  in the calling OkLang function and in its callers; what is in `*ok_out` is then
  ignored. Use this for what the OkLang code cannot handle, and a result for the rest.
- What a host function gets belongs to the caller. It must not keep a pointer after it
  returns, neither the buffers, texts and records nor the `Host`. Records are only read.
- Host functions that are called with the same `Host` must agree on the struct behind
  it: a cast to another one is not detected.
- A host function can call `ok_fn_` functions, for example the one registered for a tag,
  with a context of its own. The compiler does not see this, so the C program has to limit
  how deep such calls go.
- Emitted code has no global variables. Two threads can run the same function if their
  contexts and buffers allow it.
- Include the header in the C file that defines the host functions: the C compiler then
  reports a definition with other types.

Every function returns a status. Only 0 stores a result; any other status leaves
`*ok_out` untouched.

| Status | Meaning                                                               |
|--------|-----------------------------------------------------------------------|
| 0      | done, result in `*ok_out`                                             |
| 1      | Int overflow                                                          |
| 2      | `/` or `%` by zero                                                    |
| 3      | index or slice of a buffer or an array in a state out of range, a `copy` between different lengths, no 0 for `text_len` or `text_is`, or a buffer that is too short for a [function of C](#functions-of-c) or has another length than the other one with the same `len` |
| 4      | stored value does not fit the element or the field, a [`Size`](#size-char-and-void) is no `Int`, a number or a length does not fit the parameter of a [function of C](#functions-of-c), or the argument of `f32_from_bits` has more than 32 bits |
| 5      | bad `offset` or `count` in `read_at` or `write_at`                    |
| 6      | `step` is not positive                                                |
| 7      | `clamp` with `lo > hi`                                                |
| 8      | a host function returned a status other than 0, or there is a `NULL` where a [handle](#handles) or a `Text` of a function of C must not be one |
| 9      | `trunc` or `round_even` of a float that has no `Int` value            |
| 10     | a shift count is not 0 to 63                                          |

- A runtime error does not undo anything: elements and file data written before
  it stay written.
- The caller opens and closes files, and passes the true length of each buffer:
  the checks trust it. An empty buffer may be `NULL` with length 0. The memory stays there [until the call has returned](#what-c-owes-a-running-call).
- `Bytes` and `Samples` are always passed as writable pointers, even
  if the function only reads them. A `T[]` has a pointer to `const`.
- Buffers with the same type of elements can overlap, or be the same: the function reads and writes them in the order of the
  program, also if one of them is behind a buffer field. **Memory must not be passed as elements of two different types**, for example as `F32[]` and as `I32[]`; that is undefined in C, but for `U8`, `I8`, `Char` and `Void`.
  A `Text` and the constant tables never change, so nothing that is passed as writable can be part of them.
- Every rule above is always checked; there is no option to turn that off. Where
  the compiler can prove that a check cannot fail, the C does not repeat it. A
  loop over buffers can appear twice in the C: before the loop, a test compares
  the range of its indexes with the buffer lengths. If all of them are valid, a
  copy without those index checks runs, which a C compiler can vectorize at
  `-O3`. If not, the copy with every check runs, so an error comes at the same
  element, with the same status and after the same writes.
- The loops that gain from this have indexes made of loop indexes, parameters,
  lengths and `let` values, with `+ - * / %`, `min`, `max`, `clamp` and `abs`, or end in a mask: `buf[(i * 7) & 63]` is always 0 to 63. An index that
  depends on a buffer element, a shift of such a number, a float, `wrap_add`, `wrap_mul` or on a
  `var` that the loop assigns, or on the result of a call of another function, may stay
  checked on every pass. So does everything in a loop that calls a host function itself;
  put the work on elements into an inner loop or a function of its own.
- **`f32(...)` and `f64(...)` of an `Int` that changes in the loop** are fast if the value fits in 32 bits, because a CPU can convert many numbers of 32 bits at once.
  The test before the loop asks that too, and if it does not fit, the copy with every check runs. Of a sum such as
  `f32(k + i)`, also the operands should fit; else the sum is computed in 64 bits, which is a little slower. Put what
  stays the same first: `f32(now - start + i)`, and not `f32(now + i - start)`, if `now` and `start` are large. Write the sum in the call, not in a `let` before it.
- **Bytes that make a number** are fast with `|` and `<<`: `let at = i * step; let u = buf[at] | (buf[at + 1] << 8);`, and
  then `f32((u ^ 0x8000) - 0x8000)` for a signed one. C compilers make one load of that. They do not with `+` and `*`. The other way round it is
  `buf[at] = v & 255; buf[at + 1] = (v >> 8) & 255;`. Index neighbours with the same expression and a number, as here.
- **A short loop inside a longer one** has its test in each pass of the longer one. Most of that is computed once, before the
  longer one, if the ends of the short loop are parameters, lengths or names from outside that do not change, and if its indexes are such
  numbers plus at most one name that does change: `x[start + i]`. So put what changes into one `let`.
- The test before a loop is about all passes, also those after a `break`. So a loop whose end is
  too large, and which always ends early, runs in the copy with every check.
- Nothing is assumed about a called function: the call always happens, its status
  is tested, and its result can be any `Int`, so storing it in a buffer is always
  checked. Only [faster C](#faster-c-optional) uses the range of a result, and never that of a host function. The C compiler can inline small functions; `-O3` does so more often
  than `-O2`, which matters for a call per element.
- A Text result points either at a constant or at one of the Text arguments; it
  is never allocated.
- File functions need a POSIX system with a 64-bit `off_t`. With glibc they link
  to `pread64`, `pwrite64` and `fsync`.

### What C owes a running call

OkLang cannot free, move or resize memory, so only the C program can take away what a function is using. One rule keeps every buffer valid:

> **What C hands to a call stays put until that call returns.**

1. **What is handed over** is everything that the call can reach: states, the states and arrays in them, the memory behind their buffer fields, the pointers and lengths
   in those fields, buffers and texts, what a [handle](#handles) points to, and a handle that a function of C gives to the running call.
2. **It stays put** until the function that C called has returned: no C code frees, moves, shrinks or unmaps any of it, sets one of the pointers, or changes a length. It does not
   matter how that code got there: as a host function or an [`extern fn`](#functions-of-c) with the state as an argument, with the `Host` or a handle, with a pointer that it has kept, in another thread, or in a second call of an OkLang function.
   This holds after a runtime error too, until the outermost call is back.
3. **A call inside a call** (a host function or an `extern fn` that calls OkLang) has the same promise for what it gets. When it returns, that ends for what only it
   had. What the outer call has stays put all the time, also if both have it.
4. **Contents can change.** A C function can write to elements and fields that it gets as `mut`, and the caller sees that in the order of the program. What it writes
   has to be valid, also if it fails: a `Bool` is 0 or 1, and behind each buffer there are as many elements as its length says, each at an address that is right for its type.
5. **C keeps no pointer** from the arguments of a host function or an `extern fn` after that has returned.
6. **While a call runs, no other thread writes** what the call can reach, or reads what the call can write. Numbers that threads share are atomics, and belong behind host functions.
7. **No writable alias of a pointer or a length:** a buffer or a `mut` state must not contain a buffer field or the length of one, of another state that is passed; nor a
   `Text`, a table of constants, or `ok_out`. All other data can be the same memory, or overlap, if it has the same type.
8. Memory that OkLang has no view of is the business of C alone. A C function can grow a buffer of its own that no state and no argument shows, for example
   the text behind the handle of a writer.

**The compiler checks nothing of this**, as it trusts the length of a buffer. These programs are all valid, and it is up to C that nothing moves:

```
// owed.ok: what the C program must not break
state Store { mem: mut F32[] len size, size: I64 }
state List { items: Store[8] }

host fn more(ctx: Host, s: mut Store);

fn work(ctx: Host, part: mut F32[], s: mut Store) {
    more(ctx, s);
    part[0] = 1.0;                              // if more() moved the memory of s, and part is in it: a store to memory that is free
}

fn outer(ctx: Host, a: mut Store, b: mut Store, n: Int) {
    work(ctx, a.mem[0..n], b);                  // a and b can be the same
}

fn item(ctx: Host, a: mut List, b: mut Store, i: Int) {
    work(ctx, a.items[i].mem, b);               // b can be one of the items, or have the same memory
}
```

- `more` must not move the memory here, whoever calls it, and it does not help to compare `a` with `b`: two states can share memory. **So buffers grow between
  calls.** Work that needs more memory in the middle becomes two calls.
- **What helps to keep the rule:** give the C functions that free, move or resize such memory a name by which they are found, and never make one a host function. In a
  debug build, count the running calls of an object in the C function around each call, and let whoever moves its memory require that this is 0; `tests/v8/fields.c` does it.
- **If C breaks it,** less happens with a buffer field than with an argument. The pointer and the length of a field are read again for each element and
  each argument, so after a host function a shorter length or a `NULL` is seen, and the index is tested with that. A buffer that a function
  got as an argument keeps its pointer and its length until it returns, and only a tool such as AddressSanitizer sees that the memory is gone.

## Faster C (optional)

`ok` is one C file, `src/ok.c`. Built with `-DOKLANG_OPTIMIZE`, it emits faster C:

```
cc -std=c11 -O2 -DOKLANG_OPTIMIZE -o ok-opt src/ok.c
```

`make ok-opt` does the same. `make` alone builds the default `ok`, whose C does not change.

The language, the messages, the headers and the C interface stay the same. So do all
results, statuses and writes, including those before a runtime error. Only the C text
differs, in two ways:

- **Checked `+`, `-` and `*` use the builtin functions of gcc and clang**
  (`__builtin_add_overflow` and so on). The portable check of `*` needs a division
  if neither side is a constant, and that can cost more than the rest of a pixel loop.
  The emitted C still has the portable checks, for other C compilers and 32-bit
  machines. `-DOK_NO_BUILTINS` selects them when that C is compiled. Both forms
  check everything.
- **The range of an `Int` result is known to the callers.** It covers every `return` of
  the function: that of `level` [above](#several-functions) is 0 to 255, because of its
  `clamp`. Checks that this proves unnecessary are left out, for example when the
  result is stored in a `Bytes` buffer, and sums of such results are computed in 32
  bits. The call itself always happens, and its status is always tested.

To gain from the second one, end a helper function with `clamp`, `round_sat`, `%` by a constant,
a constant or an element of a buffer. A result that is a parameter or a `var` can be
any `Int`.

Loops that multiply two values without a known range gain most. Code that mostly
compares, copies or multiplies by constants gains little, and can become a little slower.
