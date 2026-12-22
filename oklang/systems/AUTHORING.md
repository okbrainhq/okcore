# OkLang Systems Authoring Summary (v3 vs v4)

Reproducible static code-size and v4 feature-adoption summary for the seven model submissions in `systems/v3/` and `systems/v4/`, plus a descriptive size comparison of `systems/base/*.ok` and `systems/ref/*.c`.

Reproduce from `oklang/` (pure static analysis; no compiler or build required):

```sh
sh systems/size.sh
```

> **Scope:** This document measures source size and v4 feature adoption only. It does **not** compile, type-check, test, or time any submission. Correctness and paired performance against C are in [RESULTS.md](RESULTS.md) (harness details in [MEASURE.md](MEASURE.md)).

## Headline totals

- **Submissions:** 7 models × 3 tasks (`audio.ok`, `image.ok`, `disk.ok`) = 21 `.ok` files per round (`systems/v3/` vs `systems/v4/`).
- **Total code chars** (comments and whitespace excluded): **8,963 → 8,017** (**-10.6%**, -946 chars).
- **Total code lines** (non-blank, non-comment-only): **497 → 427** (**-14.1%**, -70 lines).
- **v4 feature adoption:** **0 → 27** total uses across **7/7** models (`clamp` 7/7 in `audio`, `add_fits` 7/7 and `min` 7/7 in `disk`, `for ... step` 6/7 in `disk`; 0/7 in `image`).
- **Displaced v3 patterns:** conditional expressions (`then`) fell **19 → 1** across all submissions, and mutable `var` declarations fell **1 → 0**.

## Definitions

- **Code chars** (primary size metric): source bytes outside comments (`//` in `.ok`; `//` and `/* ... */` in `.c`), excluding whitespace so indentation and brace style do not skew totals. Whitespace inside string/char literals would be counted and reported separately (`0` across all measured files). Counts still reflect identifier lengths and the required function signatures from [TASKS.md](TASKS.md).
- **Code lines**: lines containing at least one non-whitespace byte outside comments. Sensitive to brace placement and line wrapping.
- **v4 features** (counted outside comments/literals): calls to `clamp(...)`, `add_fits(...)`, `min(...)`, and `for ... .. ... step ... {` loop headers. Using `step` as an ordinary loop variable name in v3 (`v3/luna/disk.ok`, `v3/neon/disk.ok`) is not counted as a `for ... step` loop.

## v3 → v4 by model (totals across `audio` + `image` + `disk`)

| Model | Code chars v3 → v4 | Change | Code lines v3 → v4 | Change | `clamp` | `add_fits` | `min` | `step` | v4 total | `then` (v3 → v4) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| astra | 1182 → 1023 | -13.5% | 67 → 54 | -19.4% | 1 | 1 | 1 | 1 | 4 | 2 → 0 |
| deepseek | 1207 → 1073 | -11.1% | 79 → 64 | -19.0% | 1 | 1 | 1 | 1 | 4 | 2 → 0 |
| fable | 1251 → 1143 | -8.6% | 74 → 65 | -12.2% | 1 | 1 | 1 | 1 | 4 | 2 → 0 |
| luna | 1393 → 1343 | -3.6% | 67 → 62 | -7.5% | 1 | 1 | 1 | 0 | 3 | 3 → 1 |
| neon | 1468 → 1239 | -15.6% | 79 → 67 | -15.2% | 1 | 1 | 1 | 1 | 4 | 4 → 0 |
| opus | 1194 → 983 | -17.7% | 62 → 53 | -14.5% | 1 | 1 | 1 | 1 | 4 | 4 → 0 |
| sol | 1268 → 1213 | -4.3% | 69 → 62 | -10.1% | 1 | 1 | 1 | 1 | 4 | 2 → 0 |
| **All** | **8963 → 8017** | **-10.6%** | **497 → 427** | **-14.1%** | **7** | **7** | **7** | **6** | **27** | **19 → 1** |

In `v3`, v4 feature uses are `0` across all 7 models (`clamp=0`, `add_fits=0`, `min=0`, `step`-loops `=0`). In `v4`, 6 of 7 models adopted all four features; `luna` adopted `clamp`, `add_fits`, and `min` but kept manual chunk-count division (`chunks = count / capacity + (if count % capacity == 0 then 0 else 1)`) instead of `for ... step` in `disk.ok`.

## v3 → v4 by task (sum across all 7 models)

| Task | Code chars v3 → v4 | Change | Code lines v3 → v4 | Change | `clamp` (models) | `add_fits` (models) | `min` (models) | `step` (models) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `audio` | 1547 → 1203 | -22.2% | 104 → 76 | -26.9% | 7 (7/7) | 0 (0/7) | 0 (0/7) | 0 (0/7) |
| `image` | 3709 → 3730 | +0.6% | 196 → 194 | -1.0% | 0 (0/7) | 0 (0/7) | 0 (0/7) | 0 (0/7) |
| `disk` | 3707 → 3084 | -16.8% | 197 → 157 | -20.3% | 0 (0/7) | 7 (7/7) | 7 (7/7) | 6 (6/7) |
| **All** | **8963 → 8017** | **-10.6%** | **497 → 427** | **-14.1%** | **7 (7/7)** | **7 (7/7)** | **7 (7/7)** | **6 (6/7)** |

