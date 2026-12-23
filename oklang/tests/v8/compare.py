#!/usr/bin/env python3
"""src/ok.c against the stored compiler of v0.7: python3 tests/v8/compare.py (make test-v7)

`check`, `header`, `emit`, `check-v1` and `emit-v1` of both emitters must give every
byte of output, every message and the exit status that ok-v7.c gives. Compared are
./ok, ./ok-opt, and builds of src/ok.c with AddressSanitizer and UBSan, for

  - every .ok file of the repository, and the programs in GUIDE.md,
  - every program that tests/run.sh, tests/records/run.py and tests/v7/run.py have
    in them, valid or not, also those with modules,
  - programs at the limits and with odd names (special_programs below),
  - random programs of all three generators, one part of them split into modules,
  - the same programs with a few tokens or bytes changed, most of them invalid.

Needs a C compiler ($CC, else cc) whose -fsanitize=address,undefined works. Nothing
is skipped: what is missing fails.

  --rounds N    random programs of each generator; 200 if omitted
  --seed N      seed of the first one
"""
import argparse
import collections
import concurrent.futures
import importlib.util
import os
import pathlib
import random
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
TESTS = HERE.parent
ROOT = TESTS.parent  # oklang/


def load(name, path):
    """A Python file as a module of that name: the tests have several run.py and fuzz.py."""
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


v7 = load("v7_run", TESTS / "v7" / "run.py")
buffers = load("buffer_fuzz", TESTS / "fuzz.py")
base, records_fuzz, host_programs = v7.base, v7.fuzz, v7.programs
import old

COMMANDS = "check", "header", "emit", "check-v1", "emit-v1"
EMITTERS = {"default": "ok", "optimized": "ok-opt"}  # as in base.BUILDS, and the binaries of the Makefile
ENV = dict(os.environ, LC_ALL="C", ASAN_OPTIONS="detect_leaks=0")  # it never frees everything


def output(ok, command, path):
    r = subprocess.run([str(ok), command, str(path)], capture_output=True, timeout=300, env=ENV)
    return r.returncode, r.stdout, r.stderr


def compare(tmp, path):
    """Whether v0.7 accepts the program, and what differs."""
    differ, valid = [], False
    for emitter, binary in EMITTERS.items():
        for command in COMMANDS:
            want = output(tmp / f"v7-{emitter}", command, path)
            valid |= command == "emit" and want[0] == 0
            for ok in ROOT / binary, tmp / emitter:
                got = output(ok, command, path)
                if got != want:
                    differ.append(f"{ok.name} {command} {path}\n  v0.7: {want[0]} {want[2][:300]!r}\n  now:  {got[0]} {got[2][:300]!r}")
    return valid, differ


# ---------------------------------------------------------------- programs of the tests

COLLECT = """#!/bin/sh
# Stands in for the compiler: keeps the program, and refuses it.
if [ $# -eq 2 ] && [ -f "$2" ]; then cat "$2" > "$(mktemp "$OK_COLLECT/XXXXXXXXXX")"; fi
exit 1
"""


def shell_programs(tmp):
    """What tests/run.sh gives to the compiler, in both modes."""
    folder = tmp / "collect"
    folder.mkdir()
    script = tmp / "collect.sh"
    script.write_text(COLLECT)
    script.chmod(0o755)
    for mode in "", "-v1":
        env = dict(os.environ, OK=str(script), OK_MODE=mode, OK_TEST_DIR=str(tmp / "shell"), OK_COLLECT=str(folder), CC="false")
        subprocess.run(["sh", str(TESTS / "run.sh")], capture_output=True, env=env)  # nothing passes, of course
    return sorted({p.read_bytes() for p in folder.iterdir()})


