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

There is one exception: a program that v0.7 refuses because of something that came later.
NEW below says what that is, by the message of v0.7 and what the program has at that place.
Such a program can be valid now, or have another error; all builds and commands must agree
on that. Programs that v0.7 accepts have no exception, nor have check-v1 and emit-v1.

v0.7 did not write the block against an error of GCC (wrapv.py). It must be in the C exactly once, right behind the
includes, and nowhere else. These bytes, and no others, are taken out of the C before it is compared.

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
import legacy
import old
import wrapv
from malformed import changed

COMMANDS = "check", "header", "emit", "check-v1", "emit-v1"
EMITTERS = {"default": "ok", "optimized": "ok-opt"}  # as in base.BUILDS, and the binaries of the Makefile
ENV = dict(os.environ, LC_ALL="C", ASAN_OPTIONS="detect_leaks=0")  # it never frees everything


def output(ok, command, path):
    r = subprocess.run([str(ok), command, str(path)], capture_output=True, timeout=300, env=ENV)
    return r.returncode, r.stdout, r.stderr


def output_now(ok, command, path):
    """The same for a compiler of today, without the block against an error of GCC. A wrong block is no answer to anything."""
    status, out, err = output(ok, command, path)
    if status == 0 and command in ("emit", "emit-v1"):
        out, wrong = wrapv.without_block(out)
    else:
        wrong = "a part of the block of GCC PR 126313 outside of C" if any(mark.encode() in out for mark in wrapv.MARKS) else None
    return (None, b"", wrong.encode()) if wrong else (status, out, err)


# ---------------------------------------------------------------- what v0.7 refuses, and a later version need not

S = r"(?:\s|//[^\n]*\n)*"  # between two tokens


def is_call(text, at):
    """Whether NAME ( ... ) ; starts there: a call as a statement, whatever the name is."""
    m = re.compile(rf"\w+{S}\(").match(text, at)
    if not m:
        return None
    p, level = m.end(), 1
    token = re.compile(r'//[^\n]*|"(?:\\.|[^"\\\n])*"?|[^/"();]+|.', re.S)
    while level and (m := token.match(text, p)) and m[0] != ";":
        level += (m[0] == "(") - (m[0] == ")")
        p = m.end()
    m = re.compile(rf"{S};").match(text, p)
    return m.end() if m and level == 0 else None


def in_named_call(text, at):
    """v0.7 always took "while (", "for (" and "var (" for the start of that statement."""
    for m in re.finditer(rf"(?<!\w)(?:while|for|var)(?={S}\()", text):
        if m.start() <= at and at < (is_call(text, m.start()) or 0) and re.search(rf"[;{{}}]{S}$", text[:m.start()]):
            return True
    return False


BUILTINS = "wrap_add wrap_mul abs max f32 f64 trunc round_even round_sat f32_bits f32_from_bits is_nan is_finite sqrt floor ceil round sin cos tan exp exp2 expm1 log log1p log2 log10 " \
           "tanh pow copysign bytes text_len text_is copy fill".split()  # since v0.8; and clear, which only a program with a state names
STORED = "(U8|I8|U16|I16|U32|I32|U64|I64)"  # types of elements, next to F32 and F64
NAMED = "(" + "|".join(BUILTINS) + ")"


def after_signature(host):
    """A function without a result."""
    def test(text, at):
        m = re.search(rf"(\bhost{S})?\bfn{S}\w+{S}\([^()]*\){S}$", text[:at])
        return bool(m) and bool(m[1]) == host
    return test


