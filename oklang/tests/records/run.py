#!/usr/bin/env python3
"""Tests of records and `ok header` (v0.6), with src/ok.c: python3 tests/records/run.py

Needs a C compiler ($CC, else cc) whose -fsanitize=address,undefined works. Uses
a temporary directory only. Everything runs for both builds of the compiler, the
default one and -DOKLANG_OPTIMIZE, and the C of the latter also without the
builtin functions of the C compiler.

  --old OK_C      also compare the C of the default build with that of an older ok.c,
                  and use the older one as the reference for the optimized build;
                  ../v8/old.py makes the sources of v0.5 and v0.6. The block against an
                  error of GCC (../v8/wrapv.py) is taken out of the new C first
  --rounds N      number of random programs (fuzz.py) that run; 40 if omitted
  --seed N        seed of the first one
"""
import argparse
import concurrent.futures
import hashlib
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
import differ
import fuzz

HERE = pathlib.Path(__file__).resolve().parent
sys.path.append(str(HERE.parent / "v8"))
import wrapv

ROOT = HERE.parent.parent  # oklang/
CC = shlex.split(os.environ.get("CC", "cc"))
C_FLAGS = ["-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Werror"]
# Below the block against an error of GCC 14 to 16 (../v8/wrapv.py) GCC reports no signed overflow, and with -O1 there is no such error.
SANITIZE = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", wrapv.OFF]
MODES = [SANITIZE, ["-O2"], ["-O3"]]
PORTABLE = ["-DOK_NO_BUILTINS"]
# Builds of ok.c: its flags, and what the C that it emits is compiled with.
BUILDS = {"default": ([], MODES), "optimized": (["-DOKLANG_OPTIMIZE"], MODES + [SANITIZE + PORTABLE, ["-O3"] + PORTABLE])}
# The C that the v0.5 compiler gave for v5.ok.
V5_SHA256 = "a5e5abd894705ff4400f5ec9d29be5d2c620ae9a4fdbeb1262d7e5ace6b8518b"

R = "record Edit { rating: Int, pick: Bool }\n"  # line 1 of most programs below
USAGE = "Edit { rating: Int, pick: Bool }"


def body(statements, head="fn f(e: Edit, n: Int, b: Bool) -> Int"):
    return R + head + " {\n" + statements + "\n}\n"


