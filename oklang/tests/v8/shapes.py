#!/usr/bin/env python3
"""7,484 small functions around a test for an empty buffer, with every C compiler option that matters: python3 tests/v8/shapes.py (make fuzz)

These are the two sets of the review of GCC PR 126313 (K2d-NOTES.md): every first statement with every index and every use of it, and with loops.
The C of ok and ok-opt is built with $CC, else cc, and each function is called 500 times (0 to 4 elements, i and j from -3 to 6). Status,
result and all memory around the buffer must be those of the same C with -O0. gcc_bounds.py has a part of them and a model.

  - as it is emitted, with the options that do what its block does (wrapv.py) and no block, and with both, no function may be wrong,
  - with neither, some must be wrong with -O2 and -O3 if this compiler builds plain C wrongly, and none if not.

  --dir DIR       where the files go; build/fuzz-shapes if omitted
"""
import argparse
import concurrent.futures
import itertools
import os
import pathlib
import shlex
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
import wrapv

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
CC = wrapv.bare(shlex.split(os.environ.get("CC", "cc")))
BASE = ["-std=c11", "-ffp-contract=off", "-DOK_NO_MAIN", "-w"]
LANES = {"the block alone": ([], ["-O1", "-O2", "-O3", "-Os", "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all"]),
         "the flags alone": ([wrapv.OFF, *wrapv.FLAGS], ["-O2", "-O3", "-Os"]), "both": (wrapv.FLAGS, ["-O2", "-O3", "-Os"]), "neither": ([wrapv.OFF], ["-O1", "-O2", "-O3", "-Os"])}
FILE = 250  # functions in a file; the limit is 256