# The message of v0.7, what the program has at the reported position, and what else must hold there.
NEW = [
    # bit operators and hexadecimal literals; "x <<= 1;" has the message of "x += 1;" now
    (r"expected 'let', 'var', 'if', 'for', 'return' or an assignment", rf"\w+{S}(<<|>>)=", None),
    (r"unexpected '&'; use 'and'", r"&(?!&)", None),
    (r"unexpected '\|'; use 'or'", r"\|(?!\|)", None),
    (r"unexpected character '[\^~]'", r"[\^~]", None),
    (r"expected an expression but found '(<|<=)'", r"<", lambda text, at: text[at - 1] == "<"),
    (r"expected an expression but found '(>|>=)'", r">", lambda text, at: text[at - 1] == ">"),
    (r"comparisons cannot be chained; .*", r"<<|>>", None),
    (r"unexpected 'x' in Int literal \(decimal digits only\)", r"x", lambda text, at: re.search(r"(?<!\w)0$", text[:at])),
    # calls, 'drop', 'break' and 'continue' as statements
    (r"a call is not a statement; .*", r"\w", is_call),
    (r"expected 'let', 'var', 'if', 'for', 'return' or an assignment", rf"(break|continue){S};|drop{S}[A-Za-z_]\w*{S}\(", None),
    (r".*", r"", in_named_call),
    # functions without a result
    (r"expected '->' and a return type but found '\{'", r"\{", after_signature(False)),
    (r"expected '->' and a return type but found ';'", r";", after_signature(True)),
    # a 'var' with a Bool or a Text
    (r"a 'var' holds an Int, but this value is (Bool|Text); use 'let'", r"", None),
    # constants and new built-in functions
    (r"expected 'fn'(, 'record' or end of file)? but found 'const'", r"const\b", None),
    (r"expected 'fn'(, 'record' or end of file)? but found 'state'", r"state\b", None),  # states, which are declared before everything that needs one
    (r"expected 'fn'(, 'record' or end of file)? but found '(include|extern)'", r"(include|extern)\b", None),  # and what C declares
    (rf"unknown function '{NAMED}'; .*", r"\(", None),
    (rf"function '{NAMED}' is in module '\w+'; .*", rf"{NAMED}\b", None),  # only a visible one hides the built-in one
    # floats: literals and types
    (r"Int literals have no decimal point; there are no fractional numbers", r"\.\d", None),
    (r"unexpected 'e' in Int literal \(decimal digits only\)", r"e-?\d", None),
    (r"expected a type \(Int, Text, Bool.*\) but found '(F32|F64)'.*", r"(F32|F64)\b", None),
    (r"a field must be Int or Bool, but found '(F32|F64)'", r"(F32|F64)\b", None),
    (r"record '(F32|F64)' is in module '\w+'; .*", r"(F32|F64)\b", lambda text, at: re.search(rf"(:|->){S}$", text[:at])),
    # buffers of all types, slices
    (rf"expected a type \(Int, Text, Bool.*\) but found '{STORED}'.*", rf"{STORED}\b", None),
    (rf"record '{STORED}' is in module '\w+'; .*", rf"{STORED}{S}\[", lambda text, at: re.search(rf"(:|->){S}$", text[:at])),
    (r"expected a type \(Int, Text, Bool.*\) but found 'mut'.*", rf"mut{S}[A-Za-z_]", None),
    (r"record 'mut' is in module '\w+'; .*", rf"mut{S}[A-Za-z_]", lambda text, at: re.search(rf":{S}$", text[:at])),
    (r"expected ',' or '\)' but found '\w+'", r"\w", lambda text, at: re.search(rf":{S}mut{S}$", text[:at])),  # there is a record of that name
    (r"expected '\]' but found '\.\.'", r"\.\.", None),
]
# These errors are the same, but the text of today names more, or takes "<<" and ">>" for one operator.
REWORDED = [(re.compile(old), new) for old, new in [
    (rb"(: error: unknown function '\w+'; only len, read_at, write_at, sync, add_fits, min, clamp and functions .*)\n$", rb"\1 (and " + ", ".join(BUILTINS).encode() + rb")\n"),
    (rb"(: error: a 'var') holds an Int, (but this value is (?!Bool|Text)\w+; use 'let')\n$", rb"\1 cannot hold a record, \2\n"),
    (rb"(: error: expected a type \(Int, Text, Bool or .*)\n$", rb"\1; F32 and F64 are types too\n"),
    (rb"(: error: expected a type \(Int, Text, Bool, .*)\n$", rb"\1; F32 and F64 are types too, and F32[] or mut U8[] are buffers\n"),
    (rb"(: error: '\w+' is \w+; only Bytes and Samples have elements)\n$", rb"\1, and buffers such as F32[]\n"),
    (rb"(: error: argument 1 of len\(buffer\) must be a Bytes or Samples parameter but is \w+)\n$", rb"\1; other buffers, such as F32[], have a length too\n"),
    (rb"(: error: a field must be Int)( or Bool)(, but found .*)\n$", rb"\1, Bool, F32 or F64\3\n"),
    (rb"(: error: a field is) an Int (or a Bool; it has no fields of its own)\n$", rb"\1 a number \2\n"),
]]


