#!/usr/bin/env python3
"""Tests of what C declares: include, extern const, extern state, 'state ... as' and the types Size, Char and Void (L10), with src/ok.c:
python3 tests/v8/views.py

  - programs that must be refused, for every rule: among them every way to change a length or a const member of a view, or what it is in
    (view_cases.py); and those that must not; which arguments a Void[] and a Char[] take (condition K3c-2),
  - structs of C with views that are right and views that are wrong, and constants: a wrong one stops the C compiler, in the emitted C and in the
    header, and a right one does not; for other targets, too, macOS and some with small pointers among them; and what a C++ compiler sees of that,
  - 'const' in a view: the type of a member for every type, all dimensions, all qualifiers and both directions of a mismatch; every way to what is in a
    const member, each with every way to change it; and that it says nothing about when a number is read: the C of the functions is the same without the word,
    and C code changes such members between two reads (view_host.ok with view_host.c, which also has a host function with a view, a Char[],
    a Void[] and a Size[]),
  - what no compiler can see (condition K3c-1): one member of a union without a name is accepted today,
  - the layout of structs that are written by hand against the reference model,
  - functions that are written twice, in OkLang and in Python with view_model.py, on structs with more members than the view shows. Status, result,
    every byte of all memory, and all pointers,
  - a Size at the ends of its type and beyond, on this target, and on one with 32 bits if programs for it run here,
  - views.ok with views.c: a mixer behind a C header with the shapes of BreadMix's, against the same in C,
  - the C headers of a program and the block against GCC PR 126313 (wrapv.py): none, one and several, each once and in the order of the program, between
    the two copies of the block; that no header has a block; and that a missing, an extra or a displaced copy is noticed. What GCC makes of
    it is in gcc_bounds.py,
  - what is in the C, loops with what a view gives them, limits, headers of several files, the guide, and changed programs.

Random programs are in random_views.py. Everything runs for both builds of the compiler; functions run in all modes of run.py, and with
sanitizers also without the fast copies, without the narrow ones, and with two compilers that have less of a preflight.

  --rounds N      random inputs for each function that is written twice; 60 if omitted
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
import buffer_fields  # it makes the other directories importable
v8, base, buffers, Buffer = buffer_fields.v8, buffer_fields.base, buffer_fields.buffers, buffer_fields.Buffer
from run import CC, C_FLAGS, build, check, run
import guarded
import state_model
import wrapv
import view_cases as cases
fuzz, WARNINGS = buffer_fields.fuzz, buffer_fields.WARNINGS
sys.modules["fuzz"] = fuzz  # as in buffer_fields.py
import view_model as model
import random_views
sys.modules["fuzz"] = buffer_fields.other

CXX = {"gcc": "g++", "clang": "clang++", "cc": "c++"}.get(pathlib.Path(CC[0]).name, "c++")
STRICT = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Werror"]
# For Clang, and which kind it is in cases.TARGETS. On macOS a size_t is no uint64_t, although both have 64 bits (A18).
TARGETS = [("x86_64-unknown-linux-gnu", "64"), ("aarch64-none-elf", "64"), ("arm64-apple-macos13", "macos"), ("x86_64-apple-macos13", "macos"), ("armv7a-none-eabihf", "32"), ("armv7a-none-eabihf -fshort-enums", "short"), ("riscv32-unknown-elf", "32"), ("mipsel-unknown-elf", "32"), ("i386-unknown-elf", "32")]


class Tests(buffer_fields.Tests):
    def errors(self):
        for line, at, message in cases.DECLARATIONS:
            self.refused(self.program({"root": line + cases.F}), at if isinstance(at, str) else f"1:{at}", message, line)
        for line, at, message in cases.FUNCTIONS:
            self.refused(self.program({"root": 'include "a.h";\n' + line}), f"2:{at}", message, line)
        for text, message in ('include "a.h";\nfn f() { }', "expected 'fn' but found 'include'"), ("extern const X = 1;\nfn f() { }", "expected 'fn' but found 'extern'"), ("extern state S { x: U8 }\nfn f() { }", "expected 'fn' but found 'extern'"):
            r = self.compiler("check-v1", self.program({"root": text}))
            check(r.returncode == 1 and message in r.stderr, f"in v0.1: {text}\n{r.stderr}")
        # Over several files: a constant is of a file, a struct is of the program.
        a, b = "extern const N = 1;\nextern state S { x: U8 }", "extern const N = 1;\nstate R as S { x: U8 }"
        self.refused(self.program({"root": "use a;\nuse b;\nfn f() { }", "a": a, "b": b}), "b:2:12", cases.taken("S", "S"), "one struct in two files")
        self.refused(self.program({"root": "use a;\nuse b;\nfn f() { }", "a": a, "b": b.split("\n")[0]}), "2:5", "modules 'a' and 'b' both declare the constant 'N'", "one constant in two files")
        self.refused(self.program({"root": "use b;\nfn f(s: S) { }", "b": "use a;\nfn g(s: S) { }", "a": a}), "2:9", "state 'S' is in module 'a'; to name it here, add: use a;", "a view in a file that is not named")
        self.refused(self.program({"root": "use a;\nextern state S { x: U8 }\nfn f() { }", "a": a}), "2:14", "state 'S' is already declared in module 'a'", "a view in two files")

    def valid(self):
        for source, signature in cases.VALID:
            path = self.program({"valid": source})
            r = self.compiler("check", path)
            check((r.returncode, r.stdout, r.stderr) == (0, signature + "\n", ""), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            constants = re.findall(r"extern const ([A-Z]) = ([^;]+);", source)
            value = lambda v: "INT64_MIN" if v == "-9223372036854775808" else v
            (self.tmp / "valid.names.h").write_text("#include <stdint.h>\n" + "".join(f"#define {n} ({value(v)})\n" for n, v in constants))
            if r.returncode == 0:
                self.generate(path)
                build(*C_FLAGS, "-O2", *WARNINGS, "-DOK_NO_MAIN", "-include", self.tmp / "valid.names.h", "-c", "-o", self.tmp / "valid.o", self.tmp / "valid.gen.c")
        path = self.program({"root": 'use a;\nuse b;\ninclude "b.h";\nfn f(m: mut M) -> Int { m.v.k = N; ref v = m.v; return get(v) + N2 + len(m.name); }',
                             "a": 'include "a.h";\nextern const N = 3;\nextern state V { k: U8 }\nfn get(v: V) -> Int { return v.k; }', "b": 'use a;\ninclude "a.h";\nextern const N2 = 4;\nstate M as m_t { v: V, name: Char[N2] }'})
        (self.tmp / "a.h").write_text("enum { N = 3 };\nstruct V { char x; unsigned char k; };\n")
        (self.tmp / "b.h").write_text("#define N2 4\ntypedef struct m_t m_t;\n")
        text = self.generate(path).read_text()
        for name in "a", "b":
            (self.tmp / f"{name}.h").write_text(f"#ifndef {name}_h\n#define {name}_h\n" + (self.tmp / f"{name}.h").read_text() + "#endif\n")
        check(re.findall(r'#include "(.*)"', text) == ["a.h", "b.h"], f"the headers, once each and in order\n{text[:800]}")
        self.compile_module("root", ["-O2"], "-I", self.tmp)

    def bytes(self):
        """Condition K3c-2."""
        whole = lambda body: self.program({"root": cases.BYTES_HEAD + cases.BYTES_FUNCTION + body + "\n}"})
        r = self.compiler("check", whole("\n".join(cases.TAKEN)))
        check(r.returncode == 0, f"arguments for a Void[] and a Char[]\n{r.stderr}")
        for statement, at, message in cases.NOT_TAKEN:
            self.refused(whole("\n" + statement), f"5:{at}", message, statement, ("check",))
        (self.tmp / "a.h").write_text("#include <stdbool.h>\n#include <stddef.h>\nstruct X { unsigned char a; };\ntypedef struct ok_st_P { float f_x; unsigned char f_a[4]; } tP;\nstruct V { char name[4]; const char ro[4]; void *v; const void *vr; size_t n; float f[2][3]; bool on[4]; struct X in, xs[2]; struct ok_st_P *ps; size_t sz[2]; };\n")
        head = cases.BYTES_HEAD.replace(", q: P }", " }")  # C cannot have a struct in one of its own that the program defines, unless it includes our header
        path = self.program({"root": head + cases.BYTES_FUNCTION + "\n".join(cases.TAKEN) + "\n}"})
        text = self.generate(path).read_text()
        text = text.replace("typedef struct ok_st_P {", "struct unused {").replace("} ok_st_P;", "};\ntypedef struct ok_st_P ok_st_P;")
        (self.tmp / "root.gen.c").write_text(text)
        build(*C_FLAGS, "-O2", *WARNINGS, "-DOK_NO_MAIN", "-I", self.tmp, "-c", "-o", self.tmp / "root.o", self.tmp / "root.gen.c")

    def protected(self):
        """Lengths and const members by every route, and no copy, clear or 'var' of a view."""
        for statement, at, message in cases.PROTECTED + cases.NOT_PLAIN:
            self.refused(self.program({"root": cases.PROTECTED_HEAD + cases.PROTECTED_FUNCTION + statement + "\n}"}), f"5:{at}", message, statement)
        r = self.compiler("check", self.program({"root": cases.PROTECTED_HEAD + cases.PROTECTED_FUNCTION + cases.STILL_FINE + "\n}"}))
        check(r.returncode == 0, f"allowed next to that: {r.stderr}")

    def routes(self):
        """What is in a const member of a view stays what it is, whatever way a program takes to it. Without the word it can be changed."""
        n = 0
        for roots, words, routes in (cases.ROOTS, ("const ", ""), cases.ROUTES), (cases.ROOTS_AROUND, ("", "const "), cases.ROUTES + cases.ROUTES_AROUND):
            for start, place in roots:
                buffer = place in ("vs[i]", "m.items[i]", "r.items[i]")  # a 'ref' does not go through one
                statements = [start + text.replace("@", place) for text in routes if not (buffer and text.startswith("ref "))]
                r = self.compiler("check", self.program({"root": cases.routes_head("", "") + "".join(f"if i == {k} {{ {text} }}\n" for k, text in enumerate(statements)) + "}"}))
                check(r.returncode == 0, f"without const: {place}\n{r.stderr}")
                for text in statements:
                    r = self.compiler("check", self.program({"root": cases.routes_head(*words) + text + "\n}"}))
                    check(r.returncode == 1 and re.fullmatch(r"\S+root\.ok:7:\d+: error: .*cannot be changed: '[^']+' is const in C\n", r.stderr), f"const, and {text}\n{r.stderr or 'accepted'}")
                n += len(statements)
        print(f"{self.name()}: {n} statements that would change what is in a const member")

    # ---------------------------------------------------------------- the C compiler and the views

    def write_view(self, header, declarations, parameter):
        (self.tmp / "t.h").write_text(cases.IN_HEADER + header + "\n")
        self.generate(self.program({"view": f'include "t.h";\n{declarations}\nfn f({parameter}) {{ }}\n'}))

    @staticmethod
    def declared(header, view):
        inner = cases.IN_VIEW if re.search("[ (]in(?=[^a-z])", header + " " + view + " ") else ""
        return f"{inner}extern state t {{ {view} }}"

    def compile_view(self, header, declarations, parameter):
        """Both files of a program with this header: {what: stderr, or None if the compiler accepts it}."""
        self.write_view(header, declarations, parameter)
        found = {}
        for what, *argv in ("the C", *CC, "-std=c11", "-DOK_NO_MAIN", self.tmp / "view.gen.c"), ("the header", *CC, "-std=c11", "-x", "c", self.tmp / "view.h"), ("the header in C++", CXX, "-std=c++11", "-x", "c++", self.tmp / "view.h"):
            if what[-1] == "+" and not shutil.which(CXX):
                continue
            r = run(argv[0], "-I", self.tmp, "-fsyntax-only", *argv[1:])
            found[what] = r.stderr if r.returncode else None
        return found

    def no_warning(self, header, view):
        r = run(*CC, *STRICT, "-DOK_NO_MAIN", "-I", self.tmp, "-c", "-o", self.tmp / "view.o", self.tmp / "view.gen.c")
        check(r.returncode == 0 and not r.stderr, f"a warning: {view} of {header}\n{r.stderr[:1500]}")

    def views(self):
        """Every wrong view must fail when the C is compiled, and every right one must pass."""
        wrong = 0
        for header, view, message, cpp in cases.VIEWS:
            found = self.compile_view(header, self.declared(header, view), "v: mut t")
            for what in "the C", "the header":
                e = found[what]
                check(e is None if message is None else e is not None and re.search(message, e), f"{what} of the view {view}\n  of {header}\n  want: {message or 'accepted'}\n  got:  {(e or 'accepted')[:1500]}")
            e = found.get("the header in C++", "")
            if cpp is not None and "the header in C++" in found:  # the types are only compared in C; None: no C++
                check((e is not None) == cpp, f"C++: the view {view}\n  of {header}\n  want: {'refused' if cpp else 'accepted'}\n  got:  {(e or 'accepted')[:1500]}")
            wrong += message is not None
            if message is None and "pack" not in header:  # and without a warning
                self.no_warning(header, view)
        for header, value, message, cpp in cases.CONSTANTS:
            found = self.compile_view(header, f"extern const X = {value};", "")
            for what in "the C", "the header":
                e = found[what]
                check(e is None if message is None else e is not None and re.search(message, e), f"{what} of X = {value} for {header}\n  want: {message or 'accepted'}\n  got:  {(e or 'accepted')[:1500]}")
            e = found.get("the header in C++", "")
            if cpp is not None and "the header in C++" in found:
                check((e is not None) == cpp, f"C++: X = {value} for {header}\n  want: {'refused' if cpp else 'accepted'}\n  got:  {(e or 'accepted')[:1500]}")
            if message is None:
                self.no_warning(header, value)
            wrong += message is not None
        print(f"{self.name()}: {len(cases.VIEWS) + len(cases.CONSTANTS)} views and constants, {wrong} of them wrong, in the C, in the header and in C++")

    def member_types(self):
        """The type of a member is compared exactly, for all types and dimensions, with and without 'const' on both sides. Many members are in one struct,
        and the C compiler has to name the wrong ones."""
        dims = lambda sizes: "".join(f"[{n}]" for n in sizes)
        shapes = [(), (4,), (2, 3), (2, 3, 4)]
        members = []  # (declaration in C, type in the view, whether that is right)
        numbers = dict(zip("U8 I8 U16 I16 U32 I32 U64 I64 F32 F64 Bool Size Char in".split(), "uint8_t int8_t uint16_t int16_t uint32_t int32_t uint64_t int64_t float double bool size_t char".split() + ["struct in"]))
        for t, c in numbers.items():
            for sizes in shapes:
                for qualifiers in "", "const ", "volatile ", "const volatile ", "_Atomic ", "const _Atomic ":
                    members += [(f"{qualifiers}{c} @{dims(sizes)}", f"{word}{t}{dims(sizes)}", word == qualifiers) for word in ("", "const ")]
            for sizes in shapes[1:]:  # both are const, or both not, but one dimension is another one, is missing or is too many
                others = [sizes[:i] + (n,) + sizes[i + 1:] for i in range(len(sizes)) for n in (sizes[i] - 1, sizes[i] + 1)] + [sizes[1:], sizes[:-1], (sizes + (1,))[:3], sizes[::-1]]
                members += [(f"{word}{c} @{dims(sizes)}", f"{word}{t}{dims(other)}", False) for word in ("", "const ") for other in others if other != sizes]
        for t, c in ("F32", "float"), ("U8", "uint8_t"), ("Char", "char"), ("Void", "void"), ("Size", "size_t"), ("in", "struct in"):
            for sizes in shapes:
                for behind in "", "const ", "volatile ":
                    for pointer in "", "const ", "volatile ", "const volatile ", "_Atomic ", "restrict ":
                        members += [(f"{behind}{c} *{pointer}@{dims(sizes)}", f"{word}{mut}{t}{dims(sizes)}[] len 4", word == pointer and behind in ("", "" if mut else "const ")) for word in ("", "const ") for mut in ("", "mut ")]
        found, size = {"the C": set(), "the header": set()}, 200
        for start in range(0, len(members), size):
            part = members[start:start + size]
            struct = lambda some: "struct t {\n" + "".join(f"    {c.replace('@', f'm{i}')};\n" for i, (c, _, _) in some) + "};"
            view = lambda some: cases.IN_VIEW + f"extern state t {{ {', '.join(f'm{i}: {t}' for i, (_, t, _) in some)} }}"
            every = list(enumerate(part))
            self.write_view(struct(every), view(every), "v: mut t")
            wrong = {f"m{i}" for i, (_, _, right) in every if not right}
            for what, *argv in ("the C", "-DOK_NO_MAIN", self.tmp / "view.gen.c"), ("the header", "-x", "c", self.tmp / "view.h"):
                r = run(*CC, "-std=c11", *(["-ferror-limit=0"] if "clang" in run(*CC, "--version").stdout else ["-fmax-errors=0"]), "-I", self.tmp, "-fsyntax-only", *argv)
                named = set(re.findall(r"member '(\w+)' of struct t has another type than in OkLang", r.stderr))
                odd = [members[start + int(m[1:])] for m in named ^ wrong]
                check(not odd and len(re.findall(r"\berror: ", r.stderr)) == len(wrong), f"{what} of a view: accepted or refused wrongly: {odd[:5]}\n{'' if odd else r.stderr[:1500]}")
            right = [m for m in every if m[1][2]]
            if not right:
                continue
            self.write_view(struct(right), view(right), "v: mut t")
            self.no_warning(f"the right members from {start} on", "a view")
            if shutil.which(CXX):
                r = run(CXX, "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-I", self.tmp, "-fsyntax-only", "-x", "c++", self.tmp / "view.h")
                check(r.returncode == 0, f"the right members in C++\n{r.stderr[:1500]}")
        print(f"{self.name()}: the types of {len(members)} members, {sum(right for _, _, right in members)} of them right, in the C and in the header")

    def targets(self):
        """The header only needs what comes with a compiler, so Clang can check the types of any target: condition A18."""
        if not shutil.which("clang"):
            print(f"{self.name()}: no clang, so no other targets")
            return
        there = []
        for target, kind in TARGETS:
            r = run("clang", *f"--target={target}".split(), "-ffreestanding", "-fsyntax-only", "-x", "c", "/dev/null")
            if r.returncode == 0:
                there.append((target, kind))
        check({"64", "macos", "32"} <= {kind for _, kind in there}, f"targets: {there}")
        accepts = lambda target, path: run("clang", *f"--target={target}".split(), "-std=c11", "-ffreestanding", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-I", self.tmp, "-I", HERE, "-fsyntax-only", "-x", "c", path)
        for header, view, refuse in cases.TARGETS:
            self.write_view(header, f"extern state t {{ {view} }}", "v: t")
            for target, kind in there:
                r = accepts(target, self.tmp / "view.h")
                want = kind in refuse
                check((r.returncode != 0) == want and (not want or "static assertion failed" in r.stderr), f"{target}: the view {view}\n  of {header}\n  want: {'refused' if want else 'accepted'}\n{r.stderr[:1500]}")
        # Every view and constant of the table, right and wrong, with the types of macOS and with small pointers.
        some = [t for t in there if t[1] == "macos" or t[0].startswith("riscv32")]
        for header, view, message, _ in cases.VIEWS + cases.CONSTANTS:
            value = (header, view, message) in {c[:3] for c in cases.CONSTANTS}
            self.write_view(header, f"extern const X = {view};" if value else self.declared(header, view), "" if value else "v: t")
            for target, kind in some:
                r = run("clang", f"--target={target}", "-std=c11", "-ffreestanding", "-I", self.tmp, "-fsyntax-only", "-x", "c", self.tmp / "view.h")
                want = None if kind == "32" and (header, view) == (cases.T + "uint32_t a; };", "a: Size") else message  # the same type there
                check(r.returncode == 0 if want is None else r.returncode != 0 and re.search(want, r.stderr), f"{target}: {view}\n  of {header}\n  want: {want or 'accepted'}\n  got:  {r.stderr[:1500] or 'accepted'}")
        self.generate(HERE / "views.ok")
        (self.tmp / "views.h").rename(self.tmp / "views.gen.h")
        for target, kind in there:
            r = accepts(target, self.tmp / "views.gen.h")
            wrong = "member 'last' of struct mx_meters has another type" if kind == "short" else None  # an enum with 8 bits
            check(wrong in r.stderr if wrong else r.returncode == 0, f"the header of views.ok for {target}\n{r.stderr[:1500]}")
        print(f"{self.name()}: {len(cases.TARGETS)} views, and those of views.ok, for {', '.join(t for t, _ in there)}; and all {len(cases.VIEWS) + len(cases.CONSTANTS)} for {', '.join(t for t, _ in some)}")

    def small(self):
        """A target with 32 bits: size_t has other ends there. The program needs no C library, only a processor and a kernel that run it."""
        (self.tmp / "none").mkdir(exist_ok=True)
        for name, text in ("stdio.h", ""), ("inttypes.h", "#include <stdint.h>\n"), ("string.h", "#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t); void *memmove(void *, const void *, size_t); void *memset(void *, int, size_t); void *memchr(const void *, int, size_t); int memcmp(const void *, const void *, size_t); size_t strlen(const char *); int strcmp(const char *, const char *);\n"):
            (self.tmp / "none" / name).write_text(text)
        (self.tmp / "small.names.h").write_text("#include <stddef.h>\n#include <stdint.h>\nstruct small { char c; size_t n; float *p; size_t many[3]; };\n")
        self.generate(self.program({"small": 'include "small.names.h";\nextern state small { p: mut F32[] len n, n: Size, many: Size[3] }\nfn put(s: mut small, i: Int, v: Int) -> Int { s.many[i] = v; return s.many[i]; }\nfn many(x: mut Size[], v: Int) -> Int { x[0] = v; for i in 0..len(x) { x[i] = v; } fill(x, v); return x[len(x) - 1]; }\n'
                                             "fn part(s: mut small, x: mut Size[], v: Int) { s.many[2] = v & 0x1FFFFFFFF; x[0] = v & 0x1FFFFFFFF; fill(x, v & 0x1FFFFFFFF); }\nfn size(x: Void[]) -> Int { return len(x); }\nfn sizes(s: mut small) -> Int { return size(s.many) * 1000 + len(s.p); }\n"}))
        (self.tmp / "small.c").write_text("""#include "small.h"