## Per model and task (`audio + image + disk = total`)

| Model | v3 chars | v4 chars | v3 lines | v4 lines |
|---|---|---|---|---|
| astra | 224 + 442 + 516 = 1182 | 172 + 460 + 391 = 1023 | 17 + 25 + 25 = 67 | 11 + 24 + 19 = 54 |
| deepseek | 204 + 486 + 517 = 1207 | 178 + 493 + 402 = 1073 | 17 + 29 + 33 = 79 | 11 + 28 + 25 = 64 |
| fable | 204 + 530 + 517 = 1251 | 172 + 550 + 421 = 1143 | 17 + 29 + 28 = 74 | 11 + 29 + 25 = 65 |
| luna | 264 + 558 + 571 = 1393 | 178 + 551 + 614 = 1343 | 12 + 25 + 30 = 67 | 11 + 25 + 26 = 62 |
| neon | 225 + 639 + 604 = 1468 | 172 + 598 + 469 = 1239 | 13 + 35 + 31 = 79 | 11 + 33 + 23 = 67 |
| opus | 206 + 515 + 473 = 1194 | 157 + 456 + 370 = 983 | 11 + 26 + 25 = 62 | 10 + 25 + 18 = 53 |
| sol | 220 + 539 + 509 = 1268 | 174 + 622 + 417 = 1213 | 17 + 27 + 25 = 69 | 11 + 30 + 21 = 62 |

## Descriptive size comparison: `base .ok` vs `ref C`

This table is **descriptive only**. It compares the hand-written v3 baseline (`systems/base/*.ok`), the v4 baseline (`systems/current/*.ok`), and the standalone C11 reference implementations (`systems/ref/*.c`), all measured with comments and whitespace excluded.

| Task | `base .ok` (v3) | `current .ok` (v4) | `ref C` | `base / ref` (chars) | `current / ref` (chars) |
|---|---:|---:|---:|---:|---:|
| `audio` | 225 ch / 12 ln | 157 ch / 10 ln | 533 ch / 32 ln | 0.42x | 0.29x |
| `image` | 655 ch / 29 ln | 655 ch / 29 ln | 1271 ch / 50 ln | 0.52x | 0.52x |
| `disk` | 598 ch / 26 ln | 390 ch / 19 ln | 1447 ch / 77 ln | 0.41x | 0.27x |
| **All** | **1478 ch / 67 ln** | **1202 ch / 58 ln** | **3251 ch / 159 ln** | **0.45x** | **0.37x** |

Why this is descriptive only:
- `systems/ref/*.c` includes standalone C11 boilerplate (`#define`, `#include`), explicit ABI pointer/length guards, and `EINTR`-retrying `pread`/`pwrite`/`fsync` helpers in `disk.c`. OkLang shifts those checks and wrappers into emitted C.
- Conversely, OkLang source excludes the C host that opens/closes files and allocates buffers.
- Shorter source is not evidence of correctness, readability, or runtime speed.

## Caveats

- **Instructional authoring protocol:** Each submission is **one unassisted sample per model per guide** ([v3.md](v3.md) for `systems/v3/`, [v4.md](v4.md) for `systems/v4/`), with **no revisions and no tests**, run at **high reasoning effort where available**. Isolation rests on instructions rather than technical enforcement.
- **Single-sample variance:** With one sample per model per guide, model-to-model deltas reflect run-to-run variation (as seen in `image.ok`, which uses no v4 features and moved +0.6% in chars / -1.0% in lines). Do not rank models from these numbers.
- **No correctness or performance scoring here:** Static size and feature counts do not prove that a submission passes type-checking, edge cases, or performance targets. Correctness and paired timing results are in [RESULTS.md](RESULTS.md).
- **Task-specific feature fit:** The v4 additions (`clamp`, `add_fits`, `min`, `for ... step`) directly address patterns in `audio.ok` (-22.2% chars) and `disk.ok` (-16.8% chars), and had zero adoption in `image.ok`. Other workloads will see different effects.
- **Size is not quality:** Code chars depend on local variable naming and include fixed signatures; readability and maintainability were not scored.

## Input fingerprints

First 16 hex characters of `sha256sum`, as printed by `sh systems/size.sh`:

| Input | Fingerprint |
|---|---|
| `systems/TASKS.md` | `0faefe4f580cd02a` |
| `systems/v3.md` / `systems/v3/*/*.ok` | `a0346e751dfa86ff` / `0e7cf1ef97b6fe96` |
| `systems/v4.md` / `systems/v4/*/*.ok` | `178385785579826a` / `82e9593d3cb38460` |
| `systems/base/*.ok` | `ec52c7c509016724` |
| `systems/current/*.ok` | `90ac01108b1259c7` |
| `systems/ref/*.c` | `807b280657d2b940` |