PRE1 = [
    ("none", ""),
    ("slice1..len", "sink(x[1..len(x)]);"),
    ("slice2..len", "sink(x[2..len(x)]);"),
    ("slice0..1", "sink(x[0..1]);"),
    ("slice0..2", "sink(x[0..2]);"),
    ("slice i..len", "sink(x[i..len(x)]);"),
    ("slice 0..i", "sink(x[0..i]);"),
    ("slice i..j", "sink(x[i..j]);"),
    ("slice j..len", "sink(x[j..len(x)]);"),
    ("dead load x[0]", "let p = x[0];"),
    ("dead load x[i]", "let p = x[i];"),
    ("dead load x[len-1]", "let p = x[len(x) - 1];"),
    ("live load x[0]", "var acc = x[0];"),
    ("store x[0]", "x[0] = 8;"),
    ("user test len<1", "if len(x) < 1 { return -1; }"),
    ("user test i<0", "if i < 0 { return -1; }"),
    ("slice y 1..len", "sink(y[1..len(y)]);"),
    ("dead load y[0]", "let p = y[0];"),
]
IDX1 = [
    "clamp(1, 0, len(x) - 1)",
    "clamp(0, 0, len(x) - 1)",
    "clamp(2, 0, len(x) - 1)",
    "clamp(i, 0, len(x) - 1)",
    "clamp(i, 0, len(x) - 2)",
    "clamp(i, 1, len(x) - 1)",
    "clamp(i, j, len(x) - 1)",
    "clamp(i, 0, j)",
    "min(1, len(x) - 1)",
    "min(2, len(x) - 1)",
    "min(i, len(x) - 1)",
    "min(len(x) - 1, 1)",
    "max(0, len(x) - 2)",
    "max(len(x) - 2, 0)",
    "max(i, 0)",
    "min(max(i, 0), len(x) - 1)",
    "max(min(i, len(x) - 1), 0)",
    "len(x) - 1",
    "len(x) - 2",
    "len(x) / 2",
    "(len(x) - 1) / 2",
    "i - 1",
    "i + 1",
    "j - i",
    "min(i, j)",
    "max(i, j) - 1",
    "i % len(x)",
    "i",
    "1",
    "len(x) - 1 - i",
    "min(i, len(y) - 1)",
    "len(y) - 1",
    "clamp(i, 0, len(y) - 1)",
]
ACC1 = [
    ("store", "x[{e}] = 9; return 0;"),
    ("load", "return x[{e}];"),
    ("slice e..len", "sink(x[{e}..len(x)]); return 0;"),
    ("slice 0..e", "sink(x[0..{e}]); return 0;"),
    ("let store twice", "let e = {e}; x[e] = 9; x[e] = 7; return e;"),
    ("slice then index", "let e = {e}; sink(x[e..len(x)]); x[e] = 9; return e;"),
]
LOOPS1 = [
    "for k in 0..len(x) { x[k] = 1; } return 0;",
    "for k in i..j { x[k] = 1; } return 0;",
    "for k in 0..i { x[k] = 1; } return 0;",
    "for k in i..len(x) { x[k] = 1; } return 0;",
    "for k in 1..len(x) { x[k - 1] = x[k]; } return 0;",
    "for k in 0..len(x) - 1 { x[k] = x[k + 1]; } return 0;",
    "for k in 0..i { x[k + j] = 1; } return 0;",
    "for k in 0..i { x[j - k] = 1; } return 0;",
    "for k in 0..i { x[clamp(k, 0, len(x) - 1)] = 1; } return 0;",
    "for k in 0..i { x[min(k, len(x) - 1)] = 1; } return 0;",
    "for k in 0..min(i, len(x)) { x[k] = 1; } return 0;",
    "for k in max(i, 0)..min(j, len(x)) { x[k] = 1; } return 0;",
    "for k in 0..i step 2 { x[k] = 1; x[k + 1] = 2; } return 0;",
    "for k in 0..len(x) step 2 { x[k] = 1; x[k + 1] = 2; } return 0;",
    "for k in i..j step 2 { x[k] = 1; } return 0;",
    "for k in 0..i { x[k * 2] = 1; } return 0;",
    "for k in 0..i { x[k] = y[k]; } return 0;",
    "for k in 0..len(y) { x[k] = y[k]; } return 0;",
    "for k in 0..len(x) { x[k] = y[k + i]; } return 0;",
    "for k in 0..i { x[k + j] = y[k]; } return 0;",
    "var s = 0; for k in 0..i { s = s + x[k]; } return s;",
    "var s = 0; for k in i..j { s = s + x[k] + y[k]; } return s;",
    "var s = 0; for k in 0..len(x) - 1 { s = s + x[k + 1]; } return s;",
    "var s = 0; for k in 0..i { for m in 0..j { s = s + x[k + m]; } } return s;",
    "for k in 0..i { for m in 0..j { x[k * j + m] = 1; } } return 0;",
    "for k in 0..i { for m in k..j { x[m] = 2; } } return 0;",
    "let n = len(x) - 1; for k in 0..n { x[k] = x[n]; } return n;",
    "let n = min(i, len(x)); for k in 0..n { x[k] = 3; } return n;",
    "let n = clamp(i, 0, len(x)); for k in 0..n { x[k] = 3; } return n;",
    "let a = x[i..len(x)]; for k in 0..len(a) { a[k] = 4; } return 0;",
    "let a = x[i..j]; for k in 0..len(a) { a[k] = 4; } return len(a);",
    "let a = x[1..len(x)]; for k in 0..j { a[k] = 4; } return 0;",
    "let a = x[i..j]; a[clamp(1, 0, len(a) - 1)] = 5; return 0;",
    "let a = x[i..j]; a[min(1, len(a) - 1)] = 5; return 0;",
    "let a = x[i..j]; a[len(a) - 1] = 5; return 0;",
    "fill(x[i..j], 6); return 0;",
    "copy(x[i..j], y[0..j - i]); return 0;",
    "copy(x[0..i], y[j..j + i]); return 0;",
]