static void leave(int code) { __asm__ volatile("int $0x80" : : "a"(1), "b"(code)); }
void *memset(void *p, int c, size_t n) { volatile unsigned char *q = p; while (n--) *q++ = (unsigned char)c; return p; }
void *memcpy(void *p, const void *s, size_t n) { volatile unsigned char *q = p; const unsigned char *t = s; while (n--) *q++ = *t++; return p; }
#define CHECK(x) do { if (!(x)) leave(100 + __COUNTER__); } while (0)
void _start(void);
void _start(void) {
    static struct small s;
    static float f[2];
    int64_t r = 0;
    CHECK(sizeof(void *) == 4 && sizeof(size_t) == 4);
    CHECK(ok_fn_put(&s, 0, 4294967295, &r) == 0 && r == 4294967295 && s.many[0] == SIZE_MAX);
    CHECK(ok_fn_put(&s, 1, 4294967296, &r) == 4 && s.many[1] == 0 && ok_fn_put(&s, 1, -1, &r) == 4 && ok_fn_put(&s, 1, INT64_MIN, &r) == 4 && s.many[1] == 0);
    CHECK(ok_fn_many(s.many, 3, 4294967295, &r) == 0 && r == 4294967295 && ok_fn_many(s.many, 3, 4294967296, &r) == 4 && s.many[0] == SIZE_MAX);
    CHECK(ok_fn_part(&s, s.many, 1, 4294967295) == 0 && s.many[2] == SIZE_MAX && s.many[0] == SIZE_MAX && ok_fn_part(&s, s.many, 1, 4294967296) == 4 && s.many[2] == SIZE_MAX);
    CHECK(ok_fn_part(&s, s.many, 1, 7) == 0 && s.many[2] == 7 && s.many[0] == 7);
    s.n = SIZE_MAX; /* a size_t is always an Int here */
    CHECK(ok_fn_sizes(&s, &r) == 0 && r == 12000);
    s.p = f;
    CHECK(ok_fn_sizes(&s, &r) == 0 && r == 12000 + 4294967295);
    leave(0);
}
""")
        flags = ["-m32", "-msse2", "-mfpmath=sse", "-std=c11", "-O2", "-ffreestanding", "-nostdlib", "-static", "-fno-stack-protector", "-fno-pie", "-I", self.tmp, "-isystem", self.tmp / "none", "-DOK_NO_MAIN"]
        (self.tmp / "try.c").write_text('void _start(void);\nvoid _start(void) { __asm__ volatile("int $0x80" : : "a"(1), "b"(7)); }\n')
        try:
            ready = run(*CC, *flags, "-o", self.tmp / "try", self.tmp / "try.c").returncode == 0 and run(self.tmp / "try").returncode == 7
        except OSError:
            ready = False
        if not ready:
            print(f"{self.name()}: programs with 32 bits do not run here; not tested")
            return
        r = run(*CC, *flags, "-o", self.tmp / "small", self.tmp / "small.c", self.tmp / "small.gen.c")
        check(r.returncode == 0, f"a program with 32 bits\n{r.stderr[:2000]}")
        if r.returncode == 0:
            r = run(self.tmp / "small")
            check(r.returncode == 0, f"a program with 32 bits: test {r.returncode - 100}")
        print(f"{self.name()}: a program with 32 bits runs")

    # ---------------------------------------------------------------- layout and calls

    def layout(self):
        """The model says where each member is; so do the structs in C, and the views have to fit."""
        rnd = random.Random(self.options.seed)
        states = cases.twin_states(model.States, Buffer)
        for i in range(25):
            more = random_views.random_types(rnd, f"r{i}")
            states.fields.update(more.fields)
            states.view.update(more.view)
            states.tag.update(more.tag)
            states.const.update(more.const)
            states.loose |= more.loose
        (self.tmp / "layout.names.h").write_text("#ifndef NAMES\n#define NAMES\n" + states.header() + "#endif\n")
        self.generate(self.program({"layout": 'include "layout.names.h";\n' + states.source() + "fn f(x: Int) -> Int { return x; }\n"}))
        out = ['#include "layout.h"']
        for name, fields in states.fields.items():
            offsets, c = states.offsets(name)[0], states.c_type(name)
            prefix = "" if name in states.view or name in states.tag else "f_"
            out.append(f"_Static_assert(sizeof({c}) == {states.size((name, ()))} && _Alignof({c}) == {states.align(name)}, \"{name}\");")
            out += [f"_Static_assert(offsetof({c}, {prefix}{f}) == {offsets[f]}, \"{name}.{f}\");" for f, _ in fields]
        (self.tmp / "layout.c").write_text("\n".join(out) + "\nint main(void) { return 0; }\n")
        build(*C_FLAGS, "-I", self.tmp, "-o", self.tmp / "layout", self.tmp / "layout.c", self.compile_module("layout", ["-O2"], "-I", self.tmp))
        if shutil.which(CXX):
            r = run(CXX, "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-I", self.tmp, "-fsyntax-only", "-x", "c++", self.tmp / "layout.h")
            check(r.returncode == 0, f"the header in C++\n{r.stderr[:2000]}")
        # A state with a C struct in it is laid out by the C compiler alone; it has to come out as ok says.
        r = run(*CC, "-std=c11", "-fpack-struct=1", "-I", self.tmp, "-fsyntax-only", self.tmp / "layout.c")
        check(r.returncode != 0 and "OkLang needs another layout of state W" in r.stderr and "is not aligned" in r.stderr, f"packed structs: {r.stderr[:300]}")
        print(f"{self.name()}: the layout of {len(states.fields)} structs, {len(states.view)} of them of C")

    def call_all(self, name, source, states, functions, calls, about):
        """As in buffer_fields.py; the structs have other names in C, and are in a header."""
        (self.tmp / f"{name}.names.h").write_text(f"#ifndef {name}_names\n#define {name}_names\n{states.header()}#endif\n")
        old = {s: state_model.C_TYPES.get(s) for s in states.fields}
        state_model.C_TYPES.update({s: states.c_type(s) for s in states.fields})
        try:
            return super().call_all(name, f'include "{name}.names.h";\n' + source, states, functions, calls, about)
        finally:
            for s in old:
                del state_model.C_TYPES[s]

    def compile_module(self, name, mode, *flags):
        return super().compile_module(name, mode, "-I", self.tmp, *flags)

    def twins(self):
        rnd = random.Random(self.options.seed)
        states = cases.twin_states(model.States, Buffer)
        head = "w: mut W, m: mut V, k: V, x: mut F32[], b: mut U8[], i: Int, j: Int, v: Int"
        source = states.source() + cases.TWIN_HELPERS + "".join(f"fn twin{n}({head}) -> Int {{ {ok} }}\n" for n, (ok, _) in enumerate(cases.TWINS))
        env = dict(model.RULES, STATES=states, MAX=fuzz.MAX)
        exec(cases.TWIN_PYTHON + "".join(f"def twin{n}(w, m, k, x, b, i, j, v, loop):\n  {python}\n" for n, (_, python) in enumerate(cases.TWINS)), env)
        params = [("state", "W", True), ("state", "V", True), ("state", "V", False), ("row", "F32", True), ("row", "U8", True)] + [("number", None, False)] * 3
        calls, endings, sizes = [], {}, 0
        for n in range(len(cases.TWINS)):
            for turn in range(self.options.rounds * 20):
                if turn >= self.options.rounds and 0 in endings.get(n, ()):  # one of them ends without an error
                    break
                world = model.field_model.World(states)
                alias, odd = rnd.choice([0, 0.5, 0.9]), rnd.choice([0, 0, 0.1, 0.3])
                new = lambda name: world.block(name, state_model.random_bytes(rnd, states, name, 1), 1)
                at, alone = [new("W"), new("V")], [("W", 0), ("V", 1)]
                if rnd.random() < 0.5:  # one of the views that are in the other state
                    del alone[1]
                    at[1] = model.field_model.Place(states, world.memory, at[0], ("W", ())).step("m").step(rnd.randrange(2)).offset
                at.append(at[1])
                if rnd.random() < 0.5:
                    at[2] = new("V")
                    alone.append(("V", 2))
                for name, place in alone:
                    world.fill(rnd, name, at[place], alias=alias, odd=odd)
                for place in at[1:]:
                    p = model.field_model.Place(states, world.memory, place, ("V", ()))
                    state_model.View(world.memory, p.step("name").offset + rnd.randint(0, 7), 1, "U8").put(0, 0)
                    if rnd.random() < odd:  # no Int, as a number and as a length
                        for field in rnd.sample(["n", "rn"], 1):
                            state_model.View(world.memory, p.step(field).offset, 1, "U64").put(0, rnd.choice([-1, fuzz.MIN, fuzz.MIN + 7]))
                            sizes += 1
                places = [(world.target(a), 1) for a in at] + [(world.buffer(rnd, "F32", 12, alias), 12), (world.buffer(rnd, "U8", 12, alias), 12)]
                numbers = [rnd.choice([0, 1, 1, 2, 3, -1]), rnd.choice([0, 0, 1, 1, 2, 2, -1]), rnd.choice([0, 1, 1, 2, 3, 3, 7, 8, 11, 12, 97, 255, 256, 65536, -1, 2**32 - 1, 2**32, fuzz.MAX])]
                where = [world.targets[t - 1][0] for t, _ in places]
                got = self.expect(env[f"twin{n}"], world, lambda after: [model.field_model.Place(states, after, p, (t, ())) for p, t in zip(where, ("W", "V", "V"))] + [state_model.View(after, where[3], 12, "F32"), state_model.View(after, where[4], 12, "U8")], numbers)
                if got:
                    calls.append((n, world, places, numbers, *got))
                    endings.setdefault(n, set()).add(got[0])
        never = [cases.TWINS[n][0] for n in range(len(cases.TWINS)) if 0 not in endings.get(n, ())]
        only = [cases.TWINS[n][0] for n, e in endings.items() if 0 in e and "-1; return" in cases.TWINS[n][0]]
        check(never == ["m.sizes[0] = -1; return 1;"] and not only, f"no call without an error: {never}")
        check(sum(4 in e for e in endings.values()) > 20 and sum(3 in e for e in endings.values()) > 20 and sizes > 50, "functions that also end with an error")
        ran = self.call_all("twins", source, states, [(f"twin{n}", params, True) for n in range(len(cases.TWINS))], calls, "functions with views")
        print(f"{self.name()}: {len(cases.TWINS)} functions with views, {ran}")

    def edges(self):
        """A Size and a Char at the ends of their type and beyond: as a field, an element, behind a pointer and as a length, read and stored."""
        states = model.States()
        states.fields.update({"E": [("pad", ("U8", ())), ("z", ("Size", ())), ("zs", ("Size", (2,))), ("c", ("Char", ())), ("cs", ("Char", (2,))), ("p", (Buffer("F32", True, ("pn",)), ())), ("q", (Buffer("Void", True, ("qn",)), ())), ("qn", ("Size", ())), ("pn", ("Size", ()))]})
        states.view["E"] = ["pn", "zs", "z", "cs", "c", "q", "p", "qn"]
        env = dict(model.RULES)
        forms = {"e.z": ("z",), "e.zs[1]": ("zs", 1), "x[1]": ("x", 1), "e.c": ("c",), "e.cs[1]": ("cs", 1), "t[1]": ("t", 1)}
        numbers = sorted({0, 1, 127, 128, 255, 256, 65535, 65536, 2**31 - 1, 2**31, 2**32 - 1, 2**32, fuzz.MAX - 1, fuzz.MAX, -1, fuzz.MIN, fuzz.MIN + 1, -2**32})
        source, functions, calls = "", [], []

        def divided(v):
            if v == 0:
                raise fuzz.Trap(2)
            return 1000 // v
        head = "e: mut E, x: mut Size[], t: mut Char[], v: Int"
        params = [("state", "E", True), ("row", "Size", True), ("row", "Char", True), ("number", None, False)]

        def add(text, python):
            nonlocal source
            name = f"edge{len(functions)}"
            source += f"fn {name}({head}) -> Int {{ {text} }}\n"
            functions.append((name, params, True))
            for raw in numbers:
                for null in (False, True) if "e.p" in text or "e.q" in text else (False,):
                    world = model.field_model.World(states)
                    e = world.block("E", bytearray([0xA5]) * states.size(("E", ())), 1)
                    place = model.field_model.Place(states, world.memory, e, ("E", ()))
                    x, t = world.block("Size", bytearray(16), 2), world.block("Char", bytearray(2), 2)
                    for field, t_ in (("z",), "U64"), (("zs", 1), "U64"), (("zs", 0), "U64"), (("qn",), "U64"), (("pn",), "U64"), (("c",), "U8"), (("cs", 1), "U8"), (("cs", 0), "U8"):
                        state_model.View(world.memory, state_model.resolve(place, *field).offset, 1, t_).put(0, raw if t_ == "U64" else raw & 255)
                    for i in 0, 1:
                        state_model.View(world.memory, x, 2, "U64").put(i, raw)
                        state_model.View(world.memory, t, 2, "U8").put(i, raw & 255)
                    for f in "pq":
                        world.set(place.step(f).offset, 0 if null else world.target(world.block("U8", bytearray(8), 8)))
                    places = [(world.target(e), 1), (world.target(x), 2), (world.target(t), 2)]
                    for v in numbers if "v" in python.split() or "v)" in python else (0,):
                        got = self.expect(lambda *a: eval(python, dict(env, S=lambda *p: state_model.store(p[:-1], p[-1]) or 0, fit=fuzz.fit, divided=divided), dict(e=a[0], x=a[1], t=a[2], v=a[3])), world, lambda after: [model.field_model.Place(states, after, e, ("E", ())), state_model.View(after, x, 2, "Size"), state_model.View(after, t, 2, "Char")], [v])
                        calls.append((len(functions) - 1, world, places, [v], *got))
        for text, steps in forms.items():
            get = f"{steps[0]}.get(1)" if steps[0] in "xt" else f"load(e, {', '.join(map(repr, steps))})"
            put = lambda v: f"{steps[0]}.put(1, {v}) or 0" if steps[0] in "xt" else f"S(e, {', '.join(map(repr, steps))}, {v})"
            add(f"return {text};", get)
            add(f"return {text} + 1;", f"fit({get} + 1)")
            add(f"return -{text} - 1;", f"fit(-{get} - 1)")
            add(f"return 1000 / {text} + 1000 % {text};", f"divided({get}) + 1000 % {get}")
            add(f"{text} = v; return 0;", put("v"))
            add(f"{text} = v & 65535; return {text};", f"({put('(v & 65535)')}) or {get}")
            add(f"{text} = v & 65536; return {text};", f"({put('(v & 65536)')}) or {get}")
        add("return len(e.p);", "length_of(e, 'p')")
        add("return len(e.p) + 1;", "fit(length_of(e, 'p') + 1)")
        add("return len(e.q) ^ len(e.p[0..v]);", "length_of(e, 'q') ^ cut((e, 'p'), 0, v).length")
        add("return if len(e.p) > 4294967295 then 1 else 2;", "1 if length_of(e, 'p') > 4294967295 else 2")
        source = states.source() + source + "fn bytes(x: Void[]) -> Int { return len(x); }\n"
        add_bytes = "e.p[0..v]"
        source += f"fn edge{len(functions)}({head}) -> Int {{ return bytes({add_bytes}); }}\n"  # the number of bytes may be no Int: a length that is a lie
        functions.append((f"edge{len(functions)}", params, True))
        for v in 0, 1, 2**61 - 1, 2**61, fuzz.MAX:
            world = model.field_model.World(states)
            e = world.block("E", bytearray(states.size(("E", ()))), 1)
            place = model.field_model.Place(states, world.memory, e, ("E", ()))
            state_model.store((place, "pn"), fuzz.MAX)
            world.set(place.step("p").offset, world.target(world.block("U8", bytearray(8), 8)))
            places = [(world.target(e), 1), (0, 0), (0, 0)]
            calls.append((len(functions) - 1, world, places, [v], *self.expect(lambda *a: fuzz.fit(a[3] * 4), world, lambda after: [None] * 3, [v])))
        ran = self.call_all("edges", source, states, functions, calls, "Size and Char at their ends")
        print(f"{self.name()}: {len(functions)} functions with a Size or a Char at its ends, {ran}")

    def interface(self):
        """BreadMix's shapes: see views.h."""
        self.generate(HERE / "views.ok")
        (self.tmp / "views.h").rename(self.tmp / "views.gen.h")
        for mode in self.modes:
            build(*C_FLAGS, *mode, *WARNINGS, "-DOK_NO_MAIN", "-I", self.tmp, "-I", HERE, "-o", self.tmp / "views", HERE / "views.c", self.tmp / "views.gen.c")
            r = run(self.tmp / "views")
            check(r.returncode == 0 and not r.stdout and not r.stderr, f"views.c {mode}: {r.returncode}\n{r.stdout[:2000]}{r.stderr[:2000]}")
        if shutil.which(CXX):
            r = run(CXX, "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-I", HERE, "-fsyntax-only", "-x", "c++", self.tmp / "views.gen.h")
            check(r.returncode == 0, f"the header of views.ok in C++\n{r.stderr[:2000]}")

    # ---------------------------------------------------------------- C code that a program calls

    def hosts(self):
        """view_host.c: const members that C changes while the program runs, and a host function with a view and the types of C."""
        text = self.generate(HERE / "view_host.ok").read_text()
        (self.tmp / "view_host.h").rename(self.tmp / "view_host.gen.h")
        for line in cases.HOST_SIGNATURES:
            check(f"\n{line}\n" in text and f"\n{line}\n" in (self.tmp / "view_host.gen.h").read_text(), f"{line} is not in the C and in the header")
        body = text[text.rindex("int ok_fn_vh_two("):]
        check(body.startswith(cases.TWO_READS), f"two reads of a const member with a call between them\n{body[:1200]}")
        sets = [("", text)] + [(what, change(text)) for what, mark, change in (("without fast copies", guarded.LOOP, guarded.without_fast), ("without narrow copies", guarded.NARROW, guarded.not_narrow)) if mark in text]
        for what, changed in sets:
            (self.tmp / "view_host.gen.c").write_text(changed)
            for mode in self.modes:
                build(*C_FLAGS, *mode, *WARNINGS, "-DOK_NO_MAIN", "-I", self.tmp, "-I", HERE, "-o", self.tmp / "view_host", HERE / "view_host.c", self.tmp / "view_host.gen.c")
                r = run(self.tmp / "view_host")
                check(r.returncode == 0 and not r.stdout and not r.stderr, f"view_host.c {what} {mode}: {r.returncode}\n{r.stdout[:2000]}{r.stderr[:2000]}")
        if shutil.which(CXX):
            r = run(CXX, "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-I", HERE, "-fsyntax-only", "-x", "c++", self.tmp / "view_host.gen.h")
            check(r.returncode == 0, f"the header of view_host.ok in C++\n{r.stderr[:2000]}")

    def const_is_no_promise(self):
        """'const' in a view changes the check of the member and the type of a 'ref' to it, and no other byte: the emitter never keeps a value because of it."""
        rnd = random.Random(self.options.seed + 1)
        sources = {"view_host": (HERE / "view_host.ok").read_text(), "views": (HERE / "views.ok").read_text()}
        views = random_views.Views()
        while len(sources) < 42:
            states, _, programs = views.random_file(rnd, f"c{len(sources)}")
            if any(states.const.values()):
                sources[f"c{len(sources)}"] = views.source(self.tmp, f"c{len(sources)}", states) + "".join(p.ok_source() for p in programs)

        def rest(source, command):
            text = self.emitted(source, command)
            text, n = re.subn(r"/\* extern state .*?\n#endif\n", "", text, flags=re.S)
            check(n == len(re.findall(r"^extern state ", source, re.M)), f"{n} views in the C")
            text = re.sub(r"^( *)const (\w+ \w+ \*const ok_v_\w+ = &)", r"\1\2", text, flags=re.M)  # a 'ref' to a const member is a pointer to const
            return re.sub(r"0x[0-9a-f]{16}u|OK_H_\w+", "@", text)
        words = 0
        for name, source in sources.items():
            without, n = re.subn(r"(?<=: )const ", "", source)
            check(n > 0, f"{name}: no const member")
            words += n
            for command in "emit", "header":
                check(rest(source, command) == rest(without, command), f"{command} of {name}: 'const' changes more than the check of the members")
        print(f"{self.name()}: the C of {len(sources)} programs is the same without the 'const' of {words} members")

    # ---------------------------------------------------------------- C

    def program_headers(self):
        """Where the C headers of the program are, and the block against GCC PR 126313, in the C and in the header."""
        f, B = "fn f(x: Int) -> Int { return x; }\n", wrapv.BLOCK
        lines = lambda paths: "".join(f'#include "{p}"\n' for p in paths) + "\n" * bool(paths)
        # What a header can be called says nothing about the block.
        odd = ["wrapv.h", "OK_NO_GCC_WRAPV.h", "pragma-GCC/optimize.h", "a/b-1/x.y.h", "string.h", "_/-", "x..y/z.", "0.h"]
        programs = [([], {"root": f}), ([], {"root": "state S { x: U32 }\nfn f(s: S) -> F32 { return sqrt(f32(s.x)); }"}), (["a.h"], {"root": 'include "a.h";\n' + f}), (["a.h"], {"root": 'include "a.h"; include "a.h";\n' + f}),
                    (["z.h", "a.h", "m/a.h"], {"root": 'include "z.h";\ninclude "a.h";\ninclude "z.h";\ninclude "m/a.h";\ninclude "a.h";\n' + f}),
                    (["b.h", "a.h", "c.h", "d.h"], {"root": 'use one;\nuse two;\ninclude "a.h";\ninclude "d.h";\n' + f, "one": 'include "b.h";\ninclude "a.h";\nfn g() { }', "two": 'use one;\ninclude "c.h";\ninclude "b.h";\nfn h() { }'}),
                    ([f"h{i}.h" for i in range(256)], {"root": "".join(f'include "h{i}.h"; ' for i in range(256)) + f})]
        programs += [([p], {"root": f'include "{p}";\n' + f}) for p in odd] + [(odd, {"root": "".join(f'include "{p}";\n' for p in odd) + f})]
        for paths, files in programs:
            about, path = f"a program with {len(paths)} C headers: {paths[:4]}", self.program(files)
            text, header = self.compiler("emit", path), self.compiler("header", path)
            check(text.returncode == header.returncode == 0, f"{about}\n{text.stderr}{header.stderr}")
            text, header = text.stdout, header.stdout
            start = text.index("#include <string.h>\n\n") + len("#include <string.h>\n\n")
            old, wrong = text[:start] + lines(paths) + text[start:].replace(B + (lines(paths) + B) * bool(paths), "", 1), wrapv.without_block(text)[1]
            check(not wrong and wrapv.without_block(text)[0] == old and wrapv.without_block(text.encode("latin-1")) == (old.encode("latin-1"), None), f"{about}: {wrong or 'more is taken out than the block'}")
            check(wrapv.program_headers(text) == paths and text.count("#include \"") == len(paths), f"{about}: in the C are {wrapv.program_headers(text)[:9]}")
            check(text.startswith(old[:start] + B + (lines(paths) + B) * bool(paths)), f"{about}: the start of the C\n{text[:1500]}")
            check(re.findall(r'^#include "(.*)"$', header, re.M) == paths, f"{about}: in the header are {re.findall(r'^ *# *include.*', header, re.M)[:20]}")
            check(B not in header and not any(m in re.sub(r'^#include ".*"$', "", header, flags=re.M) for m in wrapv.MARKS), f"{about}: a block in the header")
            # Each of these is refused.
            head, tail, P = old[:start], old[start + len(lines(paths)):], lines(paths)
            changed = B.replace("PR 126313", "PR 126314")
            bad = {"no block": old, "three": head + B + P + B + B + tail, "behind the definitions": head + P + "#define X 1\n" + B + tail, "in front of all": B + old, "in front of the includes of ok": head.replace("#include <inttypes.h>\n", B + "#include <inttypes.h>\n") + P + tail,
                   "another block": head + changed + P + B * bool(paths) + tail, "one more at the end": text + B, "one more #include": text + '#include "late.h"\n', "one more, indented": text + "  # include <late.h>\n", "one more between the functions": text.replace("\nint ok_fn_", '\n#include "late.h"\nint ok_fn_', 1),
                   "a stray directive": text + '#pragma GCC optimize ("O1")\n', "one in front": text.replace("#include <inttypes.h>\n", "#pragma GCC reset_options\n#include <inttypes.h>\n"), "a header of the program in front": text.replace("#include <inttypes.h>\n", '#include "x.h"\n#include <inttypes.h>\n'),
                   "an odd header in front": text.replace("#include <inttypes.h>\n", "#include <x.h>\n#include <inttypes.h>\n"), "code in front": text.replace("#include <inttypes.h>\n", "int x;\n#include <inttypes.h>\n"), "no empty line in front": text.replace("#include <string.h>\n\n", "#include <string.h>\n", 1),
                   "another include of ok at the end": text.replace("#include <stdio.h>\n#include <string.h>\n", "#include <string.h>\n#include <stdio.h>\n")}
            if paths:
                between = lambda b: head + B + b + B + tail
                bad |= {"only the first": head + B + P + tail, "only the second": head + P + B + tail, "both in front": head + B + B + P + tail, "both behind": head + P + B + B + tail, "the second behind the definitions": head + B + P + "#define X 1\n" + B + tail,
                        "the first not whole": head + changed + P + B + tail, "the second not whole": head + B + P + changed + tail, "no empty line behind them": between(P[:-1]), "two empty lines": between(P + "\n"), "an empty line in front of them": between("\n" + P), "<> between": between("#include <a.h>\n" + P),
                        "a comment between": between("/* x */\n" + P), "a comment behind one": between(P.replace("\n", " /* x */\n", 1)), "a directive between": between("#pragma GCC reset_options\n" + P), "code between": between("int x;\n" + P), "a path upwards": between('#include "../a.h"\n' + P), "an absolute one": between('#include "/a.h"\n' + P),
                        "two on a line": between(P.replace('"\n', '" "x.h"\n', 1)), "an indented one": between(" " + P)}
            else:
                bad |= {"two without a C header": head + B + B + tail, "an empty line between them": head + B + "\n" + B + tail}
            for what, c in bad.items():
                check(c != text and wrapv.without_block(c)[1] and wrapv.without_block(c)[0] == c, f"{about}: without_block takes {what}")
        for name in "views", "view_host":
            check(wrapv.without_block(self.generate(HERE / f"{name}.ok").read_text())[1] is None, f"the block in the C of {name}.ok")
        if self.name() == "default":
            print(f"{len(programs)} programs with 0 to 256 C headers: the block once, or before them and behind them; {len(bad)} ways to have it wrong are refused for each with a C header")

    def compiled_text(self):
        source = 'include "sub-1/t_2.x.h";\ninclude "t.h";\nextern const N = -1;\nextern state t { b: const F32[2], a: U32, p: F32[] len a }\nstate S as t_s { v: t, k: I64, vs: t[2], c: Char }\n'
        more = "state Q { v: t, p: F32[] len v.a, s: S, w: F32[] len s.k }\n"
        blank = lambda text: re.sub(r"0x[0-9a-f]{16}u", "0x@u", text)
        for command in "emit", "header":
            text = blank(self.emitted(source + "fn f(s: S) { }", command))
            check(cases.VIEW_C in text and cases.AS_C in text, f"the C of a view and of a state around it\n{text}")
            check('#include "sub-1/t_2.x.h"\n#include "t.h"\n' in text and text.index('"t.h"') > text.index("#include <stdint.h>") and text.index('"t.h"') < text.index("extern \"C\"" if command == "header" else "#define OK_OK"), f"the place of the headers\n{text[:900]}")
            check('OK_LAYOUT(OK_IS_INT(N) && (int64_t)(N) == (-INT64_C(1)), "N is not -1 in C, but in OkLang");' in text, f"a constant\n{text}")
        for use, wanted in cases.PARTS:
            text = self.emitted(source + more + "fn f(q: Q, s: mut S, r: S, i: Int, n: Int, v: Int, z: mut Size[], c: mut Char[]) -> Int { " + use + " }")
            at, body = 0, text[text.rindex("int ok_fn_f("):]
            for part in wanted:
                found = body.find(part, at)
                check(found >= 0, f"{part!r} is not in the C of {use}, or not in this order\n{body}")
                at = max(at, found + 1)
        signature = self.emitted(source + "fn f(m: mut t, c: Char[], d: mut Void[], z: Size[], s: mut S[]) { }", "header")
        check("int ok_fn_f(struct t *ok_p_m, const char *ok_p_c, int64_t ok_n_c, void *ok_p_d, int64_t ok_n_d, const size_t *ok_v_z, int64_t ok_n_z, struct t_s *ok_v_s, int64_t ok_n_s);" in signature, f"the signature\n{signature[-600:]}")
        # Nothing of this is in the C of a program that does not use it.
        for source_ in "fn f(x: Int) -> Int { return x; }", "state S { x: U8, p: F32[] len n, n: I32 }\nfn f(s: S) -> Int { return s.p[1] == 1.0 and s.x == 1; }".replace("-> Int", "-> Bool"):
            text = self.emitted(source_) + self.emitted(source_, "header")
            check(not re.search(r"OK_IS|OK_APART|OK_ALIGNOF|size_extent|OK_VIEW", text), f"C for views in a program without one\n{text}")
        # The guard of a header is that of its interface: with another constant or another C header it is not the same.
        guards = {re.search(r"#ifndef (OK_H_\w+)", self.emitted(f"{text}\nfn f() {{ }}", "header"))[1] for text in ("", "extern const N = 1;", "extern const N = 2;", "extern const M = 1;", 'include "a.h";', 'include "b.h";', 'include "a.h"; include "b.h";', "extern state V { x: U8 }", "extern state V { x: const U8 }", "state V { x: U8 }", "state V as W { x: U8 }", "state V as U { x: U8 }")}
        check(len(guards) == 12, f"{len(guards)} guards")
        # The same view in two files is fine, another one is not; and a struct that C has completed cannot be defined again.
        (self.tmp / "t.h").write_text("#ifndef T_H\n#define T_H\n#include <stdint.h>\nstruct t { float b; uint32_t a; }; struct u;\n#endif\n")
        views = {"one": "extern state t { b: F32, a: U32 }", "two": "extern state t { b: F32, a: U32 }", "three": "extern state t { a: U32 }", "four": "extern state t { a: U32, b: F32 }", "five": "state T as u { a: U32 }", "six": "state T as u { a: I32 }", "seven": "state T as t { b: F32, a: U32 }"}
        for name, text in views.items():
            self.generate(self.program({name: f'include "t.h";\n{text}\nfn {name}() {{ }}'}, name))
        for names, message in (("one", "two"), None), (("one", "one"), None), (("one", "three"), "another OkLang file has another view of struct t"), (("four", "one"), "another OkLang file has another view of struct t"), (("one", "five"), None), (("five", "six"), "another OkLang file declares state T with other fields"), (("seven",), "redefinition of"):
            (self.tmp / "both.c").write_text("".join(f'#include "{n}.h"\n' for n in names) + "int main(void) { return 0; }\n")
            r = run(*CC, *C_FLAGS, "-I", self.tmp, "-fsyntax-only", self.tmp / "both.c")
            check(r.returncode == 0 if message is None else r.returncode != 0 and message in r.stderr, f"the headers of {names}: {r.stderr[:500]}")
        # What a C compiler could warn about; the build has -Werror.
        (self.tmp / "warn.names.h").write_text("#pragma once\n#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\nstruct win { size_t n; const size_t cn; char c; char s[4]; void *v; const char *p; size_t *z; bool f; };\n")
        self.generate(self.program({"warn": """include "warn.names.h";
extern state win { n: Size, cn: const Size, c: Char, s: Char[4], v: mut Void[] len n, p: Char[] len cn, z: mut Size[] len 3, f: Bool }
fn many(x: Void[], y: mut Char[], z: mut Size[]) -> Int { z[0] = 0; z[1] = 65535; z[2] = 65536; z[1] = 4294967295; z[1] = 4294967296; z[2] = 9223372036854775807; fill(z, 0); fill(z, 1); fill(y, 0); fill(y, 255); copy(y, y); copy(z, z); return len(x) + z[0] + y[0]; }
fn cmp(w: win) -> Bool { return w.n > 9223372036854775806 or w.n >= 0 or w.n < 0 or w.c > 255 or w.c < 0 or w.s[0] == 256 or w.cn == -1 or len(w.v) < 5000000000 or len(w.p) > -1 or w.z[2] >= 0 or w.n == w.n or 4294967296 > w.n; }
fn put(w: mut win, v: Int) { w.n; }
fn puts2(w: mut win, v: Int, x: mut F32[]) { w.z[0] = w.n; w.z[1] = len(w.v); w.z[2] = v & 65535; w.c = w.s[0]; w.s[1] = v & 255; w.s[2] = v & 256; w.z[0] = w.c; w.z[0] = v; w.f = is_null(w.v) == is_null(w.v); x[0] = f32(w.n) + f32(w.c); drop many(w.v, w.s, w.z); drop many(x, w.s, w.z); drop many(w.z, w.s[0..0], w.z[0..3]); }
fn loops(w: mut win, x: mut F32[], c: mut Char[], z: mut Size[]) { for i in 0..w.n { x[i] = f32(z[i]) + f32(c[i]); } for i in 0..99 { c[i] = 1; z[i] = i; } for i in 0..len(z) { z[i] = z[i] + 1; } for i in w.c..w.n { c[i] = c[i + 1]; } for i in 0..w.n { c[i + 1] = c[i + 2]; } for i in 0..len(w.v) { w.s[i & 3] = i & 255; } for p in 0..2 { for i in len(c)..len(c) { c[i] = 1; } for i in 0..4294967296 { z[i] = 1; } } }""".replace("fn put(w: mut win, v: Int) { w.n; }\n", "")}))
        for level in "-O0", "-O1", "-O2", "-O3":
            self.compile_module("warn", [level], *WARNINGS)

    HEADER = """#include <stdint.h>
struct tr { float *buf[2]; uint32_t frames; int32_t pos, len; float start, step; };
struct mixer { struct tr trk[8]; float *out[4]; uint32_t block; };
"""

    def same_loops(self):
        """Condition K3b-G0 for structs of C: the functions that get their buffers have the same C as ever, and the same vectorized loops."""
        (self.tmp / "m.h").write_text(self.HEADER)
        kernels = {}
        for name, source in ("viewed", 'include "m.h";\nextern state tr { buf: mut F32[2][] len frames, frames: U32, start: F32, step: F32, pos: I32 }\nextern state mixer { trk: tr[8], out: mut F32[4][] len block, block: U32 }\n' + self.KERNELS +
                             "fn run(m: mut mixer, b: Int, t: Int) { ref c = m.trk[t]; let n = m.block; mix_add_ramp(m.out[b], c.buf[1], c.start, c.step, c.pos, n); mix_add(m.out[b][0..n], c.buf[0], c.start, n); mix_scale(m.out[b], 0.5, n); }\n"), ("params", self.WITH_BUFFERS):
            text = self.generate(self.program({name: source})).read_text()
            lines = text.splitlines()
            r = run(*CC, *C_FLAGS, "-O3", "-ffp-contract=off", "-I", self.tmp, *(["-Rpass=loop-vectorize"] if "clang" in run(*CC, "--version").stdout else ["-fopt-info-vec-optimized"]), "-c", "-o", self.tmp / "vec.o", self.tmp / f"{name}.gen.c")
            found = {int(n) for n in re.findall(rf"{name}\.gen\.c:(\d+):\d+: (?:remark: vectorized loop|optimized: *loop vectorized)", r.stderr + r.stdout)}
            for k in "mix_add", "mix_add_ramp", "mix_scale":
                part = self.kernel(text, k)
                start = text[:text.index(part)].count("\n") + 1
                first = next(n for n in range(start, start + part.count("\n")) if "for (int64_t ok_v_i" in lines[n - 1])
                kernels.setdefault(k, []).append((part, first in found))
        for k, (a, b) in kernels.items():
            check(a == b and a[1], f"{k}: the same C and a vectorized loop with a view as with buffers: {a[0] == b[0]}, {a[1]}, {b[1]}")

    def limits(self):
        def answer(source, ok, message, about):
            r = self.compiler("check", self.program({"root": source}))
            check((r.returncode == 0) == ok and (ok or message in r.stderr) and r.stderr.count("\n") == (not ok), f"{about}\n{r.stderr[:300]}")
        f = "fn f() { }\n"
        for n, ok in (256, True), (257, False):
            answer("".join(f'include "h{i}.h"; ' for i in range(n)) + f, ok, "more than 256 C headers in the program", f"{n} headers")
            answer(f"extern state S {{ {', '.join(f'x{i}: U8' for i in range(n))} }}\n" + f, ok, "more than 256 fields", f"{n} fields in a view")
        answer("".join(f'include "h{i % 256}.h"; ' for i in range(2000)) + f, True, "", "the same headers again and again")
        answer(f'include "{"a" * 1022}.h"; ' + f, True, "", "a path with 1024 bytes")
        answer(f'include "{"a" * 1023}.h"; ' + f, False, "Text literal is longer than 1024 bytes", "a path with 1025 bytes")
        for n, ok in (1024, True), (1025, False):
            answer("".join(f"extern const C{i} = {i};\n" for i in range(n)) + f, ok, "more than 1024 constants", f"{n} constants")
        for n, ok in (256, True), (257, False):
            answer("".join(f"extern state S{i} {{ a: U8 }}\n" for i in range(n)) + f, ok, "more than 256 records and states", f"{n} views")
        answer("extern state S { a: U8[2147483647] }\n" + f, True, "", "2^31 - 1 bytes in a view")
        answer("extern state S { a: U8[2147483648] }\n" + f, False, "a state can have at most 2147483647 bytes", "2^31 bytes in a view")
        answer("extern state S { a: U8 }\nstate T { s: S[2147483647] }\n" + f, True, "", "as many views as could fit")  # the C compiler knows better:
        answer("extern state S { a: U8 }\nstate T { s: S[2147483647], b: U8 }\n" + f, False, "a state can have at most 2147483647 bytes", "and one more byte")
        (self.tmp / "t.h").write_text("#pragma once\nstruct S { unsigned char a, b; };\n")
        for n, ok in (1073741823, True), (1073741824, False):
            self.generate(self.program({"large": f'include "t.h";\nextern state S {{ a: U8 }}\nstate T {{ s: S[{n}] }}\nfn f(t: T) {{ }}'}))
            r = run(*CC, "-std=c11", "-I", self.tmp, "-fsyntax-only", "-DOK_NO_MAIN", self.tmp / "large.gen.c")
            check((r.returncode == 0) == ok and (ok or "OkLang needs another layout of state T" in r.stderr), f"a state with {2 * n} bytes: {r.stderr[:400]}")
        # The largest view: the pairs of its fields are a text that the C compiler gets through.
        (self.tmp / "t.h").write_text(f"#pragma once\nstruct S {{ {' '.join(f'unsigned char x{i};' for i in range(256))} }};\n")
        self.generate(self.program({"most": f"include \"t.h\";\nextern state S {{ {', '.join(f'x{i}: U8' for i in reversed(range(256)))} }}\nfn f(s: S) {{ }}"}))
        self.compile_module("most", ["-O1"])
        for text in 'include "a.h"; ' * 50000, "extern " * 100000, "extern state S { x: const " * 50000, 'include "' + "a/" * 500 + '";', "extern const X = " + "(" * 100000, "state S as " * 50000, "extern state S { " + "x: Size," * 100000:
            answer(text, False, "", f"{text[:30]}...")

    def guide(self):
        """The examples of the guide with a C header compile, with a header that has what they view."""
        guide = (v8.ROOT / "GUIDE.md").read_text()
        blocks = [b for b in re.findall(r"^```\n(.*?)^```$", guide, re.M | re.S) if re.match(r"include \"", b) and re.search(r"^fn ", b, re.M)]  # not one with only declarations: see externs.py
        check(len(blocks) >= 1, f"{len(blocks)} examples with a C header in GUIDE.md")
        headers = dict(re.findall(r"^~~~c\n/\* (\S+): .*?\n(.*?)^~~~$", guide, re.M | re.S))
        for i, text in enumerate(blocks):
            for path in re.findall(r'^include "(.*)";', text, re.M):
                check(path in headers, f"{path} is not in GUIDE.md")
                (self.tmp / path).parent.mkdir(parents=True, exist_ok=True)
                (self.tmp / path).write_text(f"#ifndef G{i}\n#define G{i}\n{headers.get(path, '')}#endif\n")
            path = self.program({f"view{i}": text}, f"view{i}")
            self.generate(path)
            self.compile_module(path.stem, ["-O2"], *WARNINGS)

    def is_complete(self, source):  # a changed view has no struct in C that fits
        return not re.search(rb"\b(include|extern)\b", source)

    def malformed(self):
        head = 'include "a.h";\n'
        sources = [line + cases.F for line, _, _ in cases.DECLARATIONS] + [head + line for line, _, _ in cases.FUNCTIONS] + [text for text, _ in cases.VALID] \
            + [cases.BYTES_HEAD + cases.BYTES_FUNCTION + "\n".join(cases.TAKEN) + "}", cases.PROTECTED_HEAD + cases.PROTECTED_FUNCTION + cases.STILL_FINE + "}", (HERE / "views.ok").read_text(), (HERE / "view_host.ok").read_text()] * 12
        rnd = random.Random(self.options.seed)
        views = random_views.Views()
        for i in range(30):
            states, _, programs = views.random_file(rnd, f"p{i}")
            sources += [views.source(self.tmp, f"p{i}", states) + "".join(p.ok_source() for p in programs)] * 4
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
            for step in tests.errors, tests.valid, tests.bytes, tests.protected, tests.routes, tests.views, tests.member_types, tests.targets, tests.small, tests.layout, tests.twins, tests.edges, tests.interface, tests.hosts, tests.const_is_no_promise, tests.program_headers, tests.compiled_text, tests.same_loops, tests.limits, tests.guide:
                step()
        tests.malformed()
        print(f"{len(cases.DECLARATIONS) + len(cases.FUNCTIONS)} declarations that are refused, {len(cases.NOT_TAKEN)} arguments, and {len(cases.PROTECTED) + len(cases.NOT_PLAIN)} statements that would change what only C changes, or copy a view")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
