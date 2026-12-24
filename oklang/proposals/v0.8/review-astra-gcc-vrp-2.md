# Second vote — supersedes my repair and start votes

**1. Yes to `-fwrapv -fwrapv-pointer` instead of `-fno-tree-vrp` (reasoned).** The pair makes GCC clear the relevant integer and pointer ranges in `follow_outer_ssa_edges` rather than take the early return implicated in PR 126313. Disabling VRP alone assumes no other pass supplies those ranges. [source](https://github.com/gcc-mirror/gcc/commit/8adc3726fe0c) [source](https://github.com/gcc-mirror/gcc/blob/releases/gcc-16/gcc/tree.h)

**Reasoned from both emitters:** No reliance on undefined signed overflow found. Checked arithmetic tests limits first or uses overflow builtins; `wrap_add`/`wrap_mul` already use `uint64_t`. Preflights check intermediate ranges, use unsigned endpoint differences and fall back to checked execution when proof fails. The flags neither license invalid accesses nor change OkLang evaluation order, prior writes or first-error status.

**Tested:** Scratch `330b0bf`, both emitters, default and `OK_NO_BUILTINS`, GCC 16.2.1 at `-O2/-O3/-Os`. Empty-buffer checks failed in 11/12 untreated builds; **12/12 passed in each** of pragma alone, flags alone and both. Arithmetic limits, wrapping, competing errors (1 vs 3), and flat/hoisted loop results and partial writes passed throughout. Targeted tests, not a gate rerun.

**2. Yes to the proposed pragma with conditions (reasoned):**
- Both emitters, GCC 14–16 guard as proposed, once after includes, no headers. Only this exact block and blank line may differ in legacy comparisons; check count and placement before removing. Compile emitted `.c` separately so options cannot reach host functions.
- Also pass both flags in controlled GCC production builds and document them for external builds, including old output. Do not rely on the pragma alone. [source](https://gcc.gnu.org/onlinedocs/gcc/Common-Attributes.html) Keep raw controls separate; `toolchain.py` must fail on incorrect protected output, including pragma-only. `OK_NO_GCC_WRAPV` is diagnostic, not a production workaround.
- **Tested:** GCC UBSan omitted signed-add instrumentation with the pragma. Retain a no-wrap sanitizer lane: Clang, or GCC `-O1 -DOK_NO_GCC_WRAPV` without the flags (both passed my probes).

**3. Yes, with conditions (reasoned).** Start K3c as separate work based on K3b’s frozen tip. Keep K3b independently mergeable. Land K2d first, then update, fully gate on GCC and Clang, and merge K3b. K3c must take the repaired `oklang-v08` and run its own full gate before acceptance. No waiver of a red gate.