# Program, position and message. Statements start at line 3.
ERRORS = [
    # Declarations
    ("record Edit { }\nfn f() -> Int { return 1; }", "1:15", "expected a field name but found '}'"),
    ("record Edit { a: Int, }\nfn f() -> Int { return 1; }", "1:23", "expected a field name but found '}'"),
    ("record Edit { a: Int b: Int }", "1:22", "expected ',' or '}' but found 'b'"),
    ("record Edit { a: Int, b: Bool, a: Int }", "1:32", "field 'a' is already declared"),
    ("record Edit { a }", "1:17", "expected ':' and a type after the field name but found '}'"),
    ("record Edit { let: Int }", "1:15", "expected a field name, but 'let' is a reserved word"),
    ("record Bool { a: Int }", "1:8", "expected a record name, but 'Bool' is a reserved word"),
    ("record File { a: Int }", "1:8", "'File' is a built-in type"),
    ("record { a: Int }", "1:8", "expected a record name but found '{'"),
    (R + R, "2:8", "record 'Edit' is already declared at line 1, column 8"),
    (R, "2:1", "a file needs at least one function"),
    (R + "x", "2:1", "expected 'fn', 'record' or end of file but found 'x'"),
    (R[:-1] + ";", "1:40", "expected 'fn', 'record' or end of file but found ';'"),
    ("fn f() -> Int { record E { a: Int } return 1; }", "1:17", "expected 'let', 'var'"),
    ("record R { " + ", ".join(f"f{i}: Int" for i in range(65)) + " }", "1:642", "more than 64 fields"),
    ("".join(f"record R{i} {{ a: Int }}\n" for i in range(257)), "257:1", "more than 256 records"),
    ("record " + "R" * 64 + " { a: Int }", "1:8", "name is longer than 63 characters"),
    # Types
    ("fn f(e: Edit) -> Int { return 1; }\n" + R, "1:9", "File or a record declared above) but found 'Edit'"),
    ("fn f() -> Edit { return 1; }", "1:11", "expected a type (Int, Text, Bool or a record declared above) but found 'Edit'"),
    ("fn f() -> Bytes { return 1; }", "1:11", "only a parameter can have type Bytes"),
    (body("return e;"), "3:8", "function 'f' returns Int, but this value is Edit"),
    (body("return n;", "fn f(n: Int) -> Edit"), "3:8", "function 'f' returns Edit, but this value is Int"),
    (R + "record Same { rating: Int, pick: Bool }\nfn f(e: Edit) -> Same { return e; }", "3:32",
     "function 'f' returns Same, but this value is Edit"),
    (R + "fn g(e: Edit) -> Int { return 1; }\nfn f(n: Int) -> Int { return g(n); }", "3:32",
     "argument 1 of g(e: Edit) must be Edit but is Int"),
    (R + "fn g(n: Int) -> Int { return 1; }\nfn f(e: Edit) -> Int { return g(e); }", "3:33",
     "argument 1 of g(n: Int) must be Int but is Edit"),
    (body("let x: Int = e; return 1;"), "3:14", "'x' is declared Int but its value is Edit"),
    (body("let x: Edit = n; return 1;"), "3:15", "'x' is declared Edit but its value is Int"),
    (body("let x = if b then e else n; return 1;"), "3:26", "but 'then' gives Edit and 'else' gives Int"),
    (body("return if e == e then 1 else 2;"), "3:13", "records cannot be compared; compare their fields"),
    (body("let x = e != e; return 1;"), "3:11", "records cannot be compared; compare their fields"),
    (body("let x = e == n; return 1;"), "3:11", "the left is Edit and the right is Int"),
    (body("return e + 1;"), "3:10", "'+' needs Int operands, but the left side is Edit"),
    (body("return min(e, 1);"), "3:12", "argument 1 of min(a, b) must be Int but is Edit"),
    (body("return len(e);"), "3:12", "must be a Bytes or Samples parameter but is Edit"),
    (body("return e[0];"), "3:8", "'e' is Edit; only Bytes and Samples have elements"),
    (body("for i in e..n { } return 1;"), "3:10", "a loop bound must be Int but is Edit"),
    (body("if e { return 1; } return 2;"), "3:4", "'if' condition must be Bool but is Edit"),
    (body("if Edit { rating: 1, pick: b } { return 1; } return 2;"), "3:4", "'if' condition must be Bool but is Edit"),
    # Literals
    (body("let x = Edit { rating: 1 }; return 1;"), "3:26", "field 'pick' is missing; a literal gives every field: " + USAGE),
    (body("let x = Edit { }; return 1;"), "3:16", "field 'rating' is missing"),
    (body("let x = Edit { rating: 1, }; return 1;"), "3:27", "expected a field name but found '}'"),
    (body("let x = Edit { pick: b, rating: 1 }; return 1;"), "3:16",
     "expected field 'rating' but found 'pick'; a literal gives every field once, in this order: " + USAGE),
    (body("let x = Edit { rating: 1, rating: 1 }; return 1;"), "3:27", "expected field 'pick' but found 'rating'"),
    (body("let x = Edit { rating: 1, picked: b }; return 1;"), "3:27", "there is no field 'picked' in " + USAGE),
    (body("let x = Edit { rating: 1, pick: b, more: 1 }; return 1;"), "3:34", "there are no more fields"),
    (body("let x = Edit { rating: 1, pick: b, }; return 1;"), "3:34", "there are no more fields"),
    (body("let x = Edit { rating: 1 pick: b }; return 1;"), "3:26", "expected ',' and the next field but found 'pick'"),
    (body("let x = Edit { rating, pick }; return 1;"), "3:22", "expected ':' and a value after the field name but found ','"),
    (body("let x = Edit { 1, b }; return 1;"), "3:16", "expected a field name but found '1'"),
    (body("let x = Edit { rating: b, pick: b }; return 1;"), "3:24", "field 'rating' of Edit is Int, but this value is Bool"),
    (body("let x = Edit { rating: 1, pick: 1 }; return 1;"), "3:33", "field 'pick' of Edit is Bool, but this value is Int"),
    (body('let x = Edit { rating: "1", pick: b }; return 1;'), "3:24", "field 'rating' of Edit is Int, but this value is Text"),
    (body("let x = Edit { rating: e, pick: b }; return 1;"), "3:24", "field 'rating' of Edit is Int, but this value is Edit"),
    (body("let x = Edit { rating: y, pick: b }; return 1;"), "3:24", "unknown name 'y'"),
    (body("let x = Edot { rating: 1, pick: b }; return 1;"), "3:9", "unknown record 'Edot'; it must be declared above"),
    (body("let x = Edit; return 1;"), "3:9", "unknown name 'Edit'"),
    (body("return Edit(1, b);"), "3:12", "unknown function 'Edit'"),
    # Fields
    (body("return e.picked;"), "3:10", "there is no field 'picked' in " + USAGE),
    (body("return e.pick;"), "3:8", "function 'f' returns Int, but this value is Bool"),
    (body("return n.rating;"), "3:8", "'n' is Int; only a record has fields"),
    (body("return x.rating;"), "3:8", "unknown name 'x'"),
    (body("return (e).rating;"), "3:11", "a field can only be read from a name"),
    (body("return Edit { rating: 1, pick: b }.rating;"), "3:35", "a field can only be read from a name"),
    (R + "fn g(e: Edit) -> Edit { return e; }\nfn f(e: Edit) -> Int { return g(e).rating; }", "3:35",
     "a field can only be read from a name"),
    (body("return e.0;"), "3:10", "expected a field name after '.' but found '0'"),
    (body("return e.;"), "3:10", "expected a field name after '.' but found ';'"),
    (body("return .5;"), "3:8", "expected an expression but found '.'"),
    # Nothing changes
    (body("e.rating = 1; return 1;"), "3:1", "a record never changes, so its fields cannot be assigned"),
    (body("e = Edit { rating: 1, pick: b }; return 1;"), "3:1", "'e' is a parameter and cannot be assigned"),
    (body("let x = e; x = e; return 1;"), "3:12", "'x' is a 'let' and cannot be assigned"),
    # Names: the start of a literal is never ambiguous
    (R + "fn f(Edit: Bool) -> Int { return 1; }", "2:6", "'Edit' is a record; parameters, variables and loop indexes"),
    (body("let Edit = 1; return 1;"), "3:5", "'Edit' is a record"),
    (body("var Edit = 1; return 1;"), "3:5", "'Edit' is a record"),
    (body("for Edit in 0..1 { } return 1;"), "3:5", "'Edit' is a record"),
]

