# OKLang policy benchmark

Submit exactly these three `.ok` files. Each file must define only the function shown, with the exact name, parameter names, types and order, and return type. `Int` is signed 64-bit; behavior must be correct across the full valid input domain without overflow. Return text tokens exactly as shown.

## `photos.ok`

```ok
fn admit(free: Int, size: Int, inbox: Int, reserve: Int) -> Text
```

Negative `free` or `size` returns `fatal`. The amount to keep is `reserve` if positive, otherwise 20,000,000,000. If the copy would leave at least that amount free, return `copy` regardless of `inbox`. Otherwise return `fatal` for negative `inbox`, `no_space` for zero, or `wait` for positive `inbox`.

## `mix.ok`

```ok
fn frames(length: Int, hasFrom: Bool, start: Int, hasTo: Bool, end: Int) -> Int
```

The lower endpoint is `start` if `hasFrom`, otherwise 0. The upper endpoint is `end` if `hasTo`, otherwise `length`. Ignore the value for an absent endpoint. Return the frame count of the nonempty half-open range within `[0, length]`, or `-1` if the range is empty, reversed, or out of bounds.

## `disk.ok`

```ok
fn patch(op: Text, usable: Bool, n: Int, len: Int, current: Int, avail: Int, reserve: Int) -> Text
```

`n`, `len`, and `current` are nonnegative. If not `usable`, return `unavailable`; otherwise an `op` other than `resize` or `write` returns `invalid`. `resize` needs `n`, ignoring `len` and `current`. `write` needs the greater of `current` and the mathematical sum `n + len`; if that sum exceeds the maximum `Int`, return `too_large`. The budget is the nonnegative part of `avail` minus the nonnegative part of `reserve`, and may itself be negative. Return `ok` if the needed amount is at most the budget, or `no_space` otherwise.
