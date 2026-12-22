# OKLang benchmark: evaluator guide

Two rounds of seven blind submissions solve the same three tasks. Results are in [RESULTS.md](RESULTS.md).

| Round | Submissions | Guide given | Scored with |
|---|---|---|---|
| 1 | `v1/<model>/` | [GUIDE-v1.md](GUIDE-v1.md) | v0.1 rules: `ok check-v1`, `ok emit-v1` |
| 2 | `v2/<model>/` | [GUIDE-v2.md](GUIDE-v2.md), which adds conditional expressions | v0.2 rules: `ok check`, `ok emit` |

## Run it

From `oklang/`:

```sh
sh bench/all.sh                                    # both rounds, code size, comparison
OK_RULES=-v1 sh bench/score.sh bench/v1/<model>    # one round 1 submission, in detail
sh bench/score.sh bench/v2/<model>                 # one round 2 submission, in detail
```

Both scripts need `cc` and standard Linux shell utilities. `all.sh` scores with a private copy of `./ok`, or builds `src/ok.c` if `./ok` is missing, so run `make` first after a compiler change. It prints the compiler's hash and fingerprints of the guides, tasks, cases and submissions; compare them with RESULTS.md to confirm the inputs have not changed. `score.sh` uses `./ok`, or the compiler named in `OK`.

Exit status is 0 when everything passes, 1 for submission failures (including missing or extra `.ok` files), and 2 for usage or setup errors. A broken compiler can look like a submission failure, so check the toolchain before interpreting a drop in scores.

## Trial protocol (frozen)

Each submission came from a fresh, independent chat, one per model per round, at high reasoning effort where the model offers it. All 14 chats got this prompt, identical except for the guide path and the destination folder:

> Independent blind first submission. Read ONLY `<GUIDE>` and oklang/bench/TASKS.md. Solve all three tasks in OkLang and write only the three files in new oklang/bench/`<ROUND>`/`<MODEL>`/ (mkdir -p). No directory exploration, other files, other solutions, compiler, trials, tests, network, delegation or commits. Preserve first submission; report any awkwardness and one language improvement.

- Round 1: `<GUIDE>` was `oklang/GUIDE.md`, now kept unchanged as `GUIDE-v1.md`; `<ROUND>` was `v1`.
- Round 2: `<GUIDE>` was `oklang/bench/GUIDE-v2.md`; `<ROUND>` was `v2`.

For a new round, freeze a new guide file, keep this prompt and `TASKS.md` as they are, and use fresh chats. Never edit submissions or cases, and keep this guide, the scripts and the cases out of the trial materials.

## What is scored

For each file, `score.sh` runs the type check, compares the signature with the exact one in `TASKS.md` (function and parameter names, order, types, return type), emits C, builds it with `cc -std=c11`, and runs the program once per case. A failure at any step before the cases scores 0 for that task. The compiler itself rejects a second function in a file.

A case passes only on exit 0 with stdout equal to the expected line plus one final newline. Stderr alone does not affect the score. A failed case is printed with its ID, arguments, exit status and output. Arguments are passed literally and sources are never evaluated as shell, but there is no sandbox or per-case timeout, so score trusted submissions only.

Finite cases cannot prove overflow safety over all 64-bit inputs, so review that separately. If the compiler has a defect, record it as an infrastructure issue; do not change the cases or count it against a model.

## Code size

`all.sh` reports three measures. None of them affects the score.

- **Code chars** is the main size measure: source characters outside `//` comments, not counting whitespace. Line breaks, indentation and brace placement do not change it. Whitespace inside a Text literal is significant, so it would be counted and reported; no submission has any. The count does depend on name length and includes the required signature.
- **Code lines** are lines that are neither blank nor only a comment. They depend on brace placement.
- **Conditionals** are conditional expressions, counted as `then` keywords outside comments and Text literals.

## Case format

`cases/{photos,mix,disk}.txt` are hand-written files with one `id|expected|arg1|arg2|…` record per line. Blank and `#` lines are ignored. Empty values and spaces are literal; `|` and newlines cannot appear in a field. There are 20 photos, 21 mix and 26 disk cases (67 total).