class Recorded(v7.Tests):
    """The tests of v0.6 and v0.7 with a compiler that also runs the stored one."""
    def compiler(self, command, path):
        r = super().compiler(command, path)
        name = next(n for n in EMITTERS if self.ok == self.tmp / n)
        want = output(self.tmp / f"v7-{name}", command, path)
        for ok in self.ok, ROOT / EMITTERS[name]:
            base.check(output(ok, command, path) == want, f"{ok} {command} {path}: differs from v0.7\n  v0.7: {want[0]} {want[2][:300]!r}")
        files = [path] if path.parent == self.tmp else sorted(path.parent.glob("*.ok"))
        self.programs.add(tuple((p.name, p.read_bytes()) for p in files if p.is_file()))
        return r

    def run_all(self):
        self.programs = set()
        for name in EMITTERS:
            self.use(name)
            for step in super(v7.Tests, self).errors, self.valid, self.errors, self.files, self.graphs:
                step()
        return len(self.programs)


# ---------------------------------------------------------------- programs at the limits

def fn(head, *statements):
    return f"fn {head} {{\n" + "\n".join(statements) + "\n}\n"


def special_programs():
    """(name, whether v0.7 accepts it, text). Each is here because a change of the compiler could go wrong there."""
    def assigned(n):  # v0.7 gives up a preflight when a loop assigns more than 1024 different names
        return fn("f(b: Bytes, n: Int) -> Int", "for i in 0..n {", "b[i] = 1;", *(f"if i == {k} {{ var a{k} = {k}; a{k} = i; }}" for k in range(n)),
                  "}", "return n;")

    def visible(n):
        return fn("f(n: Int) -> Int", *(f"let a{k} = n;" for k in range(n - 1)), f"return a{n - 2};")

    def operations(first, n):  # one more level per operation
        return "record R { x: Int }\n" + fn("g(n: Int) -> Int", "return n;") + \
            fn("f(b: Bytes, r: R, n: Int) -> Int", "return " + first + " + n" * n + ";")

    def subscripts(n):
        return fn("f(b: Bytes) -> Int", "return " + "b[" * n + "0" + "]" * n + ";")

    def loops(n, inner):
        return fn("f(b: Bytes, n: Int) -> Int", *(f"for i{k} in 0..n {{" for k in range(n)), inner, "}" * n, "return n;")

    long = "x" * 62
    names = [f"{long}{c}" for c in "abcdefghijklmnopqrstuvwxyz"]
    record = f"record {names[0]} {{ " + ", ".join(f"{'f' * 60}{i:03}: Int" for i in range(64)) + " }\n"
    fields = ", ".join(f"{'f' * 60}{i:03}: {names[1]}.{'f' * 60}{63 - i:03} + {i}" for i in range(64))
    words = "F32 F64 U8 I16 U64 mut state const extern export private inline rt include ref drop defer break continue handle nullable limit " \
            "max abs sqrt floor f32 trunc bytes text_len text_is copy fill clear is_null wrap_add wrap_mul while use host".split()
    yield from ((f"assigned-{n}", True, assigned(n)) for n in (1, 1023, 1024, 1025, 1100))
    yield "assigned-again", True, fn("f(b: Bytes, n: Int) -> Int", "for i in 0..n {", *("if i == 1 { var a = 1; a = 2; b[a] = 1; }", "if i == 2 { var a = 3; b[a] = 1; }") * 600,
                                     "b[i] = 1;", "}", "return n;")
    yield from ((f"visible-{n}", n <= 1024, visible(n)) for n in (1023, 1024, 1025))
    # An expression can be 100 levels high, and this is how high its deepest operand is.
    for first, levels in ("n", 0), ("r.x", 0), ("b[0]", 1), ("b[r.x]", 1), ("b[b[0]]", 2), ("g(n)", 1), ("g(b[r.x])", 2), ("len(b)", 1), ("-n", 1), ("(if n == n then n else r.x)", 2):
        yield from ((f"operations-{n}", n + levels <= 100, operations(first, n)) for n in (100 - levels, 101 - levels))
    yield from ((f"subscripts-{n}", n <= 99, subscripts(n)) for n in (50, 98, 99, 100, 101))
    yield from ((f"loops-{n}", n <= 98, loops(n, f"b[i0 + i{n - 1}] = i{n // 2} % 200;")) for n in (2, 3, 20, 98, 99, 100))
    # A 'let' behind a field is not computed by a preflight, one that an index names is.
    for index in "r.x", "a", "c", "min(r.x, a)", "clamp(c, 0, r.y)", "s.x", "s.x + i", "p.x", "p.x + i", "len(b) - i", "v", "w + i":
        for loop in "for i in 0..n {", "for i in p.x..p.y step 3 {", "for k in 0..n { for i in k..n step p.x {":
            yield "field", True, "record P { x: Int, y: Int }\n" + fn(
                "f(b: Bytes, d: Samples, p: P, n: Int) -> Int", "let s = P { x: n + 1, y: 2 };", "var v = n; var w = 3;", loop,
                "let a = i + n;", "let r = P { x: a * 2, y: a + 1 };", "let c = r.x + 1;", f"b[i] = 2; b[{index}] = 1; d[{index}] = b[{index}];", "v = v + 1;",
                "}" * loop.count("{"), "return n;")
    yield "long-names", True, record + fn(f"{names[2]}({names[1]}: {names[0]}, {names[3]}: Bytes, {names[4]}: Samples) -> {names[0]}",
                                          f"for {names[5]} in 0..len({names[3]}) step {names[1]}.{'f' * 60}000 {{ {names[3]}[{names[5]} + {names[1]}.{'f' * 60}001] = {names[4]}[{names[5]}]; }}",
                                          f"let {names[6]} = {names[0]} {{ {fields} }};", f"return {names[6]};")
    # 132 copies of a record with 64 fields: 64 KiB and more in one function
    small = "record R { " + ", ".join(f"a{i}: Int" for i in range(64)) + " }\n"
    yield "large-locals", True, small + fn("f(r: R) -> R", *(f"let r{k} = R {{ " + ", ".join(f"a{i}: r{k - 1 if k else ''}.a{63 - i}" for i in range(64)) + " };"
                                                            for k in range(132)), "return r131;")
    yield "long-text", True, fn("f(t: Text) -> Text", 'if t == "' + "\\\\\\\"?\\n" * 256 + '" { return "' + "y" * 1024 + '"; }', "return t;")
    yield "text-1025", False, fn("f(t: Text) -> Text", 'return "' + "y" * 1025 + '";')
    yield from ((f"parameters-{n}", n <= 32, fn(f"f({', '.join(f'p{i}: Int' for i in range(n))}) -> Int", f"return p{n - 1};")) for n in (32, 33))
    yield from ((f"fields-{n}", n <= 64, "record R { " + ", ".join(f"a{i}: Bool" for i in range(n)) + " }\n" + fn("f(r: R) -> Bool", f"return r.a{n - 1};")) for n in (64, 65))
    yield from ((f"functions-{n}", n <= 256, "".join(fn(f"f{i}() -> Int", f"return {f'f{i - 1}() + ' * (i > 0)}1;") for i in range(n))) for n in (256, 257))
    yield from ((f"records-{n}", n <= 256, "".join(f"record R{i} {{ x: Int }}\n" for i in range(n)) + fn(f"f(r: R{n - 1}) -> Int", "return r.x;")) for n in (256, 257))
    yield from ((f"names-{n}", n <= 63, fn(f"{'n' * n}({'p' * n}: Int) -> Int", f"return {'p' * n};")) for n in (63, 64))
    # The words of later versions are names in v0.7, in every place.
    yield "words", True, "".join(f"record {w} {{ {w}: Int }}\n" for w in words if w != "host") + fn("f(ref: Int) -> Int", "return ref;").replace("ref", "other")
    for w in words:
        yield f"word-{w}", True, fn(f"{w}({w}: Int) -> Int", f"return {w};") + \
            fn(f"g({w}: Bytes, n: Int) -> Int", f"{w}[0] = 1;", f"for i in 0..n {{ {w}[i] = {w}[n - i - 1]; }}", f"return {w}[0] + {w}(n) + len({w});") + \
            fn("h(n: Int) -> Int", f"var {w} = n;", f"{w} = {w} + 1;", f"for i in 0..{w} {{ {w} = {w} + i; }}", f"return {w}({w});")
    yield "call-or-loop", True, fn("f(ctx: Host, a: Bool, b: Bool) -> Int", "while (a) and b { return 1; }", "while (a) { return 2; }", "return 3;")
    yield "source-1-MiB", True, (fn("f(n: Int) -> Int", "return n;") + "//" + "x" * 2**20)[:2**20]
    yield "source-too-large", False, (fn("f(n: Int) -> Int", "return n;") + "//" + "x" * 2**20)[:2**20 + 1]
    # Much text and many operands: 40,000 elements in nested loops
    yield "many-elements", True, fn("f(b: Bytes, n: Int) -> Int", "for i in 0..n { for k in 0..n { for m in 0..n {", *("b[i + k] = b[m];",) * 20000, "b[n * n] = 1;",
                                    "}}}", "return n;")


