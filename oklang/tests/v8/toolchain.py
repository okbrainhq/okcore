#!/usr/bin/env python3
"""Whether this C compiler computes floats as C (Annex F) and OkLang say: python3 tests/v8/toolchain.py [--strict]

It looks for one error, found in Clang 23.1.5 (see K2c-NOTES.md): with -O1 and more, 0 divided by a converted integer, times something, is taken
for 0, although the integer can be 0 and the result then is a NaN. So trunc() of it does not stop the function, and
of two loops that compute the same, one can be right and one wrong. It needs no OkLang: four lines of C show it.

This prints a table for the C compiler ($CC, else cc): plain C, and the C of ok and ok-opt for the same expressions, at each level of optimization. What
is wrong says WRONG, and the last line says whether the compiler is affected. The exit status is 0 all the same if only this known
error is there, because a gate for ok is not one for the C compiler. It is 1

  - if plain C is right, but the C of ok is not: then it would be an error of ok,
  - if there is another wrong result than this one: 0 in the place of a NaN, and what follows from it,
  - with --strict, if the compiler is affected. The freeze of v0.8 needs that.

The C that ok gives is not changed to get around this.
"""
import argparse
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--strict", action="store_true", help="fail if the C compiler has the error")
    options = parser.parse_args()
    version = run(*CC, "--version").splitlines()[0]
    results = {}  # (line, mode) -> right, known
    with tempfile.TemporaryDirectory(prefix="ok-test-") as folder:
        tmp = pathlib.Path(folder)
        (tmp / "nan.ok").write_text(SOURCE)
        (tmp / "plain.c").write_text(PLAIN)
        (tmp / "main.c").write_text(MAIN)
        for name, flags in ("ok", []), ("ok-opt", ["-DOKLANG_OPTIMIZE"]):
            run(*CC, "-std=c11", "-O1", *flags, "-o", tmp / name, ROOT / "src" / "ok.c")
            (tmp / "nan.h").write_text(run(tmp / name, "header", tmp / "nan.ok"))
            (tmp / "nan.c").write_text(run(tmp / name, "emit", tmp / "nan.ok"))
            for mode in MODES:
                for part in "plain", "nan", "main":
                    run(*CC, *FLAGS, *mode, "-DOK_NO_MAIN", "-I", tmp, "-c", "-o", tmp / f"{part}.o", tmp / f"{part}.c")
                run(*CC, *mode, "-o", tmp / "main", tmp / "plain.o", tmp / "nan.o", tmp / "main.o", "-lm")
                for line in run(tmp / "main", "0").splitlines():
                    what, right, known = line.split("|")
                    results[what.replace("ok:", f"{name}:"), " ".join(mode[:1] + ["sanitized"] * (len(mode) > 1))] = right == "1", known == "1"
    modes = list(dict.fromkeys(m for _, m in results))
    print(f"toolchain: {version}: 0 / n * 0.1 for n = 0 is a NaN, and trunc of it a runtime error")
    print(f"  {'':34}" + "".join(f"{m:>14}" for m in modes))
    for what in dict.fromkeys(w for w, _ in results):
        print(f"  {what:34}" + "".join(f"{'right' if results[what, m][0] else 'WRONG':>14}" for m in modes))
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
              f"Programs that can divide 0 by 0 are not safe with it{'' if options.strict else '; that is no failure of ok, so this does not fail'}.")
        return 1 if options.strict else 0
    print("toolchain: not affected")
    return 0


if __name__ == "__main__":
    sys.exit(main())
