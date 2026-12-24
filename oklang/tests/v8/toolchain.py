#!/usr/bin/env python3
"""Whether this C compiler has one of two errors that matter for the C of ok: python3 tests/v8/toolchain.py [--strict]

It looks at the C compiler ($CC, else cc), and prints a table for each: plain C, and the C of ok and ok-opt, at each level of optimization.
What is wrong says WRONG, and the last line says whether the compiler is affected.

1. Floats as C (Annex F) and OkLang say. The error was found in Clang 23.1.5 (see K2c-NOTES.md): with -O1 and more, 0 divided by a converted
   integer, times something, is taken for 0, although the integer can be 0 and the result then is a NaN. So trunc() of it does not stop the
   function, and of two loops that compute the same, one can be right and one wrong. It needs no OkLang: four lines of C show it. The C that ok
   gives is not changed to get around this. The exit status is 0 all the same if only this known error is there, because a gate for ok is not
   one for the C compiler. It is 1

     - if plain C is right, but the C of ok is not: then it would be an error of ok,
     - if there is another wrong result than this one: 0 in the place of a NaN, and what follows from it,
     - with --strict, if the compiler is affected. The freeze of v0.8 needs that.

2. Tests of indexes. GCC 14.1 to 16.2 have an error (PR tree-optimization/126313, see K2d-NOTES.md) that with -O2, -O3 and -Os can drop a test for
   an empty buffer. It needs no OkLang either, but here the C of ok has a block that protects it (wrapv.py), and this shows whether it does.
   Each function runs with an empty buffer that lies in a larger one: status 3 and no byte changed is right, status 0 the known error. Rows:

     - "C:" is plain C, without -fwrapv and -fwrapv-pointer also if $CC has them and, if it is wrong, with both,
     - "ok:" and "ok-opt:" is the C as it is emitted. If $CC has these options, it is built without them, too: the block alone must do,
     - "... unprotected" is the same C with -DOK_NO_GCC_WRAPV, so without the block. Nobody should build it like that.

   The exit status is 1, with and without --strict,

     - if the C of ok as it is emitted is wrong: the protection does not work,
     - if plain C is wrong with both options, too,
     - if only the C without the block is wrong and plain C is not, or if something is wrong in another way: that is not this error.

   If only plain C, and the C without the block, are wrong, the compiler is AFFECTED and the exit status is 0, also with --strict: ok can be
   used with it.

  --ok-c FILE     the source of the compiler, for a test of this program with another one; src/ok.c if omitted

toolchain.py --scan FLAGS... -- FILE.c... looks for functions that GCC may have built wrongly: it builds the plain C and each file with these flags, and
names each function in which GCC does the step (a fold in its pass "ifcombine") that is the error in the plain C. So the flags are those of the real
build, but without the two that prevent it. A name is a function to look at, no proof. The exit status is 1 if there are any, and 2 if a
file cannot be built. A compiler whose plain C is right with these flags has nothing to scan.
"""
import argparse
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
import wrapv

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
CC = shlex.split(os.environ.get("CC", "cc"))
FLAGS = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-ffp-contract=off"]
MODES = [["-O0"], ["-O1"], ["-O2"], ["-O3"], ["-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]]

SOURCE = """fn one(n: Int) -> F32 { return 0.0 / f32(n) * 0.1; }
fn two(n: Int) -> F64 { return 0.0 / f64(n) * 0.1; }
fn see(n: Int) -> Bool { return is_nan(0.0 / f32(n) * 0.1); }
fn three(n: Int) -> Int { return trunc(0.0 / f32(n) * 0.1); }
fn four(x: mut F32[], n: Int) { for i in 0..12 { x[i] = f32(i) / f32(n) * 0.1; } }
fn five(x: mut F32[], n: Int) { for i in 0..len(x) { x[i] = f32(i) / f32(n) * 0.1; } }
"""
PLAIN = "#include <stdint.h>\nfloat plain32(int64_t n);\ndouble plain64(int64_t n);\nfloat divided(int64_t n);\n" \
        "float plain32(int64_t n) { return 0.0f / (float)n * 0.1f; }\ndouble plain64(int64_t n) { return 0.0 / (double)n * 0.1; }\n" \
        "float divided(int64_t n) { return 0.0f / (float)n; }\n"
# Each line of the output: what it is, whether it is right, and whether it is wrong in the known way. n comes from the command line.
MAIN = r"""#include "nan.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
float plain32(int64_t n);
double plain64(int64_t n);
float divided(int64_t n);
static void row(const char *what, int right, int known) { printf("%s|%d|%d\n", what, right, known); }
int main(int argc, char **argv) {
    const int64_t n = argc > 1 ? atoll(argv[1]) : 1;
    float f = 7, x[12], y[12];
    double d = 7;
    bool b = false;
    int64_t t = 77;
    row("C: 0.0f / (float)n * 0.1f", isnan(plain32(n)), plain32(n) == 0);
    row("C: 0.0 / (double)n * 0.1", isnan(plain64(n)), plain64(n) == 0);
    row("C: 0.0f / (float)n", isnan(divided(n)), 0);
    int status = ok_fn_one(n, &f);
    row("ok: 0.0 / f32(n) * 0.1", status == 0 && isnan(f), status == 0 && f == 0);
    status = ok_fn_two(n, &d);
    row("ok: 0.0 / f64(n) * 0.1", status == 0 && isnan(d), status == 0 && d == 0);
    status = ok_fn_see(n, &b);
    row("ok: is_nan(...)", status == 0 && b, status == 0 && !b);
    status = ok_fn_three(n, &t);
    row("ok: trunc(...) stops with 9", status == 9 && t == 77, status == 0 && t == 0);
    for (int i = 0; i < 12; i++) x[i] = y[i] = 7;
    int bad = ok_fn_four(x, 12, n) != 0 || ok_fn_five(y, 12, n) != 0, a = !bad, c = !bad;
    for (int i = 1; i < 12; i++) a = a && isinf(x[i]), c = c && isinf(y[i]);
    row("ok: a loop to 12", a && isnan(x[0]), a && x[0] == 0);
    row("ok: a loop to len(x)", c && isnan(y[0]), c && y[0] == 0);
    return 0;
}
"""


def run(*argv):
    r = subprocess.run([str(a) for a in argv], capture_output=True, text=True, timeout=300, env=dict(os.environ, LC_ALL="C"))
    if r.returncode != 0 or r.stderr:
        sys.exit(f"toolchain.py: {shlex.join(map(str, argv))}: {r.returncode}\n{r.stdout}{r.stderr}")
    return r.stdout


def emit(tmp, compiler, name, source):
    """Writes NAME.ok, NAME.h and NAME.c."""
    (tmp / f"{name}.ok").write_text(source)
    (tmp / f"{name}.h").write_text(run(tmp / compiler, "header", tmp / f"{name}.ok"))
    (tmp / f"{name}.c").write_text(run(tmp / compiler, "emit", tmp / f"{name}.ok"))


def table(about, results, width):
    modes = list(dict.fromkeys(m for _, m in results))
    print(about)
    print(f"  {'':{width}}" + "".join(f"{m:>14}" for m in modes))
    for what in dict.fromkeys(w for w, _ in results):
        print(f"  {what:{width}}" + "".join(f"{'right' if results[what, m][0] else 'WRONG':>14}" for m in modes))


def title(mode):
    return " ".join(mode[:1] + ["sanitized"] * (len(mode) > 1))


# ---------------------------------------------------------------- floats

def floats(tmp, version, strict):
    results = {}  # (line, mode) -> right, known
    (tmp / "plain.c").write_text(PLAIN)
    (tmp / "main.c").write_text(MAIN)
    for name in EMITTERS:
        emit(tmp, name, "nan", SOURCE)
        for mode in MODES:
            for part in "plain", "nan", "main":
                run(*CC, *FLAGS, *mode, "-DOK_NO_MAIN", "-I", tmp, "-c", "-o", tmp / f"{part}.o", tmp / f"{part}.c")
            run(*CC, *mode, "-o", tmp / "main", tmp / "plain.o", tmp / "nan.o", tmp / "main.o", "-lm")
            for line in run(tmp / "main", "0").splitlines():
                what, right, known = line.split("|")
                results[what.replace("ok:", f"{name}:"), title(mode)] = right == "1", known == "1"
    table(f"toolchain: {version}: 0 / n * 0.1 for n = 0 is a NaN, and trunc of it a runtime error", results, 34)
    wrong = [k for k, (right, _) in results.items() if not right]
    plain = any(what.startswith("C:") for what, _ in wrong)
    if any(not results[k][1] for k in wrong):
        print("toolchain: FAILED: a wrong result that is not the known one")
        return 1
    if wrong and not plain:
        print("toolchain: FAILED: plain C is right here, and the C of ok is not")
        return 1
    if wrong:
        print(f"toolchain: AFFECTED: this C compiler has the known error, in plain C too: {len(wrong)} of {len(results)} results are wrong. "
              f"Programs that can divide 0 by 0 are not safe with it{'' if strict else '; that is no failure of ok, so this does not fail'}.")
        return 1 if strict else 0
    print("toolchain: not affected")
    return 0


# ---------------------------------------------------------------- tests of indexes

BOUNDS = """fn sink(q: U8[]) { }
fn one(x: mut U8[]) -> Int { sink(x[1..len(x)]); x[clamp(1, 0, len(x) - 1)] = 9; return 0; }
fn two(x: mut U8[]) -> Int { sink(x[1..len(x)]); return x[min(1, len(x) - 1)]; }
fn three(x: mut U8[]) -> Int { let p = x[0]; x[min(len(x), 2) - 1] = 9; return 0; }
"""
WHAT = "x[1..len(x)], x[clamp(..)] = 9", "x[1..len(x)], read x[min(..)]", "x[0], x[min(..) - 1] = 9"
BOUNDS_PLAIN = """#include <stdint.h>
#include <stdio.h>
int plain(int64_t n);
int main(void) {
    volatile int64_t n = 0;
    const int status = plain(n);
    printf("%d|%d\\n", status == 3, status == 0);
    return 0;
}
"""
BOUNDS_MAIN = """#include "bounds.h"
#include <stdio.h>
#include <string.h>
static uint8_t memory[64];
static void row(int f, int (*function)(uint8_t *, int64_t, int64_t *)) {
    volatile int64_t n = 0;
    int64_t out = 77;
    int changed = 0;
    memset(memory, 0x55, sizeof memory);
    const int status = function(memory + 32, n, &out);
    for (size_t i = 0; i < sizeof memory; i++) changed |= memory[i] != 0x55;
    printf("%d|%d|%d\\n", f, status == 3 && !changed && out == 77, status == 0);
}
int main(void) {
    row(0, ok_fn_one);
    row(1, ok_fn_two);
    row(2, ok_fn_three);
    return 0;
}
"""


def bounds(tmp, version):
    alone = wrapv.bare(CC)
    builds = [("", CC, [])] + [(" the block alone", alone, [])] * (alone != CC) + [(" unprotected", alone, [wrapv.OFF])]
    modes = MODES[:4] + [["-Os"]] + MODES[4:]
    results = {}  # (line, mode) -> right, known
    (tmp / "plain.c").write_text(wrapv.PLAIN)
    (tmp / "main.c").write_text(BOUNDS_PLAIN)

    def plain(what, cc, *flags):
        for mode in modes:
            run(*cc, *FLAGS, *mode, *flags, "-o", tmp / "main", tmp / "plain.c", tmp / "main.c")
            right, known = run(tmp / "main").strip().split("|")
            results[what, title(mode)] = right == "1", known == "1"
        return all(right for (w, _), (right, _) in results.items() if w == what)

    first, second = "C: if (1 > n) .., if (i >= n) ..", "C: with " + " ".join(wrapv.FLAGS)
    if not plain(first, alone) and wrapv.takes_flags(alone):
        plain(second, alone, *wrapv.FLAGS)
    (tmp / "main.c").write_text(BOUNDS_MAIN)
    emitted = set()
    for name in EMITTERS:
        emit(tmp, name, "bounds", BOUNDS)
        for about, cc, flags in builds:
            for mode in modes:
                run(*cc, *FLAGS, *mode, *flags, "-DOK_NO_MAIN", "-I", tmp, "-o", tmp / "main", tmp / "bounds.c", tmp / "main.c")
                for line in run(tmp / "main").splitlines():
                    f, right, known = line.split("|")
                    what = f"{name}{about}: {WHAT[int(f)]}"
                    results[what, title(mode)] = right == "1", known == "1"
                    if wrapv.OFF not in flags:
                        emitted.add(what)
    table(f"toolchain: {version}: an index into an empty buffer behind a test that it is not empty is a runtime error", results, 56)
    wrong = [k for k, (right, _) in results.items() if not right]
    if any(what in emitted for what, _ in wrong):
        print("toolchain: FAILED: this C compiler drops a bounds test in the C of ok")
        return 1
    if any(what == second for what, _ in wrong):
        print(f"toolchain: FAILED: this C compiler drops a bounds test in plain C, also with {' '.join(wrapv.FLAGS)}")
        return 1
    if any(not results[k][1] for k in wrong):
        print("toolchain: FAILED: a wrong result that is not the known one")
        return 1
    if wrong and not any(what == first for what, _ in wrong):
        print(f"toolchain: FAILED: plain C is right here, and the C of ok with {wrapv.OFF} is not")
        return 1
    if wrong:
        print("toolchain: AFFECTED (GCC PR 126313): this C compiler drops a bounds test in plain C. The C of ok is protected. "
              f"Build other C with {' '.join(wrapv.FLAGS)}.")
        return 0
    print("toolchain: not affected")
    return 0


# ---------------------------------------------------------------- --scan

def folds(tmp, flags, path):
    """For each function of a C file the patterns with which ifcombine makes one test of two, each the last one before GCC says that it did."""
    dump = tmp / "scan.dump"
    dump.write_text("")
    r = subprocess.run([*CC, *flags, f"-fdump-tree-ifcombine-folding={dump}", "-c", "-o", str(tmp / "scan.o"), str(path)], capture_output=True, text=True, env=dict(os.environ, LC_ALL="C"))
    if r.returncode != 0:
        print(f"toolchain: cannot build {path}\n{r.stderr}", file=sys.stderr)
        return None
    found, function, pattern = {}, None, None
    for line in dump.read_text().splitlines():
        if m := re.match(r";; Function (\S+) \(", line):
            function, pattern = m[1], None
        elif m := re.match(r"Applying pattern (\S+:\d+),", line):
            pattern = m[1]
        elif line.startswith("optimizing ") and " to " in line:
            if pattern:
                found.setdefault(function, set()).add(pattern)
            pattern = None
    return found


def scan(arguments):
    if "--" not in arguments or not arguments[arguments.index("--") + 1:]:
        print("usage: toolchain.py --scan FLAGS... -- FILE.c...", file=sys.stderr)
        return 2
    at = arguments.index("--")
    flags, files = arguments[:at], arguments[at + 1:]
    with tempfile.TemporaryDirectory(prefix="ok-test-") as folder:
        tmp = pathlib.Path(folder)
        (tmp / "plain.c").write_text(wrapv.PLAIN)
        (tmp / "main.c").write_text(BOUNDS_PLAIN)
        r = subprocess.run([*CC, *flags, "-o", str(tmp / "main"), str(tmp / "plain.c"), str(tmp / "main.c")], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"toolchain: cannot build the plain C with {wrapv.one_line(flags)}\n{r.stderr}", file=sys.stderr)
            return 2
        if run(tmp / "main").startswith("1"):
            print(f"toolchain: nothing to scan: plain C is right with {wrapv.one_line([*CC, *flags])}")
            return 0
        plain = folds(tmp, flags, tmp / "plain.c")
        patterns = set().union(*plain.values()) if plain else set()
        if len(patterns) != 1:
            print(f"toolchain: plain C is wrong, but GCC does not say by which step: {sorted(patterns)}", file=sys.stderr)
            return 2
        bad = count = 0
        for path in files:
            found = folds(tmp, flags, path)
            if found is None:
                return 2
            count += 1
            for function, some in found.items():
                if some & patterns:
                    bad += 1
                    print(f"{path}: {function}")
        print(f"toolchain: scanned {count} files for {', '.join(patterns)}: {bad} functions to look at")
        return bad != 0


EMITTERS = {"ok": [], "ok-opt": ["-DOKLANG_OPTIMIZE"]}


def main():
    if sys.argv[1:2] == ["--scan"]:
        return scan(sys.argv[2:])
    parser = argparse.ArgumentParser()
    parser.add_argument("--strict", action="store_true", help="fail if the C compiler has the error with floats")
    parser.add_argument("--ok-c", default=ROOT / "src" / "ok.c", help="the source of the compiler")
    options = parser.parse_args()
    version = run(*CC, "--version").splitlines()[0]
    with tempfile.TemporaryDirectory(prefix="ok-test-") as folder:
        tmp = pathlib.Path(folder)
        for name, flags in EMITTERS.items():
            run(*CC, "-std=c11", "-O1", *flags, "-o", tmp / name, options.ok_c)
        return max(floats(tmp, version, options.strict), bounds(tmp, version))


if __name__ == "__main__":
    sys.exit(main())
