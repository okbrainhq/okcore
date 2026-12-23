"""Changes to the C of ok for the tests that run it, and what must be true of its text. Each change counts what it has
changed, so that another text of the C cannot make a test compare something with itself."""
import re

LOOP = "/* whether no index in this loop can be out of range */"
NARROW = "/* and whether all operands of f32 and f64 fit in int32_t */"


def without_fast(text):
    """The C with every preflight failing. What is computed before a loop around still runs."""
    changed, n = re.subn(r" bool (ok_f\d+) = ", r" bool \1 = false && ", text)
    tests = len(re.findall(r"^ *if \(ok_f\d+(?: && ok_w\d+)?\) \{$", text, re.M))  # of the preflight itself, and of the loop
    assert n == text.count(LOOP) and tests == 2 * n, f"{n} preflights fail; there are {text.count(LOOP)} with {tests} tests"
    return changed


def not_narrow(text):
    """The C with the answer no wherever a loop asks whether it can compute in int32_t."""
    changed, n = re.subn(r" bool (ok_w\d+) = true;", r" bool \1 = false;", text)
    narrow, wide = (len(re.findall(form, text, re.M)) for form in (r"^ *if \(ok_f(\d+) && ok_w\1\) \{$", r"^ *\} else if \(ok_f\d+\) \{$"))
    assert n == text.count(NARROW) == narrow == wide, f"{n} loops are not narrow; there are {text.count(NARROW)}, {narrow} and {wide}"
    return changed


def counting(text):
    """The C with a test in ok_counter: the two numbers that it can take must be the same."""
    head = "static int32_t ok_counter(int64_t i, int32_t n) {\n"
    n = text.count(head)
    assert n == ("ok_counter(ok_v" in text), "ok_counter"
    return "#include <stdlib.h>\n" * n + text.replace(head, head + "    if ((int64_t)n != i) abort();\n")


def raw_arithmetic(text):
    """The lines that compute with the name of an int32_t as it is. The C compiler would do that in 32 bits, whatever the type of the
    result is, so one operand must have a cast. An index that is added to a pointer needs none."""
    found = []
    for part in re.split(r"^(?=int ok_fn_\w+\(.*\{$)", text, flags=re.M)[1:]:
        names = "|".join(set(re.findall(r"\bint32_t (ok_(?:v_|t)\w+)(?: =|;)", part)))
        if names:
            raw = re.compile(rf"(?:^|[^)\w])(?:{names}) (?:[-+*/%&|^]|<<|>>) |(?: (?:[-+*/%|^]|<<) |[(\[ ]-)(?:{names})\b")
            wide = re.compile(rf"\(int64_t\)\(?-?\w+(?:\(\d+\)\)?)? [-+*] (?:{names})\b")  # so the other operand is converted, too
            found += [line for line in part.splitlines() if raw.search(wide.sub("", line)) and not re.search(r"\*const ok_t\d+ = ", line)]
    return found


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
    used = len(re.findall(r"\bok_t\d+\[\d+\]", text))
    assert n == used, f"{n} pointers to the first of a group are tested, and {used} are used"
    return "#include <stdlib.h>\n" * (n > 0) + "\n".join(lines) + "\n", n