PRE2 = ["sink(x[1..len(x)]);", "sink(x[0..1]);", "let p = x[0];", "sink(x[1..i]);", "sink(x[i..len(x)]);", "sink(x[0..i]);", "x[0] = 8;",
       "if len(x) < 1 { return -1; }", "sink(y[1..len(y)]);", "sink(x[2..len(x)]);", "sink(x[0..2]);", "let p = x[1];", ""]
IDX2 = ["(len(x) - 1) % 2", "min(len(x), 2) - 1", "clamp(len(x) - 1, 0, 1)", "min(1, len(x) - 1) + 0", "if len(x) > 1 then 1 else len(x) - 1",
       "min(i - 1, 1)", "min(i, 1)", "clamp(i, 0, 1)", "min(len(x) - i - 1, 1)", "min(len(x) - 1, 1) * 1", "(len(x) - 1) / len(x)", "min(len(x) - 2, 1)",
       "min(len(x) - 1, 2)", "min(len(x) - 2, 2)", "clamp(2, 1, len(x) - 1)", "clamp(1, 1, len(x) - 1)", "min(len(y) - 1, 1)", "min(j, 1)", "1 - min(len(x) - 1, 1)",
       "min(1, len(x) - 1) - min(1, len(x) - 1)", "max(min(len(x) - 1, 1), 0)", "min(max(len(x) - 1, 0), 1)", "len(x) - len(x)", "min(len(x) - 1, i)"]
ACC2 = ["x[{e}] = 9; return 0;", "return x[{e}];", "sink(x[{e}..len(x)]); return 0;", "sink(x[{e}..i]); return 0;", "sink(x[0..{e}]); return 0;",
       "let e = {e}; if e < 0 {{ return -2; }} x[e] = 9; return e;", "for k in 0..j {{ x[{e}] = k; }} return 0;", "var s = 0; for k in 0..j {{ s = s + x[{e}]; }} return s;",
       "for k in 0..len(x) {{ x[{e}] = x[k]; }} return 0;", "for k in {e}..len(x) {{ x[k] = 1; }} return 0;", "for k in 0..len(x) {{ for m in 0..2 {{ x[min(m, {e})] = 1; }} }} return 0;"]
LOOPS2 = ["for k in 0..len(x) { x[min(k, 1)] = 1; } return 0;", "for k in 0..len(x) { x[clamp(k, 0, 1)] = 1; } return 0;", "for k in 0..i { x[min(k, 1)] = 1; } return 0;",
         "for k in 0..len(x) { for m in 0..2 { x[min(m, len(x) - 1)] = 1; } } return 0;", "for k in 0..i { for m in 0..len(x) { x[min(m, 1) + k] = 1; } } return 0;",
         "for k in 1..len(x) { x[min(k - 1, 1)] = x[k]; } return 0;", "for k in 0..min(len(x) - 1, 1) { x[k + 1] = 2; } return 0;", "for k in min(len(x) - 1, 1)..len(x) { x[k] = 2; } return 0;",
         "for k in 0..len(x) step 2 { x[min(k, 1)] = 3; } return 0;", "for k in 0..2 { x[min(k, len(x) - 1)] = 3; } return 0;", "for k in 0..2 { x[clamp(k, 0, len(x) - 1)] = 3; } return 0;",
         "for k in 0..i { for m in 0..2 { x[k + min(m, len(x) - 1)] = 4; } } return 0;", "for k in 0..len(x) { x[k] = y[min(k, 1)]; } return 0;", "for k in 0..len(y) { x[min(k, 1)] = y[k]; } return 0;"]


def first_set():
    out = []
    for (name, pre), e, (_, use) in itertools.product(PRE1, IDX1, ACC1):
        if "y" in e and "y" not in pre and name != "none":
            continue  # the second buffer only with a test of it, or alone
        body = f"{pre} {use.format(e=e)}".strip()
        if "var acc" in pre:
            body = f"{pre} return x[{e}] + acc;" if use.startswith("return x[") else body.replace("return 0;", "return acc;").replace("return e;", "return e + acc;")
        out.append(body)
    for (_, pre), loop in itertools.product(PRE1, LOOPS1):
        out.append(f"{pre} {loop.replace('return 0;', 'return acc;') if 'var acc' in pre else loop}".strip())
    return out


