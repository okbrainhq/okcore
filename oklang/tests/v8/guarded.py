"""Tests in the C of ok, for the tests that run it with sanitizers."""
import re


def guarded(text):
    """The C with a test of each pointer to the first element of a group: it must be an element of the buffer. C has no pointer to
    anything else, also if nobody reads it, and no sanitizer looks at that. Returns how many there are, too."""
    lines, lengths, n = text.splitlines(), set(), 0
    for i, line in enumerate(lines[:-1]):
        if line.startswith("int ok_fn_") and line.endswith("{"):
            lengths = set(re.findall(r"int64_t ok_n_(\w+)", line))
        m = re.fullmatch(r"( *)[\w ]+\*const (ok_t\d+) = (ok_(?:v|c\d+)_(\w+)) \+ (.*);", line)
        if m and f"{m[2]}[" in lines[i + 1]:  # not the start of a slice
            size = f"ok_n_{m[4]}" if m[3].startswith("ok_v_") and m[4] in lengths else f"(int64_t)(sizeof {m[3]} / sizeof *{m[3]})"
            lines[i] = f"{m[1]}if ({m[5]} < 0 || {m[5]} >= {size}) abort();\n{line}"
            n += 1
    return "#include <stdlib.h>\n" * (n > 0) + "\n".join(lines) + "\n", n
