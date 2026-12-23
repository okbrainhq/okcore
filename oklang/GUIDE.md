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
file   := { use } { fn | record | const | host }  at least one fn or host
use    := "use" NAME ";"
const  := "const" NAME "=" ( TEXT | expr ) ";"     see Constants
host   := "host" "fn" NAME "(" NAME ":" "Host" { "," NAME ":" PTYPE } ")" [ "->" TYPE ] ";"
record := "record" NAME "{" NAME ":" FTYPE { "," NAME ":" FTYPE } "}"
FTYPE  := "Int" | "Bool"
fn     := "fn" NAME "(" [ NAME ":" PTYPE { "," NAME ":" PTYPE } ] ")" [ "->" TYPE ] block
TYPE   := "Int" | "Text" | "Bool" | NAME          the name of a record
PTYPE  := TYPE | "Bytes" | "Samples" | "File" | "Host"
block  := "{" { stmt } "}"
stmt   := "let" NAME [ ":" TYPE ] "=" expr ";"
        | "var" NAME [ ":" ( "Int" | "Bool" | "Text" ) ] "=" expr ";"
        | NAME "=" expr ";"
        | NAME "[" expr "]" "=" expr ";"
        | "if" expr block [ "else" ( block | if-stmt ) ]
        | "for" NAME "in" expr ".." expr [ "step" expr ] block
        | "while" expr block                      only with a Host parameter
        | ( "break" | "continue" ) ";"            only in a loop
        | NAME "(" [ expr { "," expr } ] ")" ";"  a function without a result
        | "drop" NAME "(" [ expr { "," expr } ] ")" ";"   one with a result
        | "return" [ expr ] ";"                   no value in a function without a result
expr   := "if" expr "then" expr "else" expr
        | operators, literals, names, NAME "[" expr "]", "(" expr ")" and calls
          NAME "(" [ expr { "," expr } ] ")"; see Expressions
        | NAME "." NAME
        | NAME "{" NAME ":" expr { "," NAME ":" expr } "}"
```

- `let`, `var`, assignments, calls, `return`, `break`, `continue`, `use`, `const` and `host fn` end with `;`. Blocks always
  use `{ }`. No `;` after the `}` of a block, a function or a record declaration.
- `// ...` comments run to the end of the line. There are no block comments.
- Names: letters, digits, `_`; not starting with a digit; at most 63
  characters; case-sensitive.
- Reserved words (not usable as names):
  `fn let if then else return true false and or not Int Text Bool`
- `var for while in step break continue drop record const use host Bytes Samples File Host` and
  the built-in function names are not reserved. `let len = len(buf);` is valid: in an expression, a name followed by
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
  is converted. For a `Bytes`, `Samples` or `File` parameter the argument is the
  name of a parameter of the calling function with the same type.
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
  `add_fits`, `min` or `clamp`. A function with the name of a newer one, `wrap_add` or `wrap_mul`,
  is used instead of it wherever it is visible. There is no overloading.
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

- A constant is declared outside the functions, **above** everything that uses it. It is an `Int`
  or a `Text`, and has no type annotation.
- An `Int` constant is made of `Int` literals, other constants, parentheses, the operators
  `+ - * / % & | ^ << >> ~`, `wrap_add` and `wrap_mul`. There are no other calls, comparisons or
  `if` in it. A `Text` constant is one literal.
- **What would be a runtime error is a compile error in a constant**, for example an overflow. The
  same expression in a function still stops the function when it runs.
- A use of a constant is exactly the same as a literal with its value.
- Its name must differ from the other constants, records, parameters and variables that are visible.
  It can be that of a function or a field.
