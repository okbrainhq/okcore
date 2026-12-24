"""Programs with a few tokens or bytes changed. Most of them are invalid; the compiler must still give an answer."""
import re

TOKEN = re.compile(rb'"(?:\\.|[^"\\\n])*"|\w+|->|\.\.|[=!<>]=|//[^\n]*|\s+|.', re.S)
EXTRA = [b"0", b"1", b"-", b"(", b")", b"{", b"}", b"[", b"]", b".", b"..", b",", b";", b":", b"->", b"=", b"==", b"<", b"+", b"*", b"/", b"%", b"and", b"not", b"if", b"then",
         b"else", b"let", b"var", b"for", b"in", b"step", b"while", b"return", b"fn", b"record", b"host", b"use", b"Int", b"Bool", b"Text", b"Bytes", b"Samples", b"File", b"Host",
         b"true", b"len", b"min", b"clamp", b"add_fits", b"sync", b"read_at", b"9223372036854775807", b"9223372036854775808", b'"a"', b"i", b"n", b"\x00", b"\x80", b"&", b"#",
         b"|", b"^", b"~", b"<<", b">>", b"0x1F", b"break;", b"continue;", b"drop ", b"const ", b"const X = 1;\n", b"wrap_add", b"min(1, 2);", b"return;",
         b"1.5", b"0.0", b"1e-10", b"2e3", b"1e400", b"e5", b"F32", b"F64", b"f32(", b"f64", b"trunc", b"round_sat", b"max", b"abs", b"sqrt(2.0)", b"is_nan", b"* 0.5",
         b"[]", b"[0..2]", b"[i..n]", b"[4]", b"mut ", b"U8", b"I32[]", b"mut F32[]", b"U64[]", b"var q: U32[4];", b"const T: I8[2] = [1, -2];\n", b"copy(b, b);", b"fill(", b"text_len", b"text_is", b"bytes(\"a\")",
         b"state S { x: U8, y: F32[2] }\n", b"state", b"S", b".x", b".x[1]", b"mut S", b"S[]", b"var s: S;", b"clear(s);", b"[2][3]",
         b"state B { p: mut F32[] len n, n: I32, q: U8[2][] len 4 }\n", b"[] len 4", b"len n", b"len", b"ref t = s.y;", b"ref", b"is_null(s.p)", b".p[0]",
         b'include "a/b.h";\n', b"include", b'"../a.h"', b"extern ", b"extern const Y = 2;\n", b"extern state V { x: const Size, c: Char[4], p: mut Void[] len x }\n", b" as t ", b"as", b": const ", b"Size", b"Char[]", b"mut Void[]", b"V[]", b"mut V",
         b"extern handle h;\n", b"extern handle const c;\n", b"extern fn g(x: h, p: mut U8[] len n, n: Size) -> nullable c;\n", b"extern fn k(a: U8, b: F32[4]) -> Text;\n", b"handle", b"nullable ", b": h", b": nullable h", b"nullable c", b"g(x, b);", b"is_null(x)", b"len n, n: U32", b"let y: h = x;"]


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
