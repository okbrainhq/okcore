# OKLang benchmark results

Scored 2026-12-22. Reproduce from `oklang/`:

```sh
make && sh bench/all.sh
```

**All 14 submissions pass everything: type check, exact signature, C build and 67/67 cases each (469/469 per round).** Round 2 code is 27% smaller overall, and all 7 models used the new conditional expressions, in every file.

Each round is scored under its own rules: v0.1 for `v1/`, v0.2 for `v2/`. The [README](README.md) has the protocol, the exact prompt and the definitions of the measures.

## Comparison

Code chars are source characters without comments or whitespace, so brace placement does not affect them. Code lines do depend on it.

| Model    | v1 pass | v2 pass | Code chars v1 → v2 | Change | Code lines v1 → v2 | Change | v2 conditionals |
|----------|---------|---------|--------------------|--------|--------------------|--------|-----------------|
| astra    | 67/67   | 67/67   | 1105 → 887         | -20%   | 44 → 39            | -11%   | 9  |
| deepseek | 67/67   | 67/67   | 1504 → 918         | -39%   | 131 → 55           | -58%   | 8  |
| fable    | 67/67   | 67/67   | 1204 → 897         | -25%   | 71 → 45            | -37%   | 7  |
| luna     | 67/67   | 67/67   | 1418 → 897         | -37%   | 106 → 48           | -55%   | 6  |
| neon     | 67/67   | 67/67   | 1168 → 902         | -23%   | 71 → 44            | -38%   | 8  |
| opus     | 67/67   | 67/67   | 1111 → 868         | -22%   | 50 → 22            | -56%   | 9  |
| sol      | 67/67   | 67/67   | 1099 → 933         | -15%   | 75 → 39            | -48%   | 9  |
| **All**  | 469/469 | 469/469 | 8609 → 6302        | -27%   | 548 → 292          | -47%   | 56 |

## Per task (photos + mix + disk)

Every model scored 20/20, 21/21 and 26/26 in both rounds.

| Model    | v1 chars        | v2 chars        | v1 lines     | v2 lines     | v2 conditionals |
|----------|-----------------|-----------------|--------------|--------------|-----------------|
| astra    | 269 + 292 + 544 | 232 + 178 + 477 | 12 + 12 + 20 | 13 + 8 + 18  | 2 + 2 + 5 |
| deepseek | 248 + 290 + 966 | 233 + 200 + 485 | 21 + 27 + 83 | 16 + 14 + 25 | 1 + 2 + 5 |
| fable    | 251 + 306 + 647 | 233 + 202 + 462 | 16 + 27 + 28 | 16 + 8 + 21  | 1 + 2 + 4 |
| luna     | 284 + 351 + 783 | 233 + 212 + 452 | 21 + 27 + 58 | 16 + 8 + 24  | 1 + 2 + 3 |
| neon     | 254 + 288 + 626 | 246 + 178 + 478 | 16 + 24 + 31 | 16 + 8 + 20  | 1 + 2 + 5 |
| opus     | 254 + 302 + 555 | 232 + 202 + 434 | 12 + 16 + 22 | 7 + 6 + 9    | 2 + 2 + 5 |
| sol      | 266 + 281 + 552 | 232 + 202 + 499 | 17 + 24 + 34 | 13 + 8 + 18  | 2 + 2 + 5 |

## What this does and does not show

- **One sample per model per round.** The differences could be run-to-run variation. Do not rank the models on them.
- **No correctness gain was measurable.** Round 1 was already perfect, so these tasks cannot show whether v0.2 makes code more reliable.
- **The tasks favour the new feature.** Round 1 participants asked for conditional expressions after solving these same three tasks, and round 2 reused them. Expect a smaller effect on other tasks.
- **The guide changed too.** Round 2 differs in both the language and the guide text, so the two effects cannot be separated.
- **Smaller is not proven better.** Code chars depend on name length and include the fixed signature. Readability was not measured.
- **Blindness rests on instructions.** The chats were told not to use the compiler, tests or other files, and those that addressed it said they complied. Nothing enforced it.

## Run details

- Linux x86_64, GCC 16.2.1 20260810.
- `./ok` sha256 `7142961ae19aff827bbb7c6363804bbd3b4e6b3302891fa1bc13438ce6aa28dd`, byte-identical to a build of `src/ok.c`. This is the final v0.2 compiler; a different `cc` version can produce a different hash.
- These input fingerprints should not change:

| Input | Fingerprint |
|---|---|
| tasks + cases | `e164410feb8689c4` |
| GUIDE-v1 / v1 submissions | `6f379533f158ac98` / `675ffc227c82c2bb` |
| GUIDE-v2 / v2 submissions | `5dbeb4ac3a521aa2` / `112f9d906545e170` |

## Extra check, not part of `all.sh`

A one-off sweep (driver not kept) compared all 14 submissions with a 128-bit reference on combinations of 19 boundary Int values, using only the 11 nonnegative ones for `n`, `len` and `current`. Each submission set ran 130,321 photos, 27,436 mix and 3,843,928 disk calls, with 0 mismatches and 0 runtime errors. This is strong evidence of overflow safety, not a proof.
