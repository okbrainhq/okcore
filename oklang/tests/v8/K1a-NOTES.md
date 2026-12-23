# K1a: bit operators, constants, functions without a result, `break`, scalar `var`

Items L24, L3, L6, L7, the scalar part of L5, and the `Int` and `Text` constants of L8, for `ok` and `ok-opt`. The guide describes all of it. `src/ok.c` went from 3,001 to 3,463 lines.

## What was added

| Syntax | Meaning |
|---|---|
| `a & b`, `\|`, `^`, `<<`, `>>`, `~a`, `0xFF` | L3 |
| `wrap_add(a, b)`, `wrap_mul(a, b)` | L3; a visible function of the program with that name wins (L24.2) |
| `break;`, `continue;` | L6 |
| `fn f(...) { ... }`, `host fn h(...);`, `return;` | no `->`: no result (L7). In C there is no `ok_out`, and `(void)` without parameters |
| `f(x);`, `drop f(x);` | a call of a function without a result; a result thrown away (L7, L24.5) |
| `var b = true; var t = "a";` | L5 |
| `const N = 1 << 4;`, `const S = "x";` | L8 |

**Status codes:** 10 `OK_SHIFT`, "shift count not in 0..63". 9 is left free for K1b (`ST_SHIFT = 10` in `Status`; put `ST_CONVERT` before it).

**In the C only if the program needs it:** `OK_SHIFT`, the helpers `ok_signed`, `ok_shift_down`, `ok_shl`, `ok_shr`, and one sentence in the comments about `ok_out`. Constants leave no trace: their values are literals.

**Limits:** 1,024 constants in a file, 4,096 in a program (`MAX_CONSTS`, `MAX_ALL_CONSTS`). The proposal names none.

**Ranges.** `x & c` with a constant `c >= 0` on either side is `0..c`. `|` and `^` of two operands that are never negative are `0..2^k - 1`. All other results are unknown, also those of `>>`. A preflight takes only these static ranges from a bit operator and nothing from `wrap_add` and `wrap_mul`. It still covers the indexes inside the operands, and never says that an operand cannot trap. Separately, the check of a shift is left out where the ranges of both operands prove that it cannot fail (`b[i] << 8`); the range of its result stays unknown.

**C.** All operations are on `uint64_t`, or on `uint32_t` if both operands and the result are known to fit in `int32_t`. `ok_signed` maps back without a cast of what does not fit; GCC and Clang make nothing of it at `-O2`.

## Where the text was open, and what I chose

The stricter reading each time, unless it says otherwise. To allow more later is easy; to take something back is not.

1. **Prefix operators next to a bit operator need parentheses too:** `(~a) & b`, `x & (-x)`, `(~a) + 1`, `-(~a)`. L3 asks for them between "a bit and an arithmetic operator" and between two different bit operators, and says only that `~` binds like the prefix `-`. A negative *literal* is not an operation: `x & -1` is fine. The first reading that comes to mind would allow all of these without parentheses; a later package can still do that.
2. **Hexadecimal:** only `0x`, not `0X`; the largest is the largest `Int`, also after a `-`. So `-0x8000000000000000` is an error, while `-9223372036854775808` stays valid.
3. **`x & c`:** the constant can be on both sides, and "constant" means an operand whose range is one value (a literal, a constant, a `let` with such a value).
4. **What an `Int` constant can contain:** literals, constants above, `( )`, `+ - * / %`, `& | ^ << >>`, the prefixes `-` and `~`, `wrap_add`, `wrap_mul`. No `if`, comparison, `min`, `clamp` or `add_fits`. **A `Text` constant** is one literal, not another constant and not in parentheses. No `Bool` constants, no annotation (`const N: Int = 1;`): L8 has an annotation only for tables.
5. **"Unique among visible values":** two modules can each have a constant `N`. A file that names both is refused at the second `use`, even if it does not mention `N`. A constant cannot have the name of a visible record either, because `x == N {` would be unclear, for the reason that variables cannot. It can have that of a function or a field.
6. **"Cannot be hidden":** a parameter, `let`, `var` or loop index *below* the constant cannot have its name. One in a function above it can, as with records.
7. **`return` in a function without a result** has no value, also not that of another such call. **`drop`** of a function without a result is an error. `drop` works for built-in functions, and for every call of a function with a result, but not for other expressions.
8. **A missing `->`** means "no result" only before `{`, and for a host function only before `;`. In every other case the message is that of v0.7.
9. **A call as a statement** is found by looking for the matching `)` and then `;`, before anything else is read (L24.5). So `while (a);` calls a function `while`. A string or a comment in between is skipped; an open `(` or a `;` inside means "not a call".
10. **`fn wrap_add(...)` that calls `wrap_add`** stays the error "cannot call itself". By the words of L24.3 it could be the built-in function, because the function is not declared until its end. v0.7 refuses it, and a function that quietly calls another one of its name helps nobody.
11. **`bits.ok`:** L3 names a shared module of that name with an `inline fn`. Modules are found only next to the given file, and `inline` comes with K4a. So it is `tests/v8/bits.ok`, with plain functions, tested against the model and printed word for word in the guide.
12. **A `var` with a record** stays an error (L5 lists scalars).