def odd_files():
    """Files that are no programs."""
    yield from (b"", b"\n", b"\xef\xbb\xbf", b"\xef\xbb", b"\0", b"fn", b"fn f", b"fn f(", b"record", b"record R", b"record R {", b"use", b"use a", b"host", b"host fn",
                b'fn f() -> Text { return "', b'fn f() -> Text { return "\\', b"fn f() -> Int { return 9223372036854775808; }", b"fn f() -> Int { return -9223372036854775809; }",
                b"fn f() -> Int { return 99999999999999999999999999; }", b"//", b"/", b"/*", b"\xff" * 100, b"(" * 5000, b"fn f() -> Int { return " + b"(" * 5000,
                b"fn f() -> Int { return " + b"-" * 5000 + b"1; }", b"fn f() -> Int " + b"{ if true " * 5000, b"\r\n\t ", b"fn f() -> Int { return 1; }\0")


# ---------------------------------------------------------------- random programs

TOKEN = re.compile(rb'"(?:\\.|[^"\\\n])*"|\w+|->|\.\.|[=!<>]=|//[^\n]*|\s+|.', re.S)
EXTRA = [b"0", b"1", b"-", b"(", b")", b"{", b"}", b"[", b"]", b".", b"..", b",", b";", b":", b"->", b"=", b"==", b"<", b"+", b"*", b"/", b"%", b"and", b"not", b"if", b"then",
         b"else", b"let", b"var", b"for", b"in", b"step", b"while", b"return", b"fn", b"record", b"host", b"use", b"Int", b"Bool", b"Text", b"Bytes", b"Samples", b"File", b"Host",
         b"true", b"len", b"min", b"clamp", b"add_fits", b"sync", b"read_at", b"9223372036854775807", b"9223372036854775808", b'"a"', b"i", b"n", b"\x00", b"\x80", b"&", b"#"]


