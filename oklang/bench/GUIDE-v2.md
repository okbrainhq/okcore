# OkLang guide (v0.2)

OkLang is a tiny typed language. **One file holds exactly one pure function.**
The `ok` tool type-checks it and translates it to C11. There are no loops, no
function calls, no mutation and no I/O: a function only computes its result
from its parameters.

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
```

## Syntax

```
file   := "fn" NAME "(" [ NAME ":" TYPE { "," NAME ":" TYPE } ] ")" "->" TYPE block
TYPE   := "Int" | "Text" | "Bool"
block  := "{" { stmt } "}"
stmt   := "let" NAME [ ":" TYPE ] "=" expr ";"
        | "if" expr block [ "else" ( block | if-stmt ) ]
        | "return" expr ";"
```

- `let` and `return` end with `;`. Blocks always use `{ }`. No `;` after `}`.
- `// ...` comments run to the end of the line. There are no block comments.
- Names: letters, digits, `_`; not starting with a digit; at most 63
  characters; case-sensitive.
- Reserved words (not usable as names):
  `fn let if then else return true false and or not Int Text Bool`

## Types and literals

| Type   | Values                         | Literals                    |
|--------|--------------------------------|-----------------------------|
| `Int`  | signed 64-bit integers         | `0`, `42`, `-7` (decimal)   |
| `Bool` | truth values                   | `true`, `false`             |
| `Text` | byte strings                   | `"go"`, `""`, `"a \"b\""`   |

- `Int` range: `-9223372036854775808` to `9223372036854775807`.
- `Text` literals are on one line, in double quotes, at most 1024 bytes. The
  only escapes are `\"`, `\\`, `\n`, `\t`.
- There are no conversions between types, implicit or explicit.

## Expressions

A conditional expression has the form `if CONDITION then VALUE else VALUE`.
The condition and both branches are expressions, and both branches are required.
For example, with a `Bool` named `enabled`:

```
let value = if enabled then 10 else 0;
```

The checker requires a `Bool` condition and checks both branches, which must
have the same type (`Int`, `Bool`, or `Text`). That type is the result type.
At runtime the condition is evaluated first, then only the selected branch:
`then` for `true`, `else` for `false`. The unselected branch is not evaluated
and cannot cause a runtime error.

Conditional expressions have the lowest precedence, below `or`. Parenthesize
one when using it as an operand in a larger expression, for example
`2 * (if enabled then 10 else 0)`.

Operators from lowest to highest precedence:

| Operators              | Operands        | Result | Notes                                 |
|------------------------|-----------------|--------|---------------------------------------|
| `if … then … else …`   | Bool, T, T      | T      | only the selected branch is evaluated |
| `or`                   | Bool, Bool      | Bool   | short-circuit                         |
| `and`                  | Bool, Bool      | Bool   | short-circuit                         |
| `not`                  | Bool            | Bool   | prefix; `not a == b` is `not (a == b)`|
| `==` `!=`              | same type, any  | Bool   | Text is compared by content           |
| `<` `<=` `>` `>=`      | Int, Int        | Bool   |                                       |
| `+` `-`                | Int, Int        | Int    | left to right                         |
| `*` `/` `%`            | Int, Int        | Int    | left to right                         |
| `-` (prefix)           | Int             | Int    |                                       |
| `( expr )`, literal, name |              |        |                                       |

- Comparisons do not chain: write `a < b and b < c`, not `a < b < c`.
- `/` truncates toward zero and `%` takes the sign of the left side:
  `-7 / 2 == -3`, `-7 % 2 == -1`.
- Int arithmetic is checked. Overflow, and `/` or `%` by zero, stop the program
  with a runtime error. They never wrap around.
- Operands are evaluated left to right. The right side of `and` / `or` is
  skipped when the left side decides the result, so
  `b != 0 and a / b > 2` is safe.
- Use parentheses when `not` appears on the right of a comparison:
  `a == (not b)`.

## Rules the checker enforces

1. **Every path must end in `return`** with a value of the declared type.
   A statement after a `return`, or after an `if`/`else` whose branches all
   return, is an "unreachable" error.
2. `let` is immutable: there is no assignment. A name cannot be defined twice
   while it is visible (no shadowing of parameters or outer `let`s).
3. A `let` inside `{ }` is visible only until the closing `}`.
4. A `let` takes its type from its value. An optional annotation
   (`let n: Int = x + 1;`) must match.
5. An `if` condition must be `Bool` (`if n { ... }` with an Int is an error;
   write `if n != 0 { ... }`).
6. Only `let`, `if` and `return` are statements.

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

`&&`, `||`, `!` (use `and`, `or`, `not`); assignment or `+=`; loops; calling
functions; a second function; `?:`; Text
concatenation, length or ordering (`<`); decimals; single quotes; `/* */`;
brace-free bodies in `if` statements (except `else if`).

## Compile errors

`./ok check FILE` and `./ok emit FILE` report the first problem on stderr as

```
FILE:LINE:COLUMN: error: message
```

(1-based; columns count bytes) and exit with status 1. A bad command line
exits with 2. On success `check` prints the signature, for example
`fn parking_fee(minutes: Int, vehicle: Text, member: Bool) -> Int`, and `emit`
prints the C program; both exit with 0. `emit` prints nothing on stdout unless
the whole file is valid.

## Running the compiled program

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
| 3           | runtime error: Int overflow, or `/` or `%` by zero         |

On 2 and 3 a message goes to stderr and nothing is printed on stdout.

## Limits

Source at most 1 MiB; ASCII only outside Text literals and comments; at most
32 parameters; nesting of blocks and expressions at most 100 deep.

## Embedding (optional)

The emitted C contains the function separately from the command-line wrapper.
Compile with `-DOK_NO_MAIN` to leave out `main`, then declare and call it:

```c
/* fn parking_fee(minutes: Int, vehicle: Text, member: Bool) -> Int */
int ok_fn_parking_fee(int64_t minutes, const char *vehicle, bool member, int64_t *ok_out);
```

Int is `int64_t`, Bool is `bool`, Text is `const char *` (NUL-terminated). The
function returns 0 and stores the result in `*ok_out`, or returns 1 (Int
overflow) or 2 (division by zero) and leaves `*ok_out` untouched. A Text result
points either at a constant or at one of the Text arguments; it is never
allocated.