def is_new(command, want):
    """Whether v0.7 refuses this program for something in NEW."""
    m = re.fullmatch(r"(.*?):(\d+):(\d+): error: (.*)\n", want[2].decode("latin-1"), re.S)
    if command.endswith("-v1") or want[0] != 1 or not m:
        return False
    text = pathlib.Path(m[1]).read_bytes().decode("latin-1")
    lines = text.split("\n")
    at = sum(len(line) + 1 for line in lines[:int(m[2]) - 1]) + int(m[3]) - 1
    if m[2] == "1" and text.startswith("\xef\xbb\xbf"):
        at += 3
    return any(re.fullmatch(message, m[4], re.S) and re.compile(there).match(text, at) and (not test or test(text, at))
               for message, there, test in NEW)


def is_same(want, got):
    text = want[2]
    for old, new in REWORDED:
        text = old.sub(new, text)
    return got[:2] == want[:2] and got[2] in (want[2], text, re.sub(rb" found '([<>])'", rb" found '\1\1'", text))


def is_answer(got):
    """What a command gives for some program: no crash, and no text of a sanitizer."""
    return got[0] == 0 and got[1] and not got[2] or got[0] == 1 and not got[1] and re.fullmatch(rb"[^\n]*\.ok:\d+:\d+: error: [^\n]*\n", got[2])


def compare(tmp, path):
    """Whether v0.7 accepts the program, whether this version does, and what differs."""
    differ, answers, valid = [], [], False
    for emitter, binary in EMITTERS.items():
        for command in COMMANDS:
            want = output(tmp / f"v7-{emitter}", command, path)
            valid |= command == "emit" and want[0] == 0
            new = is_new(command, want)
            for ok in ROOT / binary, tmp / emitter:
                got = output_now(ok, command, path)
                if new and is_answer(got):
                    answers.append((command, emitter, got))
                elif not is_same(want, got):
                    differ.append(f"{ok.name} {command} {path}\n  v0.7: {want[0]} {want[2][:300]!r}\n  now:  {got[0]} {got[2][:300]!r}")
    # Both builds of an emitter, both emitters, and all commands that are not about C text say the same.
    for command, emitter, got in answers:
        for other in answers:
            if got[0] != other[2][0] or got[2] != other[2][2] or (command == other[0] and (command != "emit" or emitter == other[1]) and got[1] != other[2][1]):
                differ.append(f"{path}: {emitter} {command} and {other[1]} {other[0]} do not agree\n  {got[0]} {got[2][:300]!r}\n  {other[2][0]} {other[2][2][:300]!r}")
                return valid, False, differ
    if answers and len(answers) != 3 * 2 * len(EMITTERS):
        differ.append(f"{path}: only some of the commands take it for a program of a later version")
    return valid, valid or any(got[0] == 0 for _, _, got in answers), differ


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
            got = output_now(ok, command, path)
            base.check(is_same(want, got) or is_new(command, want) and is_answer(got),
                       f"{ok} {command} {path}: differs from v0.7\n  v0.7: {want[0]} {want[2][:300]!r}\n  now:  {got[0]} {got[2][:300]!r}")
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
    words = "F32 F64 U8 I8 U16 I16 U32 I32 U64 I64 mut state const extern export private inline rt include ref drop defer break continue handle nullable limit " \
            f"{' '.join(BUILTINS)} clear is_null while use host".split()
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
    yield "call-or-loop-text", True, fn("f(ctx: Host, t: Text, b: Bool) -> Int", 'while (t != ");") and b { return 1; }', "while (b // );\n) { return 2; }",
                                        'while (t == "\\");") { return 4; }', "return 3;")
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