def changed(source, rnd):
    """The program with one to three changes. A name is mostly replaced by one of the same program."""
    tokens = TOKEN.findall(source)
    if not tokens:
        return b"?"
    words = [t for t in tokens if re.match(rb"\w", t)] or EXTRA
    for _ in range(rnd.choice([1, 1, 1, 2, 3])):
        i, r = rnd.randrange(len(tokens)), rnd.random()
        if r < 0.45:  # another word in the place of a word
            places = [k for k, t in enumerate(tokens) if re.match(rb"\w", t)]
            if places:
                tokens[rnd.choice(places)] = rnd.choice(words)
        elif r < 0.6:
            tokens[i] = rnd.choice(EXTRA)
        elif r < 0.7:
            tokens[i] = b""
        elif r < 0.8:
            tokens.insert(i, rnd.choice([b" " + rnd.choice(EXTRA) + b" ", rnd.choice(tokens)]))
        elif r < 0.9:
            k = rnd.randrange(len(tokens))
            tokens[i], tokens[k] = tokens[k], tokens[i]
        elif r < 0.95:
            tokens = tokens[:i] or [b"?"]
        else:
            t = bytearray(tokens[i] or b"?")
            t[rnd.randrange(len(t))] = rnd.randrange(256)
            tokens[i] = bytes(t)
    return b"".join(tokens)


NO_USE = "random programs without a needed 'use'"


def random_programs(rounds, seed):
    """The group and {file: text} for each; the first file is the given one."""
    for i in range(seed, seed + rounds):
        rng = random.Random(i)
        program = host_programs.HostProgram(i)
        files, single, missing = host_programs.split(program.source, i)
        files = {"random": files["random"], **files}
        for text in "".join(p.ok_source() for p in buffers.random_file(rng, i % 8 == 0, f"f{i}")), \
                    records_fuzz.Program(i, records=i % 3 > 0).source, program.source, single:
            yield "random programs", {"random": text}
        yield "random programs as modules", files
        if missing:
            yield NO_USE, {**files, missing[0]: missing[1]}