def second_set():
    return [f"{pre} {use.format(e=e)}".strip() for pre, e, use in itertools.product(PRE2, IDX2, ACC2)] + [f"{pre} {loop}".strip() for pre, loop in itertools.product(PRE2, LOOPS2)]


HARNESS = r"""
#include HDR
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef int (*fn_t)(uint8_t *, int64_t, const uint8_t *, int64_t, int64_t, int64_t, int64_t *);
static fn_t volatile table[] = { TABLE };
static uint8_t mem[128], ymem[64];
static volatile int current;
static void crash(int s) { char b[64]; int n = snprintf(b, sizeof b, "CRASH f%d\n", current); (void)s; if (write(1, b, n)) {} _exit(9); }
int main(int argc, char **argv) {
    int from = argc > 1 ? atoi(argv[1]) : 0, detail = argc > 2;
    signal(SIGSEGV, crash); signal(SIGBUS, crash); signal(SIGFPE, crash); signal(SIGILL, crash); signal(SIGABRT, crash);
    for (int k = from; k < (int)(sizeof table / sizeof *table); k++) {
        current = FIRST + k;
        uint64_t h = 1469598103934665603u;
        for (int n = 0; n <= 4; n++) for (int i = -3; i <= 6; i++) for (int j = -3; j <= 6; j++) {
            const int m = (n + 2) % 5;
            memset(mem, 0x55, sizeof mem); memset(ymem, 0x33, sizeof ymem);
            for (int b = 0; b < n; b++) mem[48 + b] = (uint8_t)(10 + b);
            for (int b = 0; b < m; b++) ymem[16 + b] = (uint8_t)(20 + b);
            volatile int64_t vn = n, vm = m, vi = i, vj = j;
            int64_t out = -777;
            const int st = table[k](mem + 48, vn, ymem + 16, vm, vi, vj, &out);
            int outside = 0;
            for (int b = 0; b < (int)sizeof mem; b++) if (b < 48 || b >= 48 + n) outside |= mem[b] != 0x55;
            h = (h ^ (uint64_t)st) * 1099511628211u; h = (h ^ (uint64_t)out) * 1099511628211u; h = (h ^ (uint64_t)outside) * 1099511628211u;
            for (int b = 0; b < n; b++) h = (h ^ mem[48 + b]) * 1099511628211u;
            if (detail) printf("f%d n=%d i=%d j=%d status=%d out=%lld%s\n", FIRST + k, n, i, j, st, (long long)out, outside ? " WROTE-OUTSIDE" : "");
        }
        if (detail) return 0;
        printf("f%d %016llx\n", FIRST + k, (unsigned long long)h);
        fflush(stdout);
    }
    return 0;
}
"""


def run(*argv):
    return subprocess.run([str(a) for a in argv], capture_output=True, text=True, timeout=600)


def compiled(*argv):
    r = run(*CC, *argv)
    if r.returncode != 0:
        sys.exit(f"shapes: {wrapv.one_line([*CC, *argv])}\n{r.stderr[:3000]}")