# Whether v0.7 refuses the program for something in NEW. So NEW says what it is meant to say, and not more.
EXCEPTIONS = [
    *((fn("f(a: Int, b: Bool, c: Bytes) -> Int", line, "return 1;"), new) for line, new in [
        ("let x = a & 1;", True), ("let x = b && b;", False), ("let x = a | 1;", True), ("let x = b || b;", False), ("let x = a ^ 1;", True), ("let x = ~a;", True),
        ("let x = a << 1;", True), ("let x = a < < 1;", False), ("let x = a <<= 1;", True), ("let x = a >> 1;", True), ("let x = a >= > 1;", False),
        ("let x = a < a << 1;", True), ("let x = a < a < 1;", False), ("let x = a $ 1;", False), ("var x = 1; x <<= 1;", True), ("var x = 1; x << 1;", False), ("let x << 1;", False), ("let x < 1;", False), ("let x = << 1;", False), ("let x = 1; }\nfn g(a: >>) {", False),
        ("let x = 0x10;", True), ("let x = 0X10;", False), ("let x = 10x1;", False), ("let x = 00x1;", False), ("let x = 1.5;", True), ("let x = 1.;", False), ("let x = 1 .5;", False), ("let x = 1e5;", True), ("let x = 1e-5;", True), ("let x = 1e+5;", False),
        ("let x = 1e;", False), ("let x = 1e-;", False), ("let x = 1E5;", False), ("let x = 1.5e;", True), ("let x = 0x1.5;", True), ("let x = 1f5;", False), ("let x: F32 = 1;", True), ("let x: F16 = 1;", False),
        ("let x: F32x = 1;", False), ("let x = max(a, 1);", True), ("let x = maximum(a, 1);", False), ("let x = sqrt(a);", True), ("let x = F32 { x: 1 };", False),
        ("f(a);", True), ("f(a) + 1;", False), ("f(a", False), ("f(a;", False), ("f(\"(\") // ;\n ;", True), ("f(\"(\") // ;\n", False), ("while (b);", True),
        ("while (b) { }", False), ("while (b) and b { }", False), ("for (a);", True), ("for (a) { }", False), ("var (a);", True), ("var (a) = 1;", False),
        ("break;", True), ("break", False), ("continue /* */;", False), ("break // x\n ;", True), ("drop f(a);", True), ("drop a;", False), ("drop (a) + 1;", False),
        ("var x = b;", True), ("var x: Int = b;", False), ("var x = c;", False), ('var x = "";', True), ("let x = wrap_add(a, 1);", True), ("let x = wrap_sub(a, 1);", False),
        ("return;", False), ("const X = 1;", False), ("let x = a.b;", False)]),
    ("fn f(a: Int) { return; }", True), ("fn f(a: Int);", False), ("host fn f(a: Host);", True), ("host fn f(a: Host) { }", False), ("fn f() -> { }", False),
    ("record R { x: Int }\nfn f(r: R) -> Int { var x = r; return 1; }", False),
    ("state S { x: U8 }\nfn f(s: S) -> Int { return 1; }", True), ("fn f() -> Int { return 1; }\nstate S { x: U8 }", True), ("state;", True), ("stated S { x: U8 }", False), ('include "a.h";\nfn f() -> Int { return 1; }', True), ("fn f() -> Int { return 1; }\nextern const X = 1;", True), ("externs const X = 1;", False), ("fn f(x: Size) -> Int { return 1; }", False), ("record R { x: Int }\nfn f(r: R) -> Int { r.x = 1; return 1; }", False),
    ("fn f(s: S) -> Int { return 1; }\nstate S { x: U8 }", False), ("record R { x: Int }\nfn f(r: R) -> Int { return r.x.y; }", False), ("fn f(b: Bytes) -> Int { return b[0][1]; }", False), ("fn f(b: Bytes) -> Int { clear(b); return 1; }", True),
    ("const X = 1;", True), ("fn f() -> Int { return 1; }\nconst X = 1;", True), ("let X = 1;", False),
    ("record R { x: F64 }\nfn f(r: R) -> Int { return 1; }", True), ("record R { x: Text }\nfn f(r: R) -> Int { return 1; }", False), ("fn f(a: Int) -> F32 { return 0.5; }", True),
    ("fn f(x: F64, y: F64) -> Bool { return x < y; }", True), ("record F32 { x: Int }\nrecord R { x: F32 }", True), ("fn f(a: F32) -> Int { return 1; }\nrecord F32 { x: Int }", True),
    *((f"fn f(b: Bytes, {p}) -> Int {{ return 1; }}", new) for p, new in [
        ("x: U8[]", True), ("x: mut F32[]", True), ("x: mut", False), ("x: mut, y: Int", False), ("x: mut Int", True), ("x: U8", True), ("x: U9[]", False), ("x: Int[]", False), ("x: Bytes[]", False),
        ("x: mut 1", False), ("x: I64 [ ]", True), ("x: u8[]", False), ("mut x: U8[]", False)]),
    *((f"fn f(b: Bytes, n: Int) -> Int {{ {line} return 1; }}", new) for line, new in [
        ("let x = b[0..1];", True), ("let x = b[0...1];", True), ("let x = b[0:1];", False), ("b[0..1] = 1;", True), ("var x: U32[4];", True), ("var x: Int;", False), ("var x: U32;", True), ("copy(b, b);", True), ("let x = text_len(b);", True),
        ("let x = text_lens(b);", False), ("let x = len(b[n..]);", True), ("let x = len(b[n.. n]);", True), ("fill(b, 0)", False)]),
    ("record mut { x: Int }\nfn f(a: mut F32[]) -> Int { return 1; }", True), ("record mut { x: Int }\nfn f(a: mut b) -> Int { return 1; }", True), ("record mut { x: Int }\nfn f(a: mut, b: mut[]) -> Int { return 1; }", False),
    ("record U8 { x: Int }\nfn f(a: U8[]) -> Int { return 1; }", False), ("fn f(a: Int) -> U8[] { return 1; }", True), ("const T: U8[1] = [1];", True), ("fn f(a: Int) -> F32[] { return 1; }", True),
    ("\ufefffn f(a: Int) { return; }", True), ("\ufeff\nfn f(a: Int) { return; }", True),
]