# ---------------------------------------------------------------- main

def write(folder, files):
    folder.mkdir(parents=True)
    for name, text in files.items():
        (folder / f"{name}.ok").write_bytes(text if isinstance(text, bytes) else text.encode())
    return folder / f"{next(iter(files))}.ok"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=200)
    parser.add_argument("--seed", type=int, default=1)
    options = parser.parse_args()
    options.old = None
    for binary in EMITTERS.values():
        if not (ROOT / binary).exists():
            sys.exit(f"compare.py: there is no ./{binary}: run make test-v7")
    with tempfile.TemporaryDirectory(prefix="ok-v7-") as folder:
        tmp = pathlib.Path(folder)
        recorded = Recorded(tmp, options)  # builds src/ok.c with sanitizers: tmp/default and tmp/optimized
        old.write(7, tmp / "ok-v7.c")
        for emitter in EMITTERS:
            base.build("-std=c11", "-O2", *base.BUILDS[emitter][0], "-o", tmp / f"v7-{emitter}", tmp / "ok-v7.c")

        groups = collections.defaultdict(list)
        repository = ROOT.parent
        listed = [p for p in sorted(repository.rglob("*.ok")) if "build" not in p.relative_to(repository).parts]
        base.check(len(listed) >= 110, f"only {len(listed)} .ok files in {repository}")
        groups["files of the repository"] = listed
        shell = shell_programs(tmp)
        base.check(len(shell) >= 330, f"only {len(shell)} programs in tests/run.sh")
        guide = re.findall(r"^```\n(.*?)^```$", (ROOT / "GUIDE.md").read_text(), re.M | re.S)
        for name, texts in ("programs in tests/run.sh", shell), ("legacy programs in tests/v7", v7.LEGACY), ("blocks in GUIDE.md", guide), ("odd files", odd_files()):
            groups[name] = [write(tmp / name.replace("/", "-") / str(i), {"program": text}) for i, text in enumerate(texts)]
        expected = {}
        for i, (name, valid, text) in enumerate(special_programs()):
            path = write(tmp / "special" / f"{i}-{name}", {"program": text})
            expected[path] = valid
            groups["special programs"].append(path)

        rnd = random.Random(options.seed)
        for i, (group, files) in enumerate(random_programs(options.rounds, options.seed)):
            groups[group].append(write(tmp / "random" / str(i), files))
            for k in range(3):
                name = rnd.choice(list(files))
                groups["changed random programs"].append(write(tmp / "changed" / f"{i}-{k}", {**files, name: changed(files[name].encode(), rnd)}))
        for i in range(options.rounds * 4):
            path = rnd.choice(listed + groups["programs in tests/run.sh"])
            files = {path.stem: changed(path.read_bytes(), rnd), **{p.stem: p.read_bytes() for p in path.parent.glob("*.ok") if p != path}}
            groups["changed programs of the repository"].append(write(tmp / "changed-files" / str(i), files))

        with concurrent.futures.ProcessPoolExecutor(os.cpu_count()) as pool:
            for name, paths in groups.items():
                accepted = 0
                for path, (valid, differ) in zip(paths, pool.map(compare, [tmp] * len(paths), paths, chunksize=4)):
                    accepted += valid
                    for d in differ:
                        base.check(False, d)
                    if path in expected:
                        base.check(valid == expected[path], f"v0.7 {'accepts' if valid else 'refuses'} {path.parent.name}")
                print(f"{len(paths):6} {name}, {accepted} of them valid", flush=True)
                if name.startswith("random programs"):  # the generators say which are valid
                    base.check(accepted == (0 if name == NO_USE else len(paths)), f"{name}: {accepted} are valid")
                else:
                    base.check(accepted > 0 or name == "odd files", f"{name}: none is valid")
        print(f"{recorded.run_all():6} programs of tests/records/run.py and tests/v7/run.py")
    print(f"{base.failures} failed" if base.failures else "ok: every byte as with v0.7")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
