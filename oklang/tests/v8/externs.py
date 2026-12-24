#!/usr/bin/env python3
"""Tests of functions and handles of C: 'extern fn', 'extern handle', 'extern handle const' and 'nullable' (L13), with src/ok.c: python3 tests/v8/externs.py

  - programs that must be refused, for every rule: what a signature can have, every way to store, return, compare or look into a handle, every conversion
    between two kinds of handles, and copies of states with a handle (condition K3a-1), with real programs (extern_cases.py); and those that must not,
  - signatures: every type of an 'extern fn' against every type that a function in C can have, as a parameter and as a result, the number and the order of
    parameters, and what cannot be bound at all. A wrong one stops the C compiler, in the emitted C and in the header, a right one does not; also for
    macOS. Handles in a view the same way,
  - an 'enum' as a parameter and as a result (test ask 4),
  - extern_host.c: what C gets and gives, for every type at its ends; that C is not entered when a test fails, which test comes first, and that the result and all
    memory are untouched then; NULL for every kind of handle and place; what C changes while a function runs, calls inside calls, and what L23 forbids,
  - externs.ok with externs.c: the functions of BreadMix's headers (bm_json_get, bm_file_pread, bm_db_to_gain, a bm_ctl_msg) against the same in C,
  - 'static inline' functions of a header (test ask 2): no second declaration in the C or in the header, no warning, C++, and no call left,
  - one file with only declarations in two programs that are linked together (test ask 3),
  - what is in the C, and what is in it only if a program needs it, limits, the guide, and changed programs.

Random programs with random functions are in random_externs.py. An accessor with the shape of GCC PR 126313 is in gcc_bounds.py. Everything runs for both
builds of the compiler; functions run in all modes of run.py, and with sanitizers also without the fast copies and without the narrow ones.

  --rounds N      how many changed programs there are; 60 if omitted
  --seed N        seed of these
"""
import argparse
import pathlib
import random
import re
import shutil
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
import views  # it makes the other directories importable
v8, base, buffer_fields = views.v8, views.base, views.buffer_fields
from run import CC, C_FLAGS, build, check, run
import extern_cases as cases
import guarded
import wrapv
sys.modules["fuzz"] = views.fuzz
import random_externs
sys.modules["fuzz"] = buffer_fields.other
CXX, STRICT, WARNINGS = views.CXX, views.STRICT, views.WARNINGS
IS_CLANG = "clang" in run(*CC, "--version").stdout