Nothing in the plan was found to be wrong or impossible.

## Compatibility

- `make test-v7` is strict as before for every program that v0.7 accepts, and for `check-v1` and `emit-v1`.
- **Programs that v0.7 refuses** must be refused with the same text, except where `NEW` in `compare.py` allows a difference: a list of messages of v0.7, each with what the program must have at the reported position. An example: "unexpected '&'" counts only if one `&` stands there, not `&&`. A few errors that only have other words today are compared with their new text (`REWORDED`). A program for which `NEW` allows a difference can be valid now or have another error, and both emitters, all builds and `check`, `emit` and `header` must agree on it. `EXCEPTIONS` tests the list itself. A later package adds its lines to `NEW`.
- The errors with other words are "unknown function 'x'; only len, ... can be called (and wrap_add, wrap_mul)" and, for a record, "a 'var' holds an Int, a Bool or a Text, but ...". An error at a `<<` or `>>` where no operator can stand now says "found '<<'", not "found '<'".
- **Old negative tests** whose subject is valid now went to `legacy.py` (11 of them). They run with the compiler of v0.7, and each says what the compiler of today does with it. Those that `check-v1` still refuses also stayed where they were.
- The message for `f(x);` with a result still contains that of v0.7, and names `drop`.

## Tests

`make test` and `make fuzz` run them for both emitters; for `ok-opt` with the builtin and the portable helpers.

- `run.py`: the tables of `cases.py` (programs that are refused; calls with status, result and buffers, also with each preflight made to fail), every operator with operands of ten kinds of ranges at 23 x 23 edges, thousands of computed constants, the C text, `host.c` with `v8app.ok`, limits, the guide, `legacy.py`, random programs, and all of these with a few tokens or bytes changed (`malformed.py`, also used by `compare.py`).
- `random_programs.py` and `random_loops.py` extend the two older generators and their models; `model.py` has the rules of the new operators. The older generators write the same programs as before.
- To see that they notice something, I planted 41 faults in the new parts of `ok.c`, one at a time. They found 35. The other six were wrong ranges of `|`, `^` and `<<` that no result showed, a masked operand that was taken for safe, and strings and comments between the parentheses of a call. The tables have cases for them now, and all 41 are found.

## What K1b can rely on

- **Constants are replaced in the parser.** `new_constant` makes a literal node with the position of the use. For a float constant, store the literal node itself in `Const.value` and copy its fields: the use is then as flexible as the literal, with no further rule. `parse_const` handles a Text literal before the expression; one float literal, optionally negated, belongs there too.
- **`check_const` runs the checker on the expression** while the file is parsed (`scope` is empty then, `fn` is NULL), so type errors have their usual messages. `constant_value` computes, and refuses every node that it does not know.
- **New built-in functions** go after `B_NEW` in `Builtin`, with any number of arguments up to `MAX_ARGS`. From that follow the name lookup and the rule about names in a program with several functions. Three things have to be done for each:
  - `range_call`, if the range of its result is known. Without that it can be any `Int`.
  - `mark_lets` and `preflight_expr` treat all functions from `B_NEW` on alike: the indexes in the arguments are covered, the result has only the range from the checker, and nothing is taken for safe. That is right for every new function, but if `max` or `abs` of an `Int` are to have a range from the preflight, they need cases of their own there. The code after that line is for `add_fits`, `min` and `clamp` only, and reads two arguments.
  - `gen_call` has no general case: a function without one becomes a `read_at`. `constant_value` lists the functions that a constant can use, `wrap_add` and `wrap_mul`, and refuses all others.
- Built-in functions have fixed argument types in the table so far; `check_call` compares them by address.
- **Lexer:** `lex_int` is where a decimal point is refused today.
- **`var`** holds every type that is not a record; `F32` and `F64` need nothing there.
- **Operators:** `check_mixed` is the rule about parentheses. `~`, `&` and so on demand `Int`, which is right for floats too.
- **Tests:** `cases.py`, `model.py` and `run.py` (`Tests.table`, `caller`) take new types with one line for the C value. `NEW` needs lines for "Int literals have no decimal point", "unknown function 'max'" and so on, and the tests of these messages in `../run.sh` move to `legacy.py`.
- **For K2:** a table cannot become a literal. It needs a `Sym` or a place of its own; `new_constant` refuses `[` with a message that then changes. `drop` and calls as statements go through `gen_arg` like all calls.
- **For K4a:** a constant has no name in C. `Const.module` is what `private` and units need. Raise the two limits together with the others if that is wanted.
- **For K6:** `return;`, the end of a body without a result, `break` and `continue` are statements of their own; the first two go through `put_return(in, NULL)` and so through `put_exit`.