- [Modules](#modules) share constants like functions: a file sees those of the modules that it names
  itself. Two modules can have different constants with one name, but one file cannot use both modules.

## Modules

`use NAME;` makes the functions, records and [constants](#constants) of the file `NAME.ok`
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
- **Names of functions and records are unique in the whole program**, visible or not:
  they become names in C. There are no prefixes and no renaming.
- Each module is loaded once, also if several files use it, and before the files that
  use it. Two modules cannot use each other, directly or in a longer circle.
- Give `ok` the file at the top, not each module. `ok emit` writes one C file with the
  functions of all modules in it, and `ok header` declares them all. Both depend on
  every file of the program.
- So a module **with functions** can be part of only one of the C files that are linked
  into a program; otherwise these functions are defined twice. A module with only
  records, constants and [host functions](#host-functions) can be part of any number.

## Records

A record is a value with named `Int` and `Bool` fields. Use it to pass values that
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
  has 1 to 64 fields. A field is `Int` or `Bool`; there are no `Text`, buffer or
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
  a `Bool` or a record, not a `Text`, or there is none: `host fn log(ctx: Host, code: Int);`.
- **A `Host` is only passed on.** It is a parameter of a function, never a variable, a
  field or a result. It cannot be compared, or made from an `Int`. A normal function can
  have a `Host` parameter in any place, and calls host functions only if it has one.
- A call is like any other: arguments from left to right, once each, and the call happens
  exactly when the expression is evaluated, even if its result is not used. A buffer can
  have other elements afterwards.
- **An ordinary failure is a result**, for example -1 or a record with a `Bool`. The C
  function can also fail as a whole: that is a runtime error (status 8), and stops all
  calling functions.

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
| `Bool` | truth values                   | `true`, `false`             |
| `Text` | byte strings                   | `"go"`, `""`, `"a \"b\""`   |

- `Int` range: `-9223372036854775808` to `9223372036854775807`.
- `0x` starts a hexadecimal literal, with digits in upper or lower case. The largest one is
  `0x7FFFFFFFFFFFFFFF`, the largest `Int`.
- `Text` literals are on one line, in double quotes, at most 1024 bytes. The
  only escapes are `\"`, `\\`, `\n`, `\t`.
- There are no conversions between types, implicit or explicit.
- The name of a [record](#records) is a type too. Its literals look like
  `Edit { rating: 3, pick: true }`.

Four more types are **borrowed**: only a parameter can have them, and the
caller keeps owning what is behind them.

| Type      | What the caller passes                     | Use                                   |
|-----------|--------------------------------------------|---------------------------------------|
| `Bytes`   | buffer of unsigned 8-bit elements          | `buf[i]`, `buf[i] = v;`, `len(buf)`, file calls |
| `Samples` | buffer of signed 16-bit elements           | `buf[i]`, `buf[i] = v;`, `len(buf)`   |
| `File`    | open file                                  | `read_at`, `write_at`, `sync`         |
| `Host`    | its own state                              | calls of [host functions](#host-functions), `while` |

A borrowed name cannot be returned, copied with `let`, compared or assigned. It
can be passed to another function.

## Variables and loops

- `let x = expr;` never changes. `var x = expr;` holds an `Int`, a `Bool` or a `Text` that
  `x = expr;` can replace by another one of the same type. Parameters and loop indexes cannot be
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

- `len(buf)` is the number of elements (not bytes, for `Samples`).
- `buf[i]` is an `Int`: 0 to 255 for `Bytes`, -32768 to 32767 for `Samples`.
- `buf[i] = value;` stores an `Int`. It is never truncated or clamped.
- An index below 0 or not below `len(buf)`, or a value outside the element's
  range, stops the function with a runtime error. The index is computed first,
  then the value; then the index is checked, then the value's range.

## Int functions

| Call               | Result                                                            |
|--------------------|-------------------------------------------------------------------|
| `add_fits(x, y)`   | `Bool`: `true` if `x + y` fits in `Int`; never a runtime error    |
| `min(a, b)`        | the smaller one                                                   |
| `clamp(x, lo, hi)` | `lo` if `x < lo`, `hi` if `x > hi`, otherwise `x`                 |
| `wrap_add(a, b)`   | the lowest 64 bits of `a + b`: wraps around, never a runtime error |
| `wrap_mul(a, b)`   | the lowest 64 bits of `a * b`, in the same way                    |

- All arguments are `Int`, and all are evaluated, from left to right.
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

## Files

| Call                                 | Result                                         |
|--------------------------------------|------------------------------------------------|
| `read_at(file, buf, offset, count)`  | bytes read into `buf` from `buf[0]`; -1 on an error |
| `write_at(file, buf, offset, count)` | bytes written from `buf[0]`; -1 on an error    |
| `sync(file)`                         | 0 when the data is on storage; -1 on an error  |

- `buf` is a `Bytes` parameter. `offset` is a byte position in the file.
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
have the same type (`Int`, `Bool`, `Text`, or one record). That type is the result type.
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
| `==` `!=`              | same type: Int, Bool or Text | Bool | Text is compared by content |
| `<` `<=` `>` `>=`      | Int, Int        | Bool   |                                       |
| `&` `\|` `^` `<<` `>>`  | Int, Int        | Int    | left to right; mixed only with parentheses, see [Bits](#bits) |
| `+` `-`                | Int, Int        | Int    | left to right                         |
| `*` `/` `%`            | Int, Int        | Int    | left to right                         |
| `-` `~` (prefix)       | Int             | Int    |                                       |
| `( expr )`, literal, name, `name.field`, `buf[i]`, call | | |                          |

- Comparisons do not chain: write `a < b and b < c`, not `a < b < c`.
- `/` truncates toward zero and `%` takes the sign of the left side:
  `-7 / 2 == -3`, `-7 % 2 == -1`.
- Int arithmetic is checked. Overflow, and `/` or `%` by zero, stop the function
  with a runtime error. They never wrap around.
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
4. A `let` or a `var` takes its type from its value; a `var` cannot hold a record. An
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
`Host`; a `var` with a record; `Bool` constants and tables of constants; changing, comparing or nesting records, field defaults,
updating a copy in one step, methods; built-in functions besides `len`, `add_fits`, `min`,
`clamp`, `wrap_add`, `wrap_mul`, `read_at`, `write_at` and `sync` (there is no `max`); recursion, calls
of a function defined further down, function values; paths, renaming or private names in
modules; `?:`; unsigned integers; slices and allocation; opening or closing files; Text concatenation,
length or ordering (`<`); decimals; single quotes; `/* */`; brace-free bodies in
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
becomes a command-line program that runs that function. If it has a `Bytes`,
`Samples`, `File`, `Host` or record parameter, or returns a record or nothing, there is no `main`; call
it from C as described under [Embedding](#embedding-optional). The same goes for every
program that declares a host function.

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
| 3           | runtime error: Int overflow, `/` or `%` by zero, a `step` that is not positive, `clamp` with `lo > hi`, or a shift count that is not 0 to 63 |

On 2 and 3 a message goes to stderr and nothing is printed on stdout.

## Limits

Source at most 1 MiB; ASCII only outside Text literals and comments; at most 256
functions in a file and 32 parameters in a function; at most 256 records with 64 fields each; at most
64 files, 1024 functions and 1024 records in a program (host functions count as functions); at most 1024 constants in a file and 4096 in a program; at most 1024 names visible at once; nesting of blocks and
expressions at most 100 deep (each `else if` or nested conditional expression
adds a level), and at most 100 chained operators in one expression. Loops, `[ ]`
and calls count as nesting. File offsets and buffer lengths are 64-bit; Linux
transfers at most about 2 GiB in one call and returns the smaller count.

## Language versions

`check`, `emit` and `header` use v0.8. It is in development: what exists of it is described here. Every v0.2 to v0.7
program is a valid v0.8 program with the same results and runtime errors, and gives
the same C text as with v0.7, also if it uses the new words as names. So far, v0.8 added the
bit operators, hexadecimal literals, `wrap_add`, `wrap_mul`, `break`, `continue`, functions without a
result, calls as statements, `drop`, `var` with a `Bool` or a `Text`, and constants; v0.7 added `use`,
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
date with the C file. A file that uses `read_at`, `write_at` or `sync` then also needs
`-D_GNU_SOURCE` (or `-D_POSIX_C_SOURCE=200809L`) with `-std=c11`.

Every function of the file has this interface and can be called from C, not only
the last one. The same goes for the functions of [modules](#modules). Their names must
therefore be unique among all C files that are linked into one program: two that both
define `level` do not link.

| OkLang parameter | C parameters, in the same position                      |
|------------------|---------------------------------------------------------|
| `Int`            | `int64_t`                                               |
| `Bool`           | `bool`                                                  |
| `Text`           | `const char *`, NUL-terminated                          |
| `Bytes`          | `uint8_t *`, then `int64_t` length                      |
| `Samples`        | `int16_t *`, then `int64_t` length in elements          |
| `File`           | `int`, an open file descriptor                          |
| `Host`           | `ok_host *`, not `NULL`                                 |
| a record `R`     | `const ok_rec_R *`, not `NULL`; it is only read         |

The last parameter, `ok_out`, points to the result: `int64_t`, `bool`,
`const char *` or `ok_rec_R`. A function without a result does not have it, but returns a status like
every other: `int ok_fn_raise(uint8_t *peaks, int64_t peaks_len, int64_t lane, int64_t value);`.
[Constants](#constants) are not in the header. For example, the `stamp` function above is

```c
int ok_fn_stamp(int file, uint8_t *record, int64_t record_len, int64_t offset, int64_t *ok_out);
```

A record is a struct with the fields in the order of the declaration, named
`f_FIELD`. `Int` is `int64_t` and `Bool` is `bool`:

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

For each [host function](#host-functions), the header declares the C function that the
program has to define. The parameters follow the table above, and `ok_out` points to an
`int64_t`, a `bool` or a record; without a result there is no `ok_out`:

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
| 3      | buffer index out of range                                             |
| 4      | stored value does not fit the buffer element                          |
| 5      | bad `offset` or `count` in `read_at` or `write_at`                    |
| 6      | `step` is not positive                                                |
| 7      | `clamp` with `lo > hi`                                                |
| 8      | a host function returned a status other than 0                        |
| 10     | a shift count is not 0 to 63                                          |

Status 9 is not used yet.

- A runtime error does not undo anything: elements and file data written before
  it stay written.
- The caller opens and closes files, and passes the true length of each buffer:
  the checks trust it. An empty buffer may be `NULL` with length 0.
- The emitted code always passes `Bytes` and `Samples` as writable pointers, even
  if the function only reads them. Pass separate buffers; overlapping ones are
  not supported.
- Every rule above is always checked; there is no option to turn that off. Where
  the compiler can prove that a check cannot fail, the C does not repeat it. A
  loop over buffers can appear twice in the C: before the loop, a test compares
  the range of its indexes with the buffer lengths. If all of them are valid, a
  copy without those index checks runs, which a C compiler can vectorize at
  `-O3`. If not, the copy with every check runs, so an error comes at the same
  element, with the same status and after the same writes.
- The loops that gain from this have indexes made of loop indexes, parameters,
  lengths and `let` values, or end in a mask: `buf[(i * 7) & 63]` is always 0 to 63. An index that
  depends on a buffer element, a shift, `wrap_add`, `wrap_mul` or on a
  `var` that the loop assigns, or on the result of a call of another function, may stay
  checked on every pass. So does everything in a loop that calls a host function itself;
  put the work on elements into an inner loop or a function of its own.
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

To gain from the second one, end a helper function with `clamp`, `%` by a constant,
a constant or an element of a buffer. A result that is a parameter or a `var` can be
any `Int`.

Loops that multiply two values without a known range gain most. Code that mostly
compares, copies or multiplies by constants gains little, and can become a little slower.
