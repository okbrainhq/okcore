# K0: `ok.c` prepared for v0.8

No new syntax and no new behaviour. `ok` and `ok-opt` give every byte that v0.7 gave: C, headers, messages and exit statuses. `src/ok.c` went from 2,861 to 3,001 lines.

## What was restructured

| Before | Now |
|---|---|
| `enum Type`, with records as `TY_RECORD + i` | `const Type *`. A type exists once, so `==` on addresses compares types. |
| `elem[]` and `TY_BYTES ? … : …` for elements | Storage types (`TK_STORED`): `ty_u8`, `ty_i16`, with their range, cast and checked access. |
| `E_INDEX`, `E_FIELD` with the name of a variable; `S_ASSIGN` and `S_STORE` | Places: `E_INDEX` is `a[b]`, `E_FIELD` is `a.name`, and `a` is any place. One `S_ASSIGN` with a place as `target`. |
| Names looked up again by text in the preflight | The checker makes one `Sym` per definition; `Expr.sym` and `Stmt.sym` point to it. |
| Arrays of a fixed size: functions, records, modules, parameters, fields | `Table`: grows in blocks that never move. |
| Array of the visible names | Each `Sym` points to the one before it that is still visible; `scope` is the last. |
| `char out[160]` for operands | `const char *` of any length, from `text()`. |
| `return …;` written in nine places | `put_exit()` writes all of them. |
| `used.step`, `used.clamp`, `used.host` and texts in several places | `statuses[]` and `used.status[]`. |

## What the next packages can rely on

**Memory**

- `Table`, `TABLE(type)`, `entry(t, i)`, `new_entry(t)`. A new entry counts only after `t->count++`; until then nobody finds it (that is how a function cannot call itself). Tables: `types`, `modules`, `records`, `fns`, `Module.uses`, `Record.fields`, `Fn.params`. Typed access: `fn_at`, `record_at`, `module_at`, `member`, `add_member`.
- Limits are not in the tables. They are the `MAX_` constants, checked in the parser (`MAX_SYMS`: in `define`), with the values of v0.7. K4a only has to raise the constants.
- `Buf` with `add()` is for text that has to stay (names, usages). `text()` is for operands: **it lives until the statement that is being written ends** (`release()` in `gen_block`), or until a dropped preflight ends. AddressSanitizer finds a mistake here; `make test-v7` runs it.

**Types**

- A new storage type is one `ty_` constant, plus `GET`/`PUT` lines in `helpers`. Reads, stores, ranges and the check of a stored value take everything from it.
- Types that a program makes go into `types`; so far only records do. A constructor such as "buffer of T" must search the table first, so that each type stays unique.
- `Type.c` is the C type up to the declared name (`"int64_t "`, `"uint8_t *"`).

**Places**

- Parser: `new_name`, `parse_element`, `parse_field` each take the place before them. Longer paths need a loop in `parse_operand` and `parse_name_stmt`.
- Checker: `check_place` (also allows borrowed names), `check_element`, `check_field`, `check_assign`. `root(place)` is the name that a path starts with.
- Emitter: `place(e)` is its C text and `length(e)` that of the length of a buffer. `gen_arg` is the only way in which an argument gets into a C call, for built-in, OkLang and host functions; slices belong there. `gen_assign` evaluates index, then value, then checks, then stores (L22.3).

**Exits**

- `put_exit` is called only by `put_return` (result), `put_trap` (a condition, with a `Status`) and `put_checked` (passes on the status of a call). Locations (L20) and the common exit of `defer` (L15) go into `put_exit`; the three callers have to be given the line.
- A new status is one line in `Status` and `statuses[]`. The `#define`, the comment and the message of the command-line program follow from it.

## Details that must stay, because old C depends on them

- `mark_lets` stops at a field. Without that, a preflight computes ranges that v0.7 did not.
- A loop that assigns more than 1,024 different *names* gets no preflight (`find_assigned`). That limit, `MAX_ASSIGNED`, decides which C comes out, so it cannot be raised like the others.
- The place before `[` or `.` does not count in `Expr.depth`, so the limit of 100 levels is where it was.
- Temporaries are numbered in the order of the calls of `new_temp`. Two calls that write C must never be arguments of one C call, because their order would be open.

## Tests

- `ok-v7.c` is the untouched source of v0.7. `old.py` makes the sources of v0.6 and v0.5 from it and checks all three hashes. `make test-v5` and `make test-v6` use them; nothing patches `src/ok.c` any more. Both targets need `python3` and `patch`, and fail without them.
- `make test-v7` runs `compare.py`. It uses `ok-v7.c` as it is, so it needs `python3` but not `patch`. For both emitters it runs all five commands with the built binary (`./ok`, `./ok-opt`) and with a build under AddressSanitizer and UBSan. `--rounds` and `--seed` give other random programs.
- `make test` and `make fuzz` now run for `ok` and `ok-opt`.
- To see that `compare.py` notices something, I planted 13 faults in `ok.c`, one at a time. It found 10 at once. The other three needed better programs in `special_programs` (depth of elements, depth of fields, a `let` behind a field), and all 13 are found now.

## Left for later, on purpose

- **Programs that v0.7 refuses.** `compare.py` also demands the same message for them. The first package that makes some of them valid (K1a) has to say there which may differ, and move the old tests to a suite that runs `ok-v7.c` (L12). Programs that v0.7 accepts, `check-v1` and `emit-v1` stay strict.
- **Paths deeper than one step.** The parser does not make them, `place()` has no case for an element inside a path, and `length()` knows only parameters (K3a, K3b).
- **Limits** of L12: K4a.
- **`make test` without `python3`** still skips two suites with a note, as `README.md` says. L12 speaks only of the comparison targets.
- **`README.md`** was not mine to change. It still says that `ok-v7-to-v6.patch` turns `src/ok.c` into v0.6, and it does not know `make test-v7`.