class Tests(views.Tests):
    def errors(self):
        for line, at, message in cases.DECLARATIONS:
            self.refused(self.program({"root": line + cases.F}), at if isinstance(at, str) else f"1:{at}", message, line)
        for statement, at, message in cases.STATEMENTS:
            self.refused(self.program({"root": cases.HEAD + statement + "\n}"}), f"{cases.FUNCTION_LINE}:{at}", message, statement)
        for statement, at, message in cases.NOT_PLAIN:
            self.refused(self.program({"root": cases.NOT_PLAIN_HEAD + cases.NOT_PLAIN_FUNCTION + statement + "\n}"}), f"4:{at}", message, statement)
        # Files: a handle and a function of C are of the program, and only what a file names is visible in it.
        a = "extern handle h; extern handle const c; extern fn g(x: h);"
        alone = "expected 'fn' but found end of file; a file needs at least one function"
        for files, at, message in [
                ({"root": "use a;\nfn f(x: h) { g(x); } extern handle h;", "a": a}, "2:36", "handle 'h' is already declared in module 'a'"), ({"root": "use a;\nextern fn g(); fn f() { }", "a": a}, "2:11", "function 'g' is already defined in module 'a'"),
                ({"root": "use a;\nuse b;\nfn f() { }", "a": a, "b": "extern handle const h;"}, "b:1:21", "handle 'h' is already declared in module 'a'"), ({"root": "use b;\nfn f(x: h) { }", "b": "use a;", "a": a}, "b:1:7", "expected 'fn' but found end of file"),
                ({"root": "use b;\nfn f(x: h) { }", "b": "use a;\nfn k() { }", "a": a}, "2:9", "handle 'h' is in module 'a'; to name it here, add: use a;"), ({"root": "use b;\nfn f(x: nullable h) { }", "b": "use a;\nfn k() { }", "a": a}, "2:18", "handle 'h' is in module 'a'"),
                ({"root": "use b;\nextern fn f(x: h); fn k2() { }", "b": "use a;\nfn k() { }", "a": a}, "2:16", "handle 'h' is in module 'a'"), ({"root": "use b;\nfn f() { g(); }", "b": "use a;\nfn k() { }", "a": a}, "2:10", "function 'g' is in module 'a'"),
                ({"root": "use b;\nstate S { x: h } fn f() { }", "b": "use a;\nfn k() { }", "a": a}, "2:14", "handle 'h' is in module 'a'"), ({"root": "use a;\nstate S as h { x: U8 } fn f() { }", "a": a}, "2:12", "'h' of C is the handle 'h' already"),
                ({"root": "use b;\nextern fn g(x: S); fn f() { }", "b": "use a;\nfn k() { }", "a": "state S { x: U8 } record R { x: Int }"}, "2:16", "state 'S' is in module 'a'; to name it here, add: use a;"), ({"root": "use b;\nextern fn g(x: mut S[] len n, n: Size); fn f() { }", "b": "use a;\nfn k() { }", "a": "state S { x: U8 } record R { x: Int }"}, "2:20", "state 'S' is in module 'a'"),
                ({"root": "use b;\nextern fn g(x: R); fn f() { }", "b": "use a;\nfn k() { }", "a": "state S { x: U8 } record R { x: Int }"}, "2:16", "record 'R' is in module 'a'; to name it here, add: use a;"),
                # a file that is given to ok has a function of its own: one with only declarations is there for 'use'
                ({"root": a}, f"1:{len(a) + 1}", alone + ", and those of C are not its own; one with only declarations is there for 'use'"), ({"root": "extern handle h;"}, "1:17", alone + "\n"), ({"root": "use a;", "a": a}, "1:7", "expected 'fn' but found end of file\n")]:
            self.refused(self.program(files), at, message.replace("\n", ""), files)
        for text in "extern fn g();\nfn f() { }", "extern handle h;\nfn f() { }":
            r = self.compiler("check-v1", self.program({"root": text}))
            check(r.returncode == 1 and "expected 'fn' but found 'extern'" in r.stderr, f"in v0.1: {text}\n{r.stderr}")

    def valid(self):
        for source, signature in cases.VALID + [(cases.HEAD + "}", None), (cases.NOT_PLAIN_HEAD + cases.NOT_PLAIN_FUNCTION + cases.STILL_FINE + "\n}", None)]:
            path = self.program({"valid": source})
            r = self.compiler("check", path)
            check(r.returncode == 0 and r.stderr == "" and (signature is None or r.stdout == signature + "\n"), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            for command in "emit", "header":
                check(self.compiler(command, path).returncode == 0, f"{command}: {source!r}")
        path = self.program({"root": "use a;\nuse b;\nstate T { s: S, k: h }\nfn f(t: T, x: nullable h) -> Int { via(x); let y: h = x; return find(y) + find(t.k) + N; }",
                             "a": 'include "t.h";\nextern handle h;\nextern const N = 3;\nextern fn find(x: h) -> I32;', "b": "use a;\nstate S { x: nullable h }\nfn via(x: nullable h) { if not is_null(x) { drop find(x); } }"})
        (self.tmp / "t.h").write_text("#pragma once\ntypedef struct h h;\nenum { N = 3 };\nint find(h *x);\n")
        self.generate(path)
        self.compile_module("root", ["-O2"], *WARNINGS)

    # ---------------------------------------------------------------- the C compiler and the signatures

    def write_signatures(self, header, functions):
        """A program with these functions of C: (the rest of an 'extern fn')."""
        (self.tmp / "t.h").write_text(cases.IN_HEADER + header + cases.END_HEADER)
        self.generate(self.program({"sig": cases.IN_PROGRAM + "".join(f"extern fn {f};\n" for f in functions) + "fn root() { }\n"}))

    def compilers(self):
        """(name, command) of what looks at the C and at the header."""
        every = "-ferror-limit=0" if IS_CLANG else "-fmax-errors=0"
        return [("the C", [*CC, "-std=c11", every, "-DOK_NO_MAIN", "-I", self.tmp, "-fsyntax-only", self.tmp / "sig.gen.c"]), ("the header", [*CC, "-std=c11", every, "-I", self.tmp, "-fsyntax-only", "-x", "c", self.tmp / "sig.h"])]

    def macos(self):
        if not shutil.which("clang"):
            return []
        return [(f"the header for {target}", ["clang", f"--target={target}", "-std=c11", "-ffreestanding", "-ferror-limit=0", "-I", self.tmp, "-fsyntax-only", "-x", "c", self.tmp / "sig.h"]) for target in ("arm64-apple-macos13", "x86_64-apple-macos13")]

    def signatures(self):
        """Every type against every other one."""
        ok_types = {**cases.VALUES, **cases.POINTERS}
        c_types = [*dict.fromkeys([*ok_types.values(), *cases.OTHER_TYPES])]

        def same(c, kind):
            for a, b in cases.ALSO.items():
                c = re.sub(rf"\b{a}\b", b, c)
            for a, b in sorted(cases.SAME[kind].items(), key=lambda x: -len(x[0])):
                c = re.sub(rf"(?<!\w){a}(?!\w)", f"_{b}", c)
            return re.sub(r"\bro\b", "h", c)
        rows = []  # ('extern fn' without its name, the declaration in C with @, {kind: whether it fits})
        for t, c in ok_types.items():
            for i, other in enumerate(c_types):
                fit = {kind: same(c, kind) == same(other, kind) for kind in cases.SAME}
                more = (", n: Size", ", size_t") if t.endswith(" len n") else ("", "")
                rows.append((f"(a: {t}{more[0]})", f"void @(T{i} a{more[1]});", fit))
                if t in cases.VALUES:
                    rows.append((f"() -> {t}", f"T{i} @(void);", fit))
        types = "".join(f"typedef {c.replace('(*)', f'(*T{i})')}{'' if '(*)' in c else f' T{i}'};\n" for i, c in enumerate(c_types))
        size, right = 200, 0
        for start in range(0, len(rows), size):
            part = rows[start:start + size]
            write = lambda some: self.write_signatures(types + "".join(c.replace("@", f"g{i}") + "\n" for i, (_, c, _) in some), [f"g{i}{text}" for i, (text, _, _) in some])
            write(list(enumerate(part)))
            for what, argv in self.compilers() + self.macos():
                kind = "macos" if "macos" in what else "64"
                r = run(*argv)
                named = {int(n) for n in re.findall(r"error: static assertion failed.*?another type in C: extern fn g(\d+)\(", r.stderr)}
                wrong = {i for i, row in enumerate(part) if not row[2][kind]}
                odd = [(part[i][0], part[i][1].replace("@", "f"), c_types[int(re.search(r"T(\d+)", part[i][1])[1])]) for i in named ^ wrong]
                check(not odd and len(re.findall(r"\berror: ", r.stderr)) == len(wrong), f"{what}: accepted or refused wrongly: {odd[:5]}\n{'' if odd else r.stderr[:1500]}")
            some = [(i, row) for i, row in enumerate(part) if row[2]["64"]]
            right += len(some)
            if some:
                write(some)
                self.clean("sig", f"the right signatures from {start} on")
        check(right > 100, f"only {right} right signatures")
        print(f"{self.name()}: {len(rows)} signatures with one type in OkLang and one in C, {right} of them right, in the C, in the header and for macOS")

    def clean(self, name, about):
        """No warning from any compiler, in the C, in the header and in C++."""
        for argv in ([*CC, *STRICT, *WARNINGS, "-Wcast-qual", "-Wstrict-prototypes", "-Wmissing-prototypes", "-Wundef", "-DOK_NO_MAIN", "-I", self.tmp, "-I", HERE, "-c", "-o", self.tmp / "clean.o", self.tmp / f"{name}.gen.c"],
                     [*CC, *STRICT, "-Wundef", "-Wstrict-prototypes", "-I", self.tmp, "-I", HERE, "-fsyntax-only", "-x", "c", self.tmp / f"{name}.h"],
                     [CXX, "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-I", self.tmp, "-I", HERE, "-fsyntax-only", "-x", "c++", self.tmp / f"{name}.h"]):
            if shutil.which(argv[0]):
                r = run(*argv)
                check(r.returncode == 0 and not r.stderr, f"a warning or an error: {about}\n{' '.join(map(str, argv))}\n{r.stderr[:1500]}")

    def functions(self):
        """Whole signatures that are right or wrong, and handles as members of a struct."""
        for header, text, message, cpp in cases.FUNCTIONS:
            self.write_signatures(header, [text])
            for what, argv in self.compilers() + self.macos():
                r = run(*argv)
                check(r.returncode == 0 if message is None else r.returncode != 0 and re.search(message, r.stderr), f"{what}: extern fn {text}\n  for {header}\n  want: {message or 'accepted'}\n  got:  {r.stderr[:1200] or 'accepted'}")
            if message is None and cpp is not None and "f()" not in header:
                self.clean("sig", f"extern fn {text} for {header}")
            if shutil.which(CXX) and cpp is not None:
                r = run(CXX, "-std=c++11", "-I", self.tmp, "-fsyntax-only", "-x", "c++", self.tmp / "sig.h")
                check((r.returncode != 0) == cpp, f"C++: extern fn {text}\n  for {header}\n  want: {'refused' if cpp else 'accepted'}\n{r.stderr[:1200]}")
        members = list(enumerate(cases.MEMBERS))
        (self.tmp / "t.h").write_text(cases.IN_HEADER + "".join(f"struct s{i} {{ int x; {c} }};\n" for i, (c, _, _) in members) + cases.END_HEADER)
        self.generate(self.program({"sig": cases.IN_PROGRAM + "".join(f"extern state s{i} {{ {t} }}\n" for i, (_, t, _) in members) + "fn root() { }\n"}))
        for what, argv in self.compilers():
            r = run(*argv)
            named = {int(n) for n in re.findall(r"member 'p' of struct s(\d+) has another type than in OkLang", r.stderr)}
            wrong = {i for i, (_, _, right) in members if not right}
            check(named == wrong, f"{what}: handles in a view: accepted or refused wrongly: {[cases.MEMBERS[i] for i in named ^ wrong][:5]}")
        (self.tmp / "t.h").write_text("typedef struct { int x; } known;\nint object;\n")
        for name, good in ("known", True), ("unknown", False), ("object", False):
            self.generate(self.program({"sig": f'include "t.h";\nextern handle {name};\nfn root() {{ }}\n'}))
            for what, argv in self.compilers():
                check((run(*argv).returncode == 0) == good, f"{what}: extern handle {name}")
        print(f"{self.name()}: {len(cases.FUNCTIONS)} whole signatures and {len(members)} handles in a view, {sum(m is not None for _, _, m, _ in cases.FUNCTIONS) + sum(not right for _, _, right in cases.MEMBERS)} of them wrong")

    def layout(self):
        """States with handles, where a pointer has 8 bytes and where it has 4: all C compilers here agree with ok about the layout."""
        (self.tmp / "t.h").write_text("#pragma once\n#include <stdint.h>\ntypedef struct h h;\ntypedef struct h ro;\nstruct seen { uint8_t a; const h *p; h *q; uint8_t b; };\nstruct made;\n")
        self.generate(self.program({"layout": 'include "t.h";\nextern handle h; extern handle const ro;\nextern state seen { q: nullable h, p: ro }\nstate In { a: U8, p: h, b: U8, q: nullable ro, c: U16 }\nstate made as made { a: U16, in: In[3], p: ro, s: seen, x: F64, q: h }\nfn f(m: made, i: In) { }\n'}))
        (self.tmp / "layout.c").write_text('#include "layout.h"\n#include <stddef.h>\nstruct in { uint8_t a; h *p; uint8_t b; const h *q; uint16_t c; };\nstruct all { uint16_t a; struct in in[3]; const h *p; struct seen s; double x; h *q; };\n#define SAME(a, b, f, g) _Static_assert(offsetof(a, f) == offsetof(b, g) && sizeof(((a *)0)->f) == sizeof(((b *)0)->g), #f)\n'
                                              "SAME(struct in, ok_st_In, p, f_p); SAME(struct in, ok_st_In, q, f_q); SAME(struct in, ok_st_In, c, f_c);\nSAME(struct all, struct made, in, in); SAME(struct all, struct made, p, p); SAME(struct all, struct made, s, s); SAME(struct all, struct made, q, q);\n"
                                              "_Static_assert(sizeof(struct in) == sizeof(ok_st_In) && sizeof(struct all) == sizeof(struct made), \"size\");\n")
        there = [("this compiler", CC, [])]
        if shutil.which("clang"):
            there += [(t, ["clang"], [f"--target={t}", "-ffreestanding"]) for t in ("arm64-apple-macos13", "x86_64-apple-macos13", "riscv32-unknown-elf", "mipsel-unknown-elf", "armv7a-none-eabihf")]
        for what, cc, flags in there:
            r = run(*cc, *flags, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", self.tmp, "-fsyntax-only", self.tmp / "layout.c")
            check(r.returncode == 0, f"{what}: the layout of states with handles\n{r.stderr[:1200]}")

    def enums(self):
        """Test ask 4: an enum like bm_param is a U32 for all compilers here, where it is an unsigned int; not with -fshort-enums."""
        header = "typedef enum param { GAIN, PAN, MANY = 200 } param;\ntypedef enum error { BAD = -5, FINE } error;\nparam next(param p);\nerror worse(error e, param p);\nstatic inline bool is_automatable(param p) { return p < MANY; }\n"
        right = ["next(p: U32) -> U32", "worse(e: I32, p: U32) -> I32", "is_automatable(p: U32) -> Bool"]
        self.write_signatures(header, right)
        self.clean("sig", "enums")
        targets = [["--target=" + t, "-ffreestanding"] for t in ("x86_64-unknown-linux-gnu", "x86_64-apple-macos13", "arm64-apple-macos13")]
        there = [("this compiler", CC, [])] + [(t[0], ["clang"], t) for t in targets if shutil.which("clang")]
        for functions, ok in (right, True), (["next(p: I32) -> U32"], False), (["next(p: U32) -> I32"], False), (["next(p: U8) -> U8"], False), (["worse(e: U32, p: U32) -> I32"], False), (["is_automatable(p: I32) -> Bool"], False):
            self.write_signatures(header, functions)
            for what, cc, flags in there:
                r = run(*cc, *flags, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", self.tmp, "-fsyntax-only", "-x", "c", self.tmp / "sig.h")
                check((r.returncode == 0) == ok and (ok or "another type in C" in r.stderr), f"{what}: enums as {functions}\n{r.stderr[:800]}")
        self.write_signatures(header, right[:1])
        r = run(*CC, "-std=c11", "-fshort-enums", "-I", self.tmp, "-fsyntax-only", "-x", "c", self.tmp / "sig.h")
        check(r.returncode != 0 and "another type in C: extern fn next" in r.stderr, f"an enum with 8 bits\n{r.stderr[:800]}")

    # ---------------------------------------------------------------- calls

    def program_in_c(self, name):
        """NAME.ok with NAME.c, in all modes and without fast or narrow copies. Gives the C."""
        text = self.generate(HERE / f"{name}.ok").read_text()
        check(not guarded.raw_arithmetic(text), f"{name}: arithmetic with an int32_t as it is: {guarded.raw_arithmetic(text)[:3]}")
        (self.tmp / f"{name}.h").rename(self.tmp / f"{name}.gen.h")
        for what, changed in [("", text)] + [(what, change(text)) for what, mark, change in (("without fast copies", guarded.LOOP, guarded.without_fast), ("without narrow copies", guarded.NARROW, guarded.not_narrow)) if mark in text]:
            (self.tmp / f"{name}.gen.c").write_text(changed)
            for mode in self.modes:
                build(*C_FLAGS, *mode, "-ffp-contract=off", "-DOK_NO_MAIN", "-I", self.tmp, "-I", HERE, "-o", self.tmp / name, HERE / f"{name}.c", self.tmp / f"{name}.gen.c")
                r = run(self.tmp / name)
                check(r.returncode == 0 and not r.stdout and not r.stderr, f"{name}.c {what} {mode}: {r.returncode}\n{r.stdout[:2000]}{r.stderr[:2000]}")
                if any("address" in flag for flag in mode) and name == "extern_host":  # what the language cannot see, a sanitizer does
                    for n in "12":
                        r = run(self.tmp / name, "moved", n)
                        check(r.returncode != 0 and "heap-use-after-free" in r.stderr and ("ok_fn_" in r.stderr or "xh_use" in r.stderr), f"memory that C frees during a call, {n}: {r.returncode}\n{r.stdout}{r.stderr[:1500]}")
        (self.tmp / f"{name}.gen.c").write_text(text)
        (self.tmp / f"{name}.h").write_text((self.tmp / f"{name}.gen.h").read_text())
        (self.tmp / name).unlink()
        return text

    def programs(self):
        for name in "extern_host", "externs":
            text, header = self.program_in_c(name), (self.tmp / f"{name}.gen.h").read_text()
            self.not_declared_again(name, text, header)
            (self.tmp / f"{name}.h").write_text(header.replace(f'#include "{name}.h"', f'#include "{HERE / name}.h"'))  # the two have one name
            (self.tmp / f"{name}.gen.c").write_text(text.replace(f'#include "{name}.h"', f'#include "{HERE / name}.h"'))
            self.clean(name, f"{name}.ok")

    def not_declared_again(self, name, text, header):
        """Test ask 2: a function of C is in the C where its type is compared and where it is called, and in no declaration."""
        source = re.sub(r"//.*", "", (HERE / f"{name}.ok").read_text())
        for f in re.findall(r"^extern fn (\w+)", source, re.M):
            calls = 0
            check(not re.search(rf"\bok_(fn|host)_{f}\b", text + header), f"{f} has a declaration of ok in the C or the header of {name}")
            for what, c in ("the C", text), ("the header", header):
                for line in re.sub(r'"[^"\n]*"', '""', c).splitlines():
                    if re.search(rf"\b{f}\b", line):
                        call = re.search(rf"(?:= |^ *|= ok_signed\(|\(uint8_t\)|\(uint64_t\))\({f}\)\(", line)
                        calls += bool(call)
                        check(re.match(rf"/\* extern fn {f}\(.*\*/$|OK_LAYOUT\(OK_IS_FUNCTION\({f}, ", line) or call and what == "the C", f"{f} in {what} of {name}: {line}")
                check(len(re.findall(rf"^OK_LAYOUT\(OK_IS_FUNCTION\({f}, ", c, re.M)) == 1, f"{f} is not compared once in {what} of {name}")
            check(calls == len(re.findall(rf"(?<!extern fn )\b{f}\(", source)) or calls > 1, f"{f}: {calls} calls in the C of {name}")

    def inline(self):
        """Test ask 2: 'static inline' functions of a header, called in a loop, too: no warning and no call left; not even with -O2."""
        (self.tmp / "in.h").write_text("""#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct node node;
struct node { const node *next; uint32_t bits; float gain; };
static inline uint32_t acc_bits(const node *n) { return n->bits; }
static inline const node *acc_next(const node *n) { return n->next; }
static inline float acc_gain(float db) { return db <= -60.0f ? 0.0f : db * 0.5f + 1.0f; }
static inline bool acc_is_on(uint32_t p) { return p == 1 || p == 7; }
static inline void acc_set(float *out, size_t n, float v) { for (size_t i = 0; i < n; i++) out[i] = v; }
static inline uint8_t acc_first(const uint8_t *x, size_t n) { return n > 0 ? x[0] : 0; }
#ifdef __cplusplus
}
#endif
""")
        source = """include "in.h";
extern handle const node;
extern fn acc_bits(n: node) -> U32;
extern fn acc_next(n: node) -> nullable node;
extern fn acc_gain(db: F32) -> F32;
extern fn acc_is_on(p: U32) -> Bool;
extern fn acc_set(out: mut F32[] len n, n: Size, v: F32);
extern fn acc_first(x: U8[] len n, n: Size) -> U8;
fn at(n: node, i: Int) -> Int { let m = acc_next(n); if is_null(m) { return acc_bits(n) + i; } return acc_bits(m); }
fn use(n: node, x: mut F32[], y: F32[], b: U8[]) -> Int {
    var count = 0;
    for i in 0..len(x) { x[i] = acc_gain(y[i]); }
    for i in 0..len(b) { if acc_is_on(b[i]) { count = count + 1; } }
    acc_set(x[0..min(len(x), 4)], 1.0);
    return count + at(n, 3) + acc_first(b);
}
"""
        self.generate(self.program({"inline": source}))
        self.clean("inline", "'static inline' functions")
        text = (self.tmp / "inline.gen.c").read_text()
        fast = re.search(r"^ *if \(ok_f\d+\) \{\n((?:.*\n)*?) *\} else \{", text, re.M)
        check(fast and "(acc_gain)(" in fast[1] and "return" not in fast[1], f"a loop with a function of the header has tests in it\n{fast and fast[1]}")
        for mode in "-O2", "-O3":
            for flags in [], wrapv.FLAGS if wrapv.takes_flags(CC) else []:
                build(*wrapv.bare(CC)[1:], *C_FLAGS, mode, *flags, "-ffp-contract=off", "-DOK_NO_MAIN", "-I", self.tmp, "-c", "-o", self.tmp / "inline.o", self.tmp / "inline.gen.c")
                r = run("nm", self.tmp / "inline.o")
                check(r.returncode == 0 and "ok_fn_use" in r.stdout and "acc_" not in r.stdout, f"{mode} {flags}: functions of the header are left\n{r.stdout}{r.stderr}")
        (self.tmp / "inline.cc").write_text('#include "inline.h"\nint main() { return 0; }\n')
        if shutil.which(CXX):
            r = run(CXX, "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-I", self.tmp, "-o", self.tmp / "inline.exe", self.tmp / "inline.cc")
            check(r.returncode == 0, f"the header in a C++ program\n{r.stderr[:1500]}")

    def two_programs(self):
        """Test ask 3: a file without a function of its own in two programs, which are emitted one by one and linked together."""
        (self.tmp / "lib.h").write_text("""#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct box box;
struct shared { uint32_t count; box *b; };
enum { STEP = 5 };
int32_t box_add(box *b, int32_t by);
const char *box_name(const box *b);
static inline uint32_t twice(uint32_t x) { return 2 * x; }
""")
        bindings = 'include "lib.h";\nextern const STEP = 5;\nextern handle box;\nextern state shared { count: U32, b: box }\nstate Own { x: I32, b: nullable box }\nconst TABLE: U8[3] = [1, 2, 3];\nextern fn box_add(b: box, by: I32) -> I32;\nextern fn twice(x: U32) -> U32;\n'
        roots = {"one": "use lib;\nfn one(s: mut shared) -> Int { s.count = twice(s.count); return box_add(s.b, STEP) + TABLE[0]; }\n", "two": "use lib;\nfn help(o: Own) -> Bool { return is_null(o.b); }\nfn two(s: shared, o: Own) -> Int { if help(o) { return -1; } return box_add(o.b, s.count) + TABLE[2]; }\n"}
        for name, text in roots.items():
            self.generate(self.program({name: text, "lib": bindings}))
        (self.tmp / "provider.c").write_text('#include "lib.h"\nstruct box { int32_t n; };\nint32_t box_add(box *b, int32_t by) { return b->n += by; }\nconst char *box_name(const box *b) { (void)b; return "box"; }\nbox the_box = { 10 };\n')
        (self.tmp / "driver.c").write_text('#include "one.h"\n#include "two.h"\nstruct box;\nextern box the_box;\nint main(void) {\n    struct shared s = { 4, &the_box };\n    ok_st_Own o = { 1, &the_box }, none = { 1, NULL };\n    int64_t a = 0, b = 0, c = 0;\n'
                                                "    return !(ok_fn_one(&s, &a) == 0 && a == 16 && s.count == 8 && ok_fn_two(&s, &o, &b) == 0 && b == 26 && ok_fn_two(&s, &none, &c) == 0 && c == -1);\n}\n")
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-DOK_NO_MAIN", "-I", self.tmp, "-o", self.tmp / "both", *(self.tmp / f for f in ("driver.c", "provider.c", "one.gen.c", "two.gen.c")))
            r = run(self.tmp / "both")
            check(r.returncode == 0, f"two programs with one file of declarations {mode}: {r.returncode}\n{r.stderr[:1000]}")
        for name, own in ("one", {"ok_fn_one"}), ("two", {"ok_fn_two", "ok_fn_help"}):
            build(*C_FLAGS, "-O0", "-DOK_NO_MAIN", "-I", self.tmp, "-c", "-o", self.tmp / f"{name}.o", self.tmp / f"{name}.gen.c")
            found = {line.split()[-1] for line in run("nm", "-g", "--defined-only", self.tmp / f"{name}.o").stdout.splitlines()}
            check(found == own, f"{name}.ok defines {found}")

    # ---------------------------------------------------------------- C

    def compiled_text(self):
        text, header = (self.emitted("extern handle h; extern handle const c; extern fn find(x: c, key: Text) -> nullable c; extern fn go();\nfn f(x: h) { }", command) for command in ("emit", "header"))
        for part in cases.HANDLE_C, cases.BINDING_C:
            check(part in text and part in header, f"the checks of handles and functions\n  want:\n{part}\n  got:\n{text}")
        check("    if (ok_v_x == NULL) return OK_HOST;\n    return OK_OK;\n}" in text and "int ok_fn_f(h *ok_v_x);" in header and "OK_HOST 8     /* a function of the C program failed, or there is a NULL where none can be */" in text, f"a parameter\n{text}")
        for params, statements, want in cases.TEXTS:
            text = self.emitted(cases.TEXT_HEAD + f"fn f({params}) {{ {statements} }}")
            part = text[text.rindex("int ok_fn_f("):]
            lines = [line.strip() for line in part[part.index("(void)ok_e;"):].splitlines()[1:]]
            names = [p.split(":")[0].strip() for p in params.split(",") if p]
            while lines and re.fullmatch(rf"\(void\)ok_[vpn]_({'|'.join(names)});", lines[0]):
                lines.pop(0)
            for p in params.split(", "):
                if re.fullmatch(r"\w+: [hc]", p):
                    check(lines.pop(0) == f"if (ok_v_{p[0]} == NULL) return OK_HOST;", f"the test of a parameter in {params}")
            lines = lines[:lines.index("return OK_OK;")]
            numbers = sorted({int(n) for line in lines for n in re.findall(r"\bok_t(\d+)", line)})
            lines = [re.sub(r"\bok_t(\d+)", lambda m: f"T{numbers.index(int(m[1])) + 1}", line) for line in lines]
            check(lines == want, f"the C of {params} | {statements}\n  want: {chr(10).join(want)}\n  got:  {chr(10).join(lines)}")
        # Nothing of this is in a program that does not use it.
        for source in "fn f(x: Int) -> Int { return x; }", 'include "t.h";\nextern state t { a: U8 }\nhost fn g(h: Host) -> Int;\nfn f(h: Host, x: t) -> Int { return g(h) + x.a; }', "state S { p: F32[] len n, n: I32 }\nfn f(s: S) -> Bool { return is_null(s.p); }":
            text = self.emitted(source) + self.emitted(source, "header")
            check(not re.search(r"OK_HANDLE|OK_IS_FUNCTION|ok_nothing|extern (fn|handle)|or there is a NULL", text), f"C for handles or functions of C in a program without one\n{text}")
        # The guard of a header is that of its interface.
        guards = {re.search(r"#ifndef (OK_H_\w+)", self.emitted(f"{text}\nfn f() {{ }}", "header"))[1] for text in ("", "extern handle h;", "extern handle const h;", "extern handle g;", "extern handle h; extern handle g;", "extern fn g();", "extern fn k();", "extern fn g() -> U8;", "extern fn g(x: U8);", "extern fn g(x: U8[3]);", "extern fn g(x: U8[4]);", "host fn g(x: Host);", "extern fn g(x: U8[] len n, n: Size);", "fn g() { }")}
        check(len(guards) == 14, f"{len(guards)} guards")
        # Two files that say two things about a handle; two that say the same, with the same function.
        (self.tmp / "t.h").write_text("#pragma once\ntypedef struct h h;\nvoid g(h *x);\nvoid k(const h *x);\n")
        for name, line in ("plain", "extern handle h; extern fn g(x: h);"), ("again", "extern handle h; extern fn g(x: h); state T { p: h }"), ("const", "extern handle const h; extern fn k(x: h); state U { p: h }"):
            self.generate(self.program({name: f'include "t.h";\n{line}\nfn {name}_f(x: h) {{ }}'}, name))
        for names, message in (("plain", "again"), None), (("plain", "const"), "another OkLang file says of the handle h that it is not a pointer to const"), (("const", "again"), "another OkLang file says of the handle h that it is a pointer to const"):
            (self.tmp / "both.c").write_text("".join(f'#include "{n}.h"\n' for n in names) + "int main(void) { return 0; }\n")
            r = run(*CC, *C_FLAGS, "-I", self.tmp, "-fsyntax-only", self.tmp / "both.c")
            check(r.returncode == 0 if message is None else r.returncode != 0 and message in r.stderr, f"the headers of {names}: {r.stderr[:500]}")
        # No command-line wrapper, and none of its text.
        for source, why in ("extern fn g();\nfn f(x: Int) -> Int { return x; }", "only native code has the C functions that the program calls"), ("extern handle h;\nfn f(x: nullable h) -> Bool { return is_null(x); }", "only native code can pass handles"):
            text = self.emitted(source)
            check(f"/* No command-line wrapper: {why}. */" in text and "int main(" not in text, f"the end of {source}\n{text[-300:]}")
        # What the statuses mean, and what the comments say about ok_out: a function of C has none.
        text = self.emitted("extern fn g(x: U8[] len n, n: U8); extern fn k(x: U8[3]);\nfn f(x: U8[]) -> Int { g(x); k(x); return 1; }")
        for part in "#define OK_INDEX 3    /* index or slice out of range, a buffer of another length than it must have, or a text without its 0 */\n", "#define OK_NARROW 4   /* value does not fit its type in C, or is not the bits of an F32 */\n":
            check(part in text, f"{part} is not in\n{text}")
        check("One without a result" not in text + self.emitted("extern fn g();\nfn f() -> Int { return 1; }", "header") and "One without a result" in self.emitted("extern fn g();\nfn f() { g(); }", "header"), "the comment about functions without a result")
        # What a C compiler could warn about: lengths and numbers of 32 bits against the ends of all types, and constants. The build has -Werror.
        types = ["U8", "I8", "U16", "I16", "U32", "I32", "U64", "I64", "Size"]
        c = dict(zip(types, "uint8_t int8_t uint16_t int16_t uint32_t int32_t uint64_t int64_t size_t".split()))
        (self.tmp / "w.h").write_text("#pragma once\n#include <stddef.h>\n#include <stdint.h>\ntypedef struct h h;\nh *some(void);\nvoid far(const float *x);\nvoid few(const float *x);\nvoid raw(const void *x);\n" + "".join(f"void n{t}(const float *x, {c[t]} n);\nvoid v{t}({c[t]} v);\n{c[t]} r{t}(void);\nvoid two{t}(const float *x, const float *y, {c[t]} n);\n" for t in types))
        source = 'include "w.h";\nextern handle h;\nextern fn some() -> h;\nextern fn far(x: F32[5000000000]);\nextern fn few(x: F32[2]); extern fn raw(x: Void[8]);\nstate S { x: F32[8], p: nullable h }\n' + "".join(f"extern fn n{t}(x: F32[] len n, n: {t}); extern fn v{t}(v: {t}); extern fn r{t}() -> {t}; extern fn two{t}(x: F32[] len n, y: F32[] len n, n: {t});\n" for t in types)
        source += "fn f(s: S, x: F32[], i: Int, z: nullable h) {\n    let n = i & 7; let m = clamp(i, 0, 70000); let w = clamp(i, -5, 5000000000); far(x); far(x[0..n]); far(x[n..m]); far(s.x[0..3]); few(s.x); few(s.x[1..4]); few(s.x[0..2]); few(s.x[2..3]); few(x[1..3]); raw(s.x[1..4]); raw(s.x[5..6]); raw(s.x[0..2]); let g: h = some(); let k: nullable h = g; if is_null(k) or is_null(z) { return; }\n"
        source += "".join(f"    n{t}(x); n{t}(x[0..n]); n{t}(x[0..m]); n{t}(x[n..m]); n{t}(x[0..w]); n{t}(s.x); n{t}(s.x[1..3]); two{t}(x, x); two{t}(x, s.x); two{t}(s.x, s.x[0..7]); two{t}(s.x[1..3], s.x[2..4]); two{t}(x[0..2], s.x[2..4]); two{t}(s.x[2..4], x[1..n]); two{t}(x[0..n], x[1..n]); two{t}(x[0..n], x[0..n]); v{t}(n); v{t}(m); v{t}(w); v{t}(i); v{t}(5000000000); v{t}(-1); v{t}(0); v{t}(r{t}()); if r{t}() > 4294967295 or r{t}() < -2147483649 or r{t}() == n or r{t}() >= 0 {{ return; }}\n" for t in types) + "}\n"
        self.generate(self.program({"warn": source}))
        for level in "-O0", "-O2", "-O3":
            self.compile_module("warn", [level], "-I", self.tmp, *WARNINGS)
        # The rules of preflights do not change: a call may change every field, and no length and no name.
        text = self.emitted(cases.TEXT_HEAD + "state R { k: I32, p: h }\nfn f(r: mut R, x: mut F32[]) { let n = r.k; for i in 0..n { use(r.p); x[i] = f32(r.k); } }")
        part = text[text.rindex("int ok_fn_f("):]
        fast = re.search(r"if \(ok_f\d+\) \{\n((?:.*\n)*?)    \} else \{", part[part.index("bool ok_f"):].split("}\n", 1)[1])
        check(fast and re.search(r"\(use\)\(ok_t\d+\);\n *const int32_t ok_t\d+ = ok_p_r->f_k;", fast[1]), f"a field after a call in a loop\n{part}")

    def limits(self):
        def answer(source, ok, message, about):
            r = self.compiler("check", self.program({"root": source}))
            check((r.returncode == 0) == ok and (ok or message in r.stderr) and r.stderr.count("\n") == (not ok), f"{about}\n{r.stderr[:300]}")
        f = "fn f() { }\n"
        for n, ok in (255, True), (256, False):
            answer("".join(f"extern fn g{i}();\n" for i in range(n)) + f, ok, "more than 256 functions", f"{n} functions of C and one more")
        for n, ok in (256, True), (257, False):
            answer("".join(f"extern handle h{i};\n" for i in range(n)) + f, ok, "more than 256 records, states and handles", f"{n} handles")
        answer("extern handle h;\n" + "".join(f"extern state S{i} {{ a: U8 }}\n" for i in range(256)) + f, False, "more than 256 records and states", "a handle and 256 states")
        params = lambda n: ", ".join(f"x{i}: U8" for i in range(n))
        answer(f"extern fn g({params(32)});\nfn f() {{ g({', '.join('1' * 32)}); }}", True, "", "32 parameters")
        answer(f"extern fn g({params(31)}, y: U8[] len n, n: Size);\n{f}", False, "more than 32 parameters", "31, a buffer and its length")
        answer(f"extern fn g({params(30)}, y: U8[] len n, n: Size);\nfn f(b: U8[]) {{ g({', '.join('1' * 30)}, b); }}", True, "", "30, a buffer and its length")
        for n, ok in (2**60 - 1, True), (2**60, False):
            answer(f"extern fn g(x: F64[{n}]);\n{f}", ok, "a buffer cannot have so many elements", f"at least {n} numbers")
        (self.tmp / "t.h").write_text(f"#pragma once\n#include <stdint.h>\nstatic inline void g({', '.join(f'uint8_t x{i}' for i in range(32))}) {{ {' '.join(f'(void)x{i};' for i in range(32))} }}\n")
        self.generate(self.program({"most": f"include \"t.h\";\nextern fn g({params(32)});\nfn f(a: Int) {{ g({', '.join('a' * 32)}); }}"}))
        self.compile_module("most", ["-O1"])
        # A signature that is as long as one can be: the message in the C is not longer than a string can be.
        long = lambda k: f"{chr(97 + k % 26)}{k:02}".ljust(63, "x")
        (self.tmp / "t.h").write_text("#pragma once\n#include <stdint.h>\n" + "".join(f"typedef struct {long(k)} {long(k)};\n" for k in range(32)) + f"void {long(50)}({', '.join(f'{long(k)} *x{k}' for k in range(32))});\n")
        self.generate(self.program({"long": 'include "t.h";\n' + "".join(f"extern handle {long(k)};\n" for k in range(32)) + f"extern fn {long(50)}({', '.join(f'{long(k + 60)}: nullable {long(k)}' for k in range(32))});\nfn f() {{ }}"}))
        self.compile_module("long", ["-O1"])
        nest = "extern fn g(x: I32) -> I32;\nfn f() -> Int {{ return {}1{}; }}"
        for n, ok in (98, True), (101, False):
            answer(nest.format("g(" * n, ")" * n), ok, "nest", f"{n} calls in each other")
        for text in "extern fn " * 50000, "extern fn g(" + "x: U8[] len " * 50000, "extern handle " * 50000, "extern fn g(x: nullable " * 50000, "extern fn g() -> " * 50000, "extern fn g(x: U8[" + "(" * 100000:
            answer(text, False, "", f"{text[:30]}...")

    def guide(self):
        """The example of the guide, which is a C header and two files: `NAME.ok`, ...: stands before each of these."""
        guide = (v8.ROOT / "GUIDE.md").read_text()
        part = guide[guide.index("## Functions of C"):]
        part = part[:part.index("\n## ", 5)]
        files, c = dict(re.findall(r"^`(\w+)\.ok`[^\n]*:\n\n```\n(.*?)^```$", part, re.M | re.S)), re.findall(r"^~~~c\n/\* (\S+): .*?\n(.*?)^~~~$", part, re.M | re.S)
        roots = [name for name, text in files.items() if re.search(r"^use ", text, re.M)]
        check(len(files) >= 2 and roots and c, f"the examples of the guide: {list(files)}")
        folder = self.tmp / "guide"
        folder.mkdir(exist_ok=True)
        for path, text in c:
            (folder / path).parent.mkdir(parents=True, exist_ok=True)
            (folder / path).write_text(text)
        for name in roots:
            self.generate(self.program({name: files[name], **{k: v for k, v in files.items() if k != name}}))
            kept = re.search(r"^OK_LAYOUT\(OK_IS_FUNCTION\(file_read, .*?struct ok_nothing", (self.tmp / f"{name}.gen.c").read_text(), re.M)
            check(kept and kept[0] in part, f"the check of file_read in the guide\n{kept and kept[0]}")
            for argv in ([*CC, *STRICT, *WARNINGS, "-DOK_NO_MAIN", "-I", folder, "-I", self.tmp, "-c", "-o", self.tmp / "guide.o", self.tmp / f"{name}.gen.c"], [*CC, *STRICT, "-I", folder, "-fsyntax-only", "-x", "c", self.tmp / f"{name}.h"]):
                r = run(*argv)
                check(r.returncode == 0, f"the example {name} of the guide\n{r.stderr[:1500]}")

    def malformed(self):
        head = 'include "a.h";\n'
        sources = [line + cases.F for line, _, _ in cases.DECLARATIONS] + [cases.HEAD + s + "\n}" for s, _, _ in cases.STATEMENTS] + [text for text, _ in cases.VALID] + [cases.HEAD + "}", (HERE / "externs.ok").read_text(), (HERE / "extern_host.ok").read_text()] * (8 if self.options.rounds <= 60 else 24)
        rnd = random.Random(self.options.seed)
        kind = random_externs.Externs()
        for i in range(self.options.rounds // 3):
            states, _, programs = kind.random_file(rnd, f"p{i}")
            sources += [kind.source(self.tmp, f"p{i}", states) + "".join(p.ok_source() for p in programs)] * 6
        self.change(sources)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=60)
    parser.add_argument("--seed", type=int, default=1)
    options = parser.parse_args()
    options.old = None
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        for name in buffer_fields.BUILDS:
            tests.use(name)
            for step in tests.errors, tests.valid, tests.signatures, tests.functions, tests.layout, tests.enums, tests.programs, tests.inline, tests.two_programs, tests.compiled_text, tests.limits, tests.guide:
                step()
        tests.malformed()
        print(f"{len(cases.DECLARATIONS)} declarations and {len(cases.STATEMENTS) + len(cases.NOT_PLAIN)} statements that are refused")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