def called(binary, first, count):
    """The function's number -> a hash of all that its calls did, or CRASH."""
    got, start = {}, 0
    while start < count:
        r = run(binary, start)
        crashed = None
        for line in r.stdout.splitlines():
            a, b = line.split()
            if a == "CRASH":
                crashed = int(b[1:])
                got[crashed] = a
            else:
                got[int(a[1:])] = b
        if crashed is None:
            if r.returncode != 0:
                sys.exit(f"shapes: {binary}: {r.returncode}\n{r.stderr[:3000]}")
            break
        start = crashed - first + 1
    return got


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", default="build/fuzz-shapes")
    options = parser.parse_args()
    folder = pathlib.Path(options.dir)
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    pool = concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 1)
    head = "fn sink(q: U8[]) { }\n"

    def valid(job):
        """Some loops over a slice in a 'let' are no OkLang: the compiler says which."""
        number, body = job
        path = folder / f"one{number}.ok"
        path.write_text(f"{head}fn f(x: mut U8[], y: U8[], i: Int, j: Int) -> Int {{ {body} }}\n")
        status = run(ROOT / "ok", "check", path).returncode
        path.unlink()
        return status == 0
    bodies = first_set() + second_set()
    bodies = [body for body, good in zip(bodies, pool.map(valid, enumerate(bodies))) if good]
    files = [range(at, min(at + FILE, len(bodies))) for at in range(0, len(bodies), FILE)]
    for c, numbers in enumerate(files):
        (folder / f"s{c}.ok").write_text(head + "".join(f"fn f{k}(x: mut U8[], y: U8[], i: Int, j: Int) -> Int {{ {bodies[k]} }}\n" for k in numbers))

    (folder / "plain.c").write_text(wrapv.PLAIN)
    (folder / "main.c").write_text("#include <stdint.h>\nint plain(int64_t n);\nint main(void) { volatile int64_t n = 0; return plain(n); }\n")
    affected = {}
    for mode in LANES["neither"][1]:
        compiled(mode, "-o", folder / "plain", folder / "plain.c", folder / "main.c")
        affected[mode] = run(folder / "plain").returncode != 3
    lanes = {name: lane for name, lane in LANES.items() if wrapv.takes_flags(CC) or not set(wrapv.FLAGS) & set(lane[0])}

    def one(job):
        """The functions that differ from -O0 in each build of a file."""
        ok, c = job
        numbers, work = files[c], folder / f"{ok}-{c}"
        work.mkdir()
        for command, name in ("emit", "s.c"), ("header", "s.h"):
            r = run(ROOT / ok, command, folder / f"s{c}.ok")
            if r.returncode != 0:
                sys.exit(f"shapes: {r.stderr}")
            (work / name).write_text(r.stdout)
        (work / "h.c").write_text(HARNESS.replace("HDR", '"s.h"', 1).replace("TABLE", ", ".join(f"ok_fn_f{k}" for k in numbers)).replace("FIRST", str(numbers[0])))

        def build(*flags):
            compiled(*flags, *BASE, "-I", work, "-o", work / "t", work / "s.c", work / "h.c")
            return called(work / "t", numbers[0], len(numbers))
        want = build("-O0")
        if set(want) != set(numbers) or "CRASH" in want.values():
            sys.exit(f"shapes: the C of {ok} with -O0 crashes")
        differ = {}
        for lane, (flags, modes) in lanes.items():
            for mode in modes:
                got = build(*mode.split(), *flags)
                differ[lane, mode] = [k for k in numbers if got.get(k) != want[k]]
        return ok, differ

    bad = {}
    for ok, differ in pool.map(one, itertools.product(("ok", "ok-opt"), range(len(files)))):
        for (lane, mode), some in differ.items():
            bad.setdefault((ok, lane, mode), []).extend(some)
    failed = False
    print(f"shapes: {len(bodies)} functions, 500 calls each, against -O0; plain C is {'wrong with ' + ', '.join(m for m, w in affected.items() if w) if any(affected.values()) else 'right'}")
    for (ok, lane, mode), some in bad.items():
        fine = not some
        if lane == "neither":
            fine = affected[mode] and mode == "-Os" or bool(some) == affected[mode]
        failed |= not fine
        print(f"  {ok:7} {lane:16} {mode:66} {len(some):4} functions differ{'' if fine else '  FAILED'}")
        for k in some[:3] if not fine else []:
            print(f"    {bodies[k]}")
    return failed


if __name__ == "__main__":
    sys.exit(main())