# Valid programs with surprising names or layout, and what check prints.
VALID = [
    ("fn record(record: Int) -> Int { let field = record; return field; }", "fn record(record: Int) -> Int"),
    ("fn f(Edit: Bool) -> Int { if Edit { return 1; } return 2; }\n" + R + "fn g(e: Edit) -> Edit { return e; }",
     "fn g(e: Edit) -> Edit"),
    (R + "fn Edit(rating: Int) -> Edit { return Edit { rating: rating, pick: rating==1 }; }", "fn Edit(rating: Int) -> Edit"),
    ("record len { len: Int, step: Bool, record: Int }\nfn var(for: len) -> Int { let x = for.len; for in in 0..for.record step "
     "for.len { if for.step { return in; } } return x; }", "fn var(for: len) -> Int"),
    ("record\nR\n{\n a // comment\n : Int }\nfn f ( r : R ) -> Int { return r // c\n . a ; }", "fn f(r: R) -> Int"),
    (R + "fn f(e: Edit) -> Int { for i in e.rating..e.rating { return i; } return 0-e.rating; }", "fn f(e: Edit) -> Int"),
    ("record " + "R" * 63 + " { " + ", ".join("f" * 60 + f"{i:03}: Int" for i in range(64)) + " }\nfn f("
     + ", ".join(f"{'p' * 61}{i:02}: {'R' * 63}" for i in range(32)) + ") -> Int { return " + "p" * 61 + "31." + "f" * 60 + "063; }",
     "fn f("),
]

# Programs of the v0.1 mode, where nothing of the above exists.
V1_ERRORS = [
    (R + "fn f() -> Int { return 1; }", "1:1", "expected 'fn' but found 'record'"),
    ("fn f(a: Int) -> Int { return a.b; }", "1:31", "unexpected character '.'"),
    ("fn f(a: Edit) -> Int { return 1; }", "1:9", "expected a type (Int, Text or Bool) but found 'Edit'"),
    ("fn f() -> Int { return 1; }\n" + R, "2:1", "expected end of file after the function but found 'record'"),
]