# ---------------------------------------------------------------- random programs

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

        for i, (text, new) in enumerate(EXCEPTIONS):
            path = write(tmp / "exceptions" / str(i), {"program": text})
            base.check(is_new("check", output(tmp / "v7-default", "check", path)) == new, f"an exception: {not new}, but it must be {new}: {text}")
            groups["programs about the exceptions"].append(path)
        for i, (files, *_) in enumerate(legacy.ERRORS):
            groups["programs that v0.7 refuses for a feature"].append(write(tmp / "legacy" / str(i), files))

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
                accepted = later = 0
                for path, (valid, now, differ) in zip(paths, pool.map(compare, [tmp] * len(paths), paths, chunksize=4)):
                    accepted += valid
                    later += now and not valid
                    for d in differ:
                        base.check(False, d)
                    if path in expected:
                        base.check(valid == expected[path], f"v0.7 {'accepts' if valid else 'refuses'} {path.parent.name}")
                print(f"{len(paths):6} {name}, {accepted} of them valid" + f", and {later} only since v0.7" * (later > 0), flush=True)
                if name.startswith("random programs"):  # the generators say which are valid
                    base.check(accepted == (0 if name == NO_USE else len(paths)), f"{name}: {accepted} are valid")
                else:
                    base.check(accepted + later > 0 or name == "odd files", f"{name}: none is valid")
        print(f"{recorded.run_all():6} programs of tests/records/run.py and tests/v7/run.py")
    print(f"{base.failures} failed" if base.failures else "ok: every byte as with v0.7, but for what it did not have")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