failures = 0


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print("FAILED:", what)


def run(*argv, leaks=True):
    env = dict(os.environ, LC_ALL="C", **({} if leaks else {"ASAN_OPTIONS": "detect_leaks=0"}))
    return subprocess.run([str(a) for a in argv], capture_output=True, text=True, timeout=300, env=env)


def build(*argv):
    if "-c" not in argv:  # it links
        argv += "-lm",
    r = run(*CC, *argv)
    if r.returncode != 0 or r.stderr:
        sys.exit(f"{shlex.join(map(str, [*CC, *argv]))}\n{r.stdout}{r.stderr}")


class Tests:
    def __init__(self, tmp, options):
        self.tmp, self.options = tmp, options
        for name, (flags, _) in BUILDS.items():
            build(*C_FLAGS, *SANITIZE, *flags, "-o", tmp / name, ROOT / "src" / "ok.c")
        if options.old:
            build("-std=c11", "-O1", "-o", tmp / "old", options.old)
        self.use("default")

    def use(self, name):
        """The build of the compiler for the next tests, and the modes for its C."""
        self.ok = self.tmp / name
        self.modes = BUILDS[name][1]

    def compiler(self, command, path):
        return run(self.ok, command, path, leaks=False)  # it never frees memory

    def as_before(self, command, path):
        """The status and both texts, for a comparison with an older compiler: the C without the block against an error of GCC. No
        other byte is taken out, and the block must be there exactly once and in its place."""
        r = self.compiler(command, path)
        text, wrong = wrapv.without_block(r.stdout) if command.startswith("emit") and r.returncode == 0 else (r.stdout, None)
        check(not wrong, f"{command}: {wrong}: {path}")
        return r.returncode, text, r.stderr

    def generate(self, path):
        """Writes the C and the header of a program; returns the path of the C."""
        for command, suffix in ("emit", ".gen.c"), ("header", ".h"):
            r = self.compiler(command, path)
            if r.returncode != 0 or r.stderr:
                sys.exit(f"ok {command} {path}: {r.returncode}\n{r.stderr}")
            (self.tmp / (path.stem + suffix)).write_text(r.stdout)
        return self.tmp / (path.stem + ".gen.c")

    def compile_module(self, name, mode, *flags):
        out = self.tmp / (name + ".o")
        build(*C_FLAGS, *mode, "-DOK_NO_MAIN", *flags, "-include", self.tmp / (name + ".h"), "-c", "-o", out,
              self.tmp / (name + ".gen.c"))
        return out

    def errors(self):
        path = self.tmp / "bad.ok"
        for commands, table in (("check", "emit", "header"), ERRORS), (("check-v1", "emit-v1"), V1_ERRORS):
            for source, position, message in table:
                path.write_text(source)
                for command in commands:
                    r = self.compiler(command, path)
                    want = f"{path}:{position}: error: "
                    check(r.returncode == 1 and r.stdout == "" and r.stderr.startswith(want) and message in r.stderr
                          and r.stderr.count("\n") == 1,
                          f"{command}: {source!r}\n  want: {position}: {message}\n  got:  {r.returncode} {r.stdout[:80]}{r.stderr}")
        check(self.compiler("header-v1", path).returncode == 2, "header-v1 is not a command")
        check(self.compiler("header", self.tmp / "none.ok").returncode == 1, "header of a missing file")

    def valid(self):
        path = self.tmp / "good.ok"
        for source, signature in VALID:
            path.write_text(source)
            r = self.compiler("check", path)
            check(r.returncode == 0 and r.stdout.startswith(signature), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            if r.returncode == 0:
                self.generate(path)
                self.compile_module("good", ["-O1"])

    def guide(self):
        """Every complete example in the guide is valid and compiles."""
        guide = (ROOT / "GUIDE.md").read_text()
        examples = [b for b in re.findall(r"^```\n(.*?)^```$", guide, re.M | re.S) if re.match(r"// \w+\.ok: ", b)]
        check(len(examples) >= 4, "examples in GUIDE.md")
        for example in examples:
            name = re.match(r"// (\w+)", example)[1]
            path = self.tmp / f"{name}.ok"
            path.write_text(example)
            self.generate(path)
            self.compile_module(name, ["-O2"], "-D_GNU_SOURCE")

    def records(self):
        """The interface for C, with two modules that share a record type."""
        self.generate(HERE / "records.ok")
        self.generate(HERE / "shared.ok")
        for mode in self.modes:
            objects = [self.compile_module(name, mode) for name in ("records", "shared")]
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "records", HERE / "records.c", *objects)
            r = run(self.tmp / "records")
            check(r.returncode == 0 and not r.stderr, f"records.c {mode}\n{r.stdout}{r.stderr}")

    def header(self):
        """What stops the C compiler, and what does not."""
        def compiles(text, *flags):
            path = self.tmp / "host.c"
            path.write_text(text)
            return run(*CC, *C_FLAGS, *flags, "-I", self.tmp, "-c", "-o", self.tmp / "host.o", path)

        def module(name, source):
            path = self.tmp / (name + ".ok")
            path.write_text(source)
            return self.generate(path).read_text()

        module("one", R + "fn one(e: Edit) -> Edit { return e; }")
        module("two", "record Edit { pick: Bool, rating: Int }\nfn two(e: Edit) -> Edit { return e; }")
        changed = module("three", "record Edit { rating: Int, pick: Bool }\nfn one(e: Edit) -> Int { return e.rating; }")
        r = compiles('#include "one.h"\n#include "two.h"\nint x;\n')
        check(r.returncode != 0 and "declares record Edit with other fields" in r.stderr, "one name, two records")
        r = compiles('#include "one.h"\n#include "three.h"\nint x;\n')
        check(r.returncode != 0 and "conflicting types" in r.stderr, "one name, two functions")
        r = compiles(changed, "-DOK_NO_MAIN", "-include", self.tmp / "one.h")
        check(r.returncode != 0 and "conflicting types" in r.stderr, "a header that is not up to date")
        # No macro but the guards, and no name that is not from the program.
        text = (self.tmp / "records.h").read_text()
        check(all(re.match(r"OK_(H|REC)_", m) for m in re.findall(r"#define (\w+)", text)), "macros in the header")
        # Without a function that uses records in its interface there is a main.
        build(*C_FLAGS, "-o", self.tmp / "shared", self.tmp / "shared.gen.c")
        r = run(self.tmp / "shared", "7", "true")
        check(r.returncode == 0 and r.stdout == "7\n", "main of shared.ok")
        check("int main(" not in (self.tmp / "records.gen.c").read_text(), "main of records.ok")

    def v5(self):
        _, text, _ = self.as_before("emit", HERE / "v5.ok")
        check(hashlib.sha256(text.encode()).hexdigest() == V5_SHA256, "v5.ok: other C than v0.5 gave")
        self.generate(HERE / "v5.ok")
        self.compile_module("v5", ["-O2"], "-D_GNU_SOURCE")
        if not self.options.old:
            return
        old = self.tmp / "old"
        records = run(old, "check", HERE / "records.ok").returncode == 0  # v0.6: its programs keep their C too
        programs = sources(records, ("examples", "demo", "bench", "systems"))
        for i in range(self.options.rounds * 5):
            path = self.tmp / f"v5-{i}.ok"
            path.write_text(fuzz.Program(self.options.seed + i, records=records and i % 2 == 1).source)
            programs.append(path)
        for path in programs:
            for command in ("check", "emit", "check-v1", "emit-v1") + ("header",) * records:
                a = run(old, command, path)
                check((a.returncode, a.stdout, a.stderr) == self.as_before(command, path), f"{command} differs from --old: {path}")
        print(f"compared {len(programs)} programs with {self.options.old}")

    def optimized(self):
        """The interface and the messages of both builds are the same, and only one uses OK_BUILTINS."""
        for path in sources():
            for command in "check", "header":
                a, b = (run(self.tmp / build, command, path, leaks=False) for build in BUILDS)
                check(a.returncode == 0 and (a.stdout, a.stderr) == (b.stdout, b.stderr), f"{command} differs between the builds: {path}")
        a, b = (run(self.tmp / build, "emit", HERE / "ranges.ok", leaks=False).stdout for build in BUILDS)
        check("builtin" not in a and "BUILTIN" not in a, "builtin functions in the C of the default build")
        check(all(b.count(f"__builtin_{op}_overflow") == 1 for op in ("add", "sub", "mul")), "builtin functions of the optimized build")

    def differential(self):
        """The C of the optimized build does what the C of the default build (or of --old) does."""
        reference = self.tmp / ("old" if self.options.old else "default")
        jobs = []
        for path in sources():
            if run(reference, "check", path, leaks=False).returncode != 0:
                continue  # records, and an --old without them
            texts = [run(ok, "emit", path, leaks=False).stdout for ok in (reference, self.tmp / "optimized")]
            header = run(self.tmp / "optimized", "header", path, leaks=False).stdout
            names = re.findall(r"^int ok_fn_(\w+)\(", header, re.M)
            files = {"a.c": texts[0], "b.c": texts[1], "host.c": differ.host(path.read_text(), header, self.options.seed)}
            for i, mode in enumerate(self.modes):
                jobs.append((path, self.tmp / f"differ-{len(jobs)}", files, names, mode))
        with concurrent.futures.ThreadPoolExecutor(min(8, os.cpu_count() or 1)) as pool:
            counts = [sum(column) for column in zip(*pool.map(lambda job: self.differ(*job), jobs))]
        *statuses, given_up = counts
        print(f"compared {len(jobs)} builds of modules in {sum(statuses)} calls; by status: {statuses}; given up: {given_up}")
        check(all(statuses), "a status that no call gave")
        check(given_up * 50 < sum(statuses), "too many calls were given up")

    def differ(self, path, folder, files, names, mode):
        folder.mkdir()
        for name, text in files.items():
            (folder / name).write_text(text)
        for side, flags in ("a", ["-O2"]), ("b", mode):
            build("-std=c11", "-D_GNU_SOURCE", *flags, "-DOK_NO_MAIN", *(f"-Dok_fn_{n}={side}_{n}" for n in names), "-c", "-o",
                  folder / f"{side}.o", folder / f"{side}.c")
        sanitize = [f for f in mode if f.startswith("-fsanitize=")]
        build("-std=c11", "-D_GNU_SOURCE", "-O1", *sanitize, "-o", folder / "host", folder / "host.c", folder / "a.o", folder / "b.o")
        r = run(folder / "host")
        check(r.returncode == 0 and not r.stderr, f"{path} {mode}: {r.returncode}\n{r.stdout[-2000:]}{r.stderr[-4000:]}")
        return [int(n) for n in r.stdout.split()] if r.returncode == 0 else [0] * 9

    def random(self):
        """Random programs do what fuzz.py says they do."""
        traps = calls = 0
        for i in range(self.options.rounds):
            seed = self.options.seed + i
            program = fuzz.Program(seed)
            path = self.tmp / "random.ok"
            path.write_text(program.source)
            (self.tmp / "random.c").write_text(program.host())
            for name, (_, modes) in BUILDS.items():
                self.use(name)
                self.generate(path)
                for mode in modes if i % 4 == 0 else [m for m in modes if "-O3" not in m]:
                    build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "random", self.tmp / "random.c",
                          self.compile_module("random", mode, "-Wno-tautological-compare", "-Wno-self-assign"))  # x == x, x = x
                    r = run(self.tmp / "random")
                    check(r.returncode == 0 and r.stdout == "" and r.stderr == "",
                          f"random program, seed {seed}, {name} {mode}: {r.returncode}\n{r.stdout[:2000]}{r.stderr[:2000]}")
            calls += len(program.calls)
            traps += sum(1 for call in program.calls if call.status != 0)
        print(f"ran {self.options.rounds} random programs: {calls} calls, {traps} of them with a runtime error")


def sources(records=True, folders=("examples", "demo", "systems/base", "systems/current")):
    """The programs of these tests, and those in the given folders of oklang/."""
    found = [HERE / "v5.ok", HERE / "ranges.ok"] + [HERE / "records.ok", HERE / "shared.ok"] * records
    for folder in folders:
        found += [p for p in sorted((ROOT / folder).rglob("*.ok")) if records or "\nrecord " not in p.read_text()]
    return found


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--old")
    parser.add_argument("--rounds", type=int, default=40)
    parser.add_argument("--seed", type=int, default=1)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        tests.v5()
        for name in BUILDS:
            tests.use(name)
            for step in tests.errors, tests.valid, tests.guide, tests.records, tests.header:
                step()
        for step in tests.optimized, tests.differential, tests.random:
            step()
    print(f"{failures} failed" if failures else "ok")
    return failures != 0


if __name__ == "__main__":
    sys.exit(main())
