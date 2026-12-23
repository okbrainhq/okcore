#!/bin/sh
# OkLang test suite. Run through `make test` (from oklang/).
#
#   sh tests/run.sh               default commands (check, emit): v0.7
#   OK_MODE=-v1 sh tests/run.sh   same suite through check-v1 / emit-v1: v0.1
#
# OK is the compiler, ./ok if unset; the suite is the same for ./ok-opt.
# Every case counts as one pass or one failure; the script exits non-zero if
# anything failed. Work files go to $OK_TEST_DIR$OK_MODE (build/test if unset). The
# tests of records and `ok header` are in tests/records/run.py, those of modules,
# host functions and 'while' in tests/v7/run.py.

set -u
cd "$(dirname "$0")/.." || exit 1

V=${OK_MODE:-}
OK=${OK:-./ok}
T=${OK_TEST_DIR:-build/test}$V
CC=${CC:-cc}
STRICT="-std=c11 -Wall -Wextra -Werror -pedantic"
MAX=9223372036854775807
MIN=-9223372036854775808
pass=0
failed=0

rm -rf "$T"
mkdir -p "$T"

ok() { pass=$((pass + 1)); }
bad() {
    failed=$((failed + 1))
    printf 'FAIL: %s\n' "$*" >&2
}

# Undefined behaviour in emitted arithmetic must show up as a failure.
SAN="-fsanitize=undefined -fno-sanitize-recover=all"
printf 'int main(void) { return 0; }\n' > "$T/san.c"
if ! { $CC -std=c11 $SAN "$T/san.c" -o "$T/san" && "$T/san"; } 2> /dev/null; then
    SAN=
    echo "note: no UBSan with $CC; arithmetic tests run without it"
fi

# by_mode V1 DEFAULT: the text that this mode expects
by_mode() { if [ -n "$V" ]; then printf '%s' "$1"; else printf '%s' "$2"; fi; }

# repeat N STRING
repeat() { awk -v n="$1" -v s="$2" 'BEGIN { for (i = 0; i < n; i++) printf "%s", s }'; }

# src NAME: source on stdin -> $T/NAME.ok
src() { cat > "$T/$1.ok"; }

# body NAME: one statement on stdin, wrapped in a standard function. The
# statement lands on line 2 starting at column 5.
body() {
    {
        echo 'fn f(a: Int, s: Text, b: Bool) -> Int {'
        printf '    '
        cat
        echo '    return 0;'
        echo '}'
    } > "$T/$1.ok"
}

# build NAME [CFLAGS...]: emit, compile without warnings, and syntax-check the
# C with every other compiler that is installed.
build() {
    name=$1
    shift
    if ! "$OK" "emit$V" "$T/$name.ok" > "$T/$name.c" 2> "$T/$name.err"; then
        bad "$name: emit: $(cat "$T/$name.err")"
        return
    fi
    if ! $CC $STRICT "$@" "$T/$name.c" -o "$T/$name" 2> "$T/$name.err"; then
        bad "$name: $CC: $(head -5 "$T/$name.err")"
        return
    fi
    for other in gcc clang; do
        if command -v "$other" > /dev/null 2>&1 && ! "$other" $STRICT -fsyntax-only "$T/$name.c" 2> "$T/$name.err"; then
            bad "$name: $other: $(head -5 "$T/$name.err")"
            return
        fi
    done
    ok
}

# run STATUS STDOUT NAME ARGS...: exact exit status and exact stdout (one line
# plus newline when STATUS is 0, nothing otherwise). stderr must be empty on
# success and non-empty on failure.
run() {
    want_status=$1
    want_out=$2
    name=$3
    shift 3
    timeout 60 "$T/$name" "$@" > "$T/stdout" 2> "$T/stderr" # a broken loop must not hang the suite
    status=$?
    if [ "$want_status" -eq 0 ]; then printf '%s\n' "$want_out" > "$T/want"; else : > "$T/want"; fi
    if [ "$status" -ne "$want_status" ]; then
        bad "$name $*: exit $status, want $want_status ($(cat "$T/stderr"))"
    elif ! cmp -s "$T/stdout" "$T/want"; then
        bad "$name $*: stdout '$(cat "$T/stdout")', want '$want_out'"
    elif [ "$want_status" -eq 0 ] && [ -s "$T/stderr" ]; then
        bad "$name $*: unexpected stderr: $(cat "$T/stderr")"
    elif [ "$want_status" -ne 0 ] && [ ! -s "$T/stderr" ]; then
        bad "$name $*: no message on stderr"
    else
        ok
    fi
}

# said TEXT: the stderr of the last run contains TEXT
said() {
    if grep -qF -- "$1" "$T/stderr"; then ok; else bad "stderr lacks '$1': $(cat "$T/stderr")"; fi
}

# accept NAME SIGNATURE: check succeeds and prints exactly the signature
accept() {
    out=$("$OK" "check$V" "$T/$1.ok" 2> "$T/stderr")
    status=$?
    if [ "$status" -eq 0 ] && [ "$out" = "$2" ] && [ ! -s "$T/stderr" ]; then
        ok
    else
        bad "$1: check exit $status, stdout '$out', stderr '$(cat "$T/stderr")'"
    fi
}

# reject NAME WHERE TEXT: check and emit both exit 1, print nothing on stdout
# and report "FILE:WHERE: error: ...TEXT..." on stderr. WHERE is LINE:COL, or
# "any" to accept any position, or "file" for an error without a position.
reject() {
    name=$1
    where=$2
    text=$3
    for cmd in check emit; do
        "$OK" "$cmd$V" "$T/$name.ok" > "$T/stdout" 2> "$T/stderr"
        status=$?
        first=$(head -n 1 "$T/stderr")
        case $where in
        file) prefix="$T/$name.ok: error: " ;;
        any) prefix="$T/$name.ok:" ;;
        *) prefix="$T/$name.ok:$where: error: " ;;
        esac
        if [ "$status" -ne 1 ]; then
            bad "$name: $cmd exit $status, want 1"
        elif [ -s "$T/stdout" ]; then
            bad "$name: $cmd wrote to stdout"
        elif [ "${first#"$prefix"}" = "$first" ] || ! printf '%s\n' "$first" | grep -qF -- "$text"; then
            bad "$name: $cmd said '$first', want '$prefix...$text'"
        elif [ "$where" = any ] && ! printf '%s\n' "$first" | grep -qE ':[0-9]+:[0-9]+: error: '; then
            bad "$name: $cmd gave no LINE:COL: '$first'"
        else
            ok
        fi
    done
}

# ---------------------------------------------------------------- command line

for args in "" "check" "frob $T/x.ok" "check a b" "check-v2 a" "emit-v1x a"; do
    # shellcheck disable=SC2086
    "$OK" $args > "$T/stdout" 2> "$T/stderr"
    status=$?
    if [ "$status" -eq 2 ] && [ ! -s "$T/stdout" ] && grep -q '^usage: ' "$T/stderr"; then
        ok
    else
        bad "ok $args: exit $status, want usage and 2"
    fi
done

# ---------------------------------------------------------------- the example

cp examples/parking.ok "$T/parking.ok"
accept parking 'fn parking_fee(minutes: Int, vehicle: Text, member: Bool) -> Int'
build parking
run 0 1200 parking 130 car false
run 0 0 parking 15 truck false
run 0 0 parking 500 bike false
run 0 2700 parking 130 truck false
run 0 750 parking 130 truck true
run 0 250 parking 16 car true
run 0 400 parking 16 "" false

src status << 'EOF'
fn name(x: Int, mode: Text, flag: Bool) -> Text { let n = x + 1; if flag and mode == "go" { return "ready"; } return "wait"; }
EOF
accept status 'fn name(x: Int, mode: Text, flag: Bool) -> Text'
build status
run 0 ready status 1 go true
run 0 wait status 1 go false
run 0 wait status 1 stop true
run 0 wait status 1 GO true
run 3 "" status $MAX go true # the unused let still overflows
said "Int overflow"

# ---------------------------------------------------------------- program arguments

run 2 "" parking
said "usage: "
run 2 "" parking 130 car
run 2 "" parking 130 car false extra
for arg in 12x "" +5 " 5" "5 " 0x10 1.0 --5 - 9223372036854775808 -9223372036854775809 99999999999999999999 5e3; do
    run 2 "" parking "$arg" car false
    said "argument 1 (minutes)"
done
for arg in True TRUE 1 0 "" "false " yes; do
    run 2 "" parking 130 car "$arg"
    said "argument 3 (member)"
done
run 0 0 parking $MIN car false
run 0 0 parking -0 car false
run 0 0 parking 007 car false
run 0 1200 parking 0000000000000000000000130 car false
run 3 "" parking $MAX car false

src answer << 'EOF'
fn answer() -> Int { return 42; }
EOF
accept answer 'fn answer() -> Int'
build answer
run 0 42 answer
run 2 "" answer 1

# ---------------------------------------------------------------- Int arithmetic limits

src calc << 'EOF'
fn calc(op: Text, a: Int, b: Int) -> Int {
    if op == "add" { return a + b; }
    if op == "sub" { return a - b; }
    if op == "mul" { return a * b; }
    if op == "div" { return a / b; }
    if op == "mod" { return a % b; }
    if op == "neg" { return -a; }
    return 0;
}
EOF
# shellcheck disable=SC2086
build calc $SAN

# calc STATUS RESULT OP A B
calc() { run "$1" "$2" calc "$3" "$4" "$5"; }

calc 0 $MAX add $MAX 0
calc 0 $MIN add $MIN 0
calc 0 -1 add $MIN $MAX
calc 0 -9223372036854775807 add 1 $MIN
calc 3 "" add $MAX 1
said "Int overflow"
calc 3 "" add 1 $MAX
calc 3 "" add $MIN -1
calc 3 "" add -1 $MIN
calc 3 "" add $MAX $MAX
calc 3 "" add $MIN $MIN

calc 0 0 sub $MIN $MIN
calc 0 0 sub $MAX $MAX
calc 0 $MAX sub -1 $MIN
calc 0 $MIN sub -1 $MAX
calc 3 "" sub $MIN 1
calc 3 "" sub 0 $MIN
calc 3 "" sub $MAX -1
calc 3 "" sub -2 $MAX

calc 0 $MAX mul $MAX 1
calc 0 $MIN mul $MIN 1
calc 0 $MIN mul 1 $MIN
calc 0 -9223372036854775807 mul $MAX -1
calc 0 -9223372036854775807 mul -1 $MAX
calc 0 0 mul 0 $MIN
calc 0 0 mul $MIN 0
calc 0 9223372030926249001 mul 3037000499 3037000499
calc 0 9223372030926249001 mul -3037000499 -3037000499
calc 0 $MIN mul 4294967296 -2147483648
calc 0 $MIN mul -2147483648 4294967296
calc 3 "" mul $MIN -1
said "Int overflow"
calc 3 "" mul -1 $MIN
calc 3 "" mul 4294967296 2147483648
calc 3 "" mul -4294967296 -2147483648
calc 3 "" mul 3037000500 3037000500
calc 3 "" mul -3037000500 3037000500
calc 3 "" mul $MAX 2
calc 3 "" mul 2 $MIN
calc 3 "" mul $MIN $MIN

calc 0 3 div 7 2
calc 0 -3 div -7 2
calc 0 -3 div 7 -2
calc 0 3 div -7 -2
calc 0 $MIN div $MIN 1
calc 0 -9223372036854775807 div $MAX -1
calc 0 1 div $MIN $MIN
calc 3 "" div $MIN -1
said "Int overflow"
calc 3 "" div 1 0
said "division by zero"
calc 3 "" div 0 0
calc 3 "" div $MIN 0

calc 0 1 mod 7 2
calc 0 -1 mod -7 2
calc 0 1 mod 7 -2
calc 0 -1 mod -7 -2
calc 0 0 mod $MIN -1
calc 0 -1 mod $MIN $MAX
calc 0 0 mod $MAX -1
calc 3 "" mod 5 0
said "division by zero"
calc 3 "" mod $MIN 0

calc 0 0 neg 0 0
calc 0 -9223372036854775807 neg $MAX 0
calc 0 $MAX neg -9223372036854775807 0
calc 3 "" neg $MIN 0
said "Int overflow"

src literals << 'EOF'
fn literals(which: Text) -> Int {
    if which == "min" { return -9223372036854775808; }
    if which == "max" { return 9223372036854775807; }
    if which == "spaced" { return - 9223372036854775808; }
    if which == "negmin" { return - -9223372036854775808; }
    if which == "past" { return 9223372036854775807 + 1; }
    if which == "before" { return -9223372036854775808 - 1; }
    if which == "zeros" { return 007 + 010; }
    if which == "divzero" { return 1 / 0; }
    if which == "modzero" { return 1 % 0; }
    if which == "mindiv" { return -9223372036854775808 / -1; }
    if which == "minmod" { return -9223372036854775808 % -1; }
    return -0;
}
EOF
# shellcheck disable=SC2086
build literals $SAN
run 0 $MIN literals min
run 0 $MAX literals max
run 0 $MIN literals spaced
run 3 "" literals negmin
run 3 "" literals past
run 3 "" literals before
run 0 17 literals zeros
run 3 "" literals divzero
said "division by zero"
run 3 "" literals modzero
run 3 "" literals mindiv
said "Int overflow"
run 0 0 literals minmod
run 0 0 literals other

# ---------------------------------------------------------------- Bool, precedence, evaluation order

src logic << 'EOF'
fn logic(n: Int, a: Int, b: Int, p: Bool, q: Bool) -> Bool {
    if n == 0 { return b != 0 and a / b > 2; }      // and skips its right side
    if n == 1 { return b == 0 or a / b > 2; }       // or skips its right side
    if n == 2 { return a / b > 2 and b != 0; }      // the left side always runs
    if n == 3 { return a / b > 2 or a + a > 0; }    // left to right: / fails first
    if n == 4 { return not p and q; }               // (not p) and q
    if n == 5 { return not a == b; }                // not (a == b)
    if n == 6 { return p or q and false; }          // p or (q and false)
    if n == 7 { return (p or q) and false; }
    if n == 8 { return p == q; }
    if n == 9 { return p != q; }
    if n == 10 { return not not p; }
    if n == 11 {
        return 1 + 2 * 3 == 7 and -2 * 3 == -6 and 7 - 2 - 1 == 4 and 2 * (3 + 4) == 14
            and 20 / 2 / 5 == 2 and 17 % 5 % 2 == 0 and -(a) == 0 - a and - - a == a;
    }
    if n == 12 { return a < b; }
    if n == 13 { return a <= b; }
    if n == 14 { return a > b; }
    if n == 15 { return a >= b; }
    if n == 16 { return a != b; }
    return (((true)));
}
EOF
# shellcheck disable=SC2086
build logic $SAN
run 0 false logic 0 9 0 false false
run 0 true logic 0 9 3 false false
run 0 false logic 0 9 4 false false
run 0 true logic 1 9 0 false false
run 0 false logic 1 9 4 false false
run 3 "" logic 2 9 0 false false
said "division by zero"
run 3 "" logic 3 $MAX 0 false false
said "division by zero"
run 3 "" logic 3 $MAX $MAX false false
said "Int overflow"
run 0 true logic 4 0 0 false true
run 0 false logic 4 0 0 true true
run 0 false logic 4 0 0 false false
run 0 false logic 5 2 2 false false
run 0 true logic 5 2 3 false false
run 0 true logic 6 0 0 true false
run 0 false logic 6 0 0 false true
run 0 false logic 7 0 0 true false
run 0 true logic 8 0 0 false false
run 0 false logic 8 0 0 true false
run 0 true logic 9 0 0 true false
run 0 false logic 9 0 0 true true
run 0 true logic 10 0 0 true false
run 0 false logic 10 0 0 false false
run 0 true logic 11 5 0 false false
run 0 true logic 11 -5 0 false false
run 0 true logic 12 -1 0 false false
run 0 false logic 12 0 0 false false
run 0 true logic 13 0 0 false false
run 0 false logic 13 1 0 false false
run 0 true logic 14 $MAX $MIN false false
run 0 false logic 14 $MIN $MAX false false
run 0 true logic 15 3 3 false false
run 0 false logic 15 2 3 false false
run 0 true logic 16 2 3 false false
run 0 false logic 16 3 3 false false
run 0 true logic 99 0 0 false false

# ---------------------------------------------------------------- Text

src text << 'EOF'
fn text(n: Int, a: Text, b: Text) -> Text {
    if n == 0 { if a == b { return "same"; } else { return "different"; } }
    if n == 1 { return a; }
    if n == 2 { return "quote \" backslash \\ tab \t percent %s %d ??/ end"; }
    if n == 3 { return "line1\nline2"; }
    if n == 4 { return "héllo ✓"; }
    if n == 5 { if a == "" { return "empty"; } return "nonempty"; }
    if n == 6 { if a != "x\ty" { return "ne"; } return "eq"; }
    if n == 7 { return "\"); return 7; } /* */ // \\"; }
    if n == 8 { if "a//b" == a { return "slashes"; } return "no"; } // not a comment
    if n == 9 { if a == "héllo ✓" { return "utf8"; } return "no"; }
    return "";
}
EOF
build text
run 0 same text 0 abc abc
run 0 different text 0 abc abd
run 0 different text 0 abc ab
run 0 different text 0 abc ABC
run 0 same text 0 "" ""
run 0 different text 0 "" " "
run 0 "hello  world" text 1 "hello  world" x
run 0 "" text 1 "" x
run 0 "%s %d \\n" text 1 "%s %d \\n" x
run 0 "$(printf 'quote " backslash \\ tab \t percent %%s %%d ??/ end')" text 2 x x
run 0 "$(printf 'line1\nline2')" text 3 x x
run 0 "héllo ✓" text 4 x x
run 0 empty text 5 "" x
run 0 nonempty text 5 " " x
run 0 eq text 6 "$(printf 'x\ty')" x
run 0 ne text 6 "x y" x
run 0 '"); return 7; } /* */ // \' text 7 x x
run 0 slashes text 8 a//b x
run 0 utf8 text 9 "héllo ✓" x
run 0 "" text 10 x x

# A Text literal of exactly the largest size.
{
    printf 'fn big(a: Text) -> Bool {\n    return a == "'
    repeat 1024 x
    printf '";\n}\n'
} > "$T/big.ok"
build big
run 0 true big "$(repeat 1024 x)"
run 0 false big "$(repeat 1023 x)"

# ---------------------------------------------------------------- names never reach C raw

src guard << 'EOF'
fn main(int: Int, char: Text, return_: Bool, argc: Int, ok_out: Int, ok_e: Int, ok_t1: Int,
        INT64_MIN: Int, strcmp: Text, NULL: Bool, _x: Int, X9: Int) -> Int {
    let double = int + argc;
    let printf = ok_out + ok_e + ok_t1 + INT64_MIN + _x + X9;
    let errno = strcmp == char;
    if errno or return_ or NULL { return double; }
    return printf;
}
EOF
build guard
run 0 3 guard 1 a false 2 3 4 5 6 a false 7 8
run 0 33 guard 1 a false 2 3 4 5 6 b false 7 8
if grep -qE '(^|[^_a-zA-Z0-9])(double|errno|printf =|int =|NULL =)' "$T/guard.c"; then bad "guard: raw name in C"; else ok; fi

{
    printf 'fn f('
    repeat 63 n
    printf ': Int) -> Int { return '
    repeat 63 n
    printf '; }\n'
} > "$T/name63.ok"
build name63
run 0 5 name63 5

# ---------------------------------------------------------------- statements and scope

src scope << 'EOF'
fn scope(a: Int) -> Text {
    let big: Bool = a > 100;
    if big {
        let label = "big";
        return label;
    } else if a > 10 {
        let label = "medium";      // sibling blocks may reuse a name
        if a % 2 == 0 {
            let even: Text = "medium even";
            return even;
        }
        return label;
    } else {
    }
    let label = "small";           // the inner ones are out of scope here
    if a < 0 { return "negative"; }
    return label;
}
EOF
build scope
run 0 big scope 101
run 0 medium scope 11
run 0 "medium even" scope 12
run 0 small scope 10
run 0 negative scope -1

# ---------------------------------------------------------------- source handling

printf 'fn crlf(a: Int) -> Int {\r\n    // comment\r\n    return a + 1;\r\n}\r\n' > "$T/crlf.ok"
build crlf
run 0 2 crlf 1

printf 'fn bare(a: Int) -> Int { return a; }' > "$T/bare.ok" # no final newline
build bare
run 0 7 bare 7

printf '\357\273\277fn bom(a: Int) -> Int { return a; } // ends in a comment' > "$T/bom.ok"
build bom
run 0 7 bom 7

printf '\tfn\ttabs\t(\ta\t:\tInt\t)\t->\tInt\t{\treturn\ta\t;\t}\t\n\n\n' > "$T/tabs.ok"
accept tabs 'fn tabs(a: Int) -> Int'

src comments << 'EOF'
// héllo ✓ /* not a block comment */ "not a text
fn comments(a: Int) -> Int { // trailing
    //return 0;
    return a; //
}
//
EOF
build comments
run 0 3 comments 3

src dense << 'EOF'
fn dense(a:Int,b:Int)->Bool{let c=a-1;if(c<=b){return-a==b;}else{return a>=b;}}
EOF
build dense
run 0 true dense 3 -3
run 0 false dense 1 5
run 0 true dense 9 2

{
    printf 'fn padded() -> Int { return 1; }'
    repeat 1048544 ' '
} > "$T/mib.ok" # exactly 1 MiB
accept mib 'fn padded() -> Int'
printf ' ' >> "$T/mib.ok"
reject mib file "larger than 1 MiB"

reject nosuchfile file "No such file"
mkdir "$T/dir.ok"
reject dir file "error: "

printf 'fn f() -> Int {\n    return \0001;\n}\n' > "$T/nul.ok"
reject nul 2:12 "invalid control character (byte 0x00)"
printf 'fn f() -> Int { // a\000b\n    return 1;\n}\n' > "$T/nulcomment.ok"
reject nulcomment 1:21 "invalid control character (byte 0x00)"
printf 'fn f(s: Text) -> Bool {\n    return s == "a\000b";\n}\n' > "$T/nultext.ok"
reject nultext 2:19 "control character (byte 0x00) in Text literal"
printf 'fn f(s: Text) -> Bool {\n    return s == "a\tb";\n}\n' > "$T/tabtext.ok"
reject tabtext 2:19 "control character (byte 0x09) in Text literal"
printf 'fn f() -> Int {\n    return \0011;\n}\n' > "$T/ctrl.ok"
reject ctrl 2:12 "invalid control character (byte 0x01)"
printf 'fn f() -> Int {\f\n    return 1;\n}\n' > "$T/formfeed.ok"
reject formfeed 1:16 "invalid control character (byte 0x0C)"

body nonascii << 'EOF'
let é = 1;
EOF
reject nonascii 2:9 "non-ASCII character outside a Text literal or comment"

: > "$T/empty.ok"
reject empty 1:1 "expected 'fn' but found end of file"
src onlycomment << 'EOF'
// nothing here
EOF
reject onlycomment 2:1 "expected 'fn' but found end of file"

# ---------------------------------------------------------------- every path returns

src noreturn << 'EOF'
fn f() -> Int { }
EOF
reject noreturn 1:17 "function 'f' can reach its end without a 'return'"

src ifnoelse << 'EOF'
fn f(a: Int) -> Int {
    if a > 0 {
        return 1;
    }
}
EOF
reject ifnoelse 5:1 "without a 'return'; every path must return Int"

src elsenoreturn << 'EOF'
fn f(a: Int) -> Int {
    if a > 0 { return 1; } else { let b = a; }
}
EOF
reject elsenoreturn 3:1 "without a 'return'"

src elseifnoelse << 'EOF'
fn f(a: Int) -> Int {
    if a > 0 { return 1; } else if a < 0 { return 2; }
}
EOF
reject elseifnoelse 3:1 "without a 'return'"

src afterreturn << 'EOF'
fn f(a: Int) -> Int {
    return a;
    let b = 1;
}
EOF
reject afterreturn 3:5 "unreachable statement"

src afterif << 'EOF'
fn f(a: Int) -> Int {
    if a > 0 { return 1; } else if a < 0 { return 2; } else { return 3; }
    return 4;
}
EOF
reject afterif 3:5 "unreachable statement"

# ---------------------------------------------------------------- types

# typed WHERE TEXT: statement on stdin
n=0
typed() {
    n=$((n + 1))
    body "type$n"
    reject "type$n" "$1" "$2"
}

typed 2:14 "'+' needs Int operands, but the right side is Bool" << 'EOF'
return a + true;
EOF
typed 2:14 "'+' needs Int operands, but the left side is Text (Text cannot be concatenated)" << 'EOF'
return s + "x";
EOF
typed 2:14 "'<' needs Int operands, but the left side is Text (Text supports only == and !=)" << 'EOF'
return s < "x";
EOF
typed 2:14 "'>=' needs Int operands, but the left side is Bool" << 'EOF'
return b >= b;
EOF
typed 2:14 "'*' needs Int operands, but the right side is Text" << 'EOF'
return a * s;
EOF
typed 2:14 "'==' needs both sides to have the same type, but the left is Int and the right is Text" << 'EOF'
return a == s;
EOF
typed 2:14 "'!=' needs both sides to have the same type, but the left is Bool and the right is Int" << 'EOF'
return b != 1;
EOF
typed 2:12 "'not' needs a Bool operand but got Int" << 'EOF'
return not a;
EOF
typed 2:12 "unary '-' needs an Int operand but got Text" << 'EOF'
return -s;
EOF
typed 2:12 "unary '-' needs an Int operand but got Bool" << 'EOF'
return -true;
EOF
typed 2:14 "'and' needs Bool operands, but the right side is Int" << 'EOF'
return b and a;
EOF
typed 2:14 "'or' needs Bool operands, but the left side is Int" << 'EOF'
return a or b;
EOF
typed 2:8 "'if' condition must be Bool but is Int" << 'EOF'
if a { return 1; }
EOF
typed 2:8 "'if' condition must be Bool but is Text" << 'EOF'
if s { return 1; }
EOF
typed 2:12 "function 'f' returns Int, but this value is Text" << 'EOF'
return s;
EOF
typed 2:12 "function 'f' returns Int, but this value is Bool" << 'EOF'
return a == 1;
EOF
typed 2:19 "'n' is declared Text but its value is Int" << 'EOF'
let n: Text = a + 1;
EOF
typed 2:12 "function 'f' returns Int, but this value is Text" << 'EOF'
return "1";
EOF

# ---------------------------------------------------------------- names

typed 2:12 "unknown name 'zz'" << 'EOF'
return zz;
EOF
typed 2:12 "unknown name 'f'" << 'EOF'
return f;
EOF
typed 2:13 "unknown name 'x'" << 'EOF'
let x = x;
EOF
typed 2:9 "'a' is already defined at line 1, column 6" << 'EOF'
let a = 1;
EOF
typed 2:20 "'x' is already defined at line 2, column 9; names cannot be redefined or shadowed" << 'EOF'
let x = 1; let x = 2;
EOF
typed 2:27 "'x' is already defined at line 2, column 9" << 'EOF'
let x = 1; if b { let x = 2; }
EOF
typed 2:9 "expected a name after 'let', but 'if' is a reserved word" << 'EOF'
let if = 1;
EOF
typed 2:9 "'Text' is a reserved word" << 'EOF'
let Text = 1;
EOF
typed 2:5 "$(by_mode "expected 'let', 'if' or 'return'" "there is no 'while'; a loop is: for i in 0..n { ... }")" << 'EOF'
while b { }
EOF

src outofscope << 'EOF'
fn f(a: Int) -> Int {
    if a > 0 { let inner = 1; }
    return inner;
}
EOF
reject outofscope 3:12 "unknown name 'inner'"

src dupparam << 'EOF'
fn f(a: Int, a: Int) -> Int { return a; }
EOF
reject dupparam 1:14 "'a' is already defined at line 1, column 6"

src reservedfn << 'EOF'
fn Int() -> Int { return 1; }
EOF
reject reservedfn 1:4 "expected a function name, but 'Int' is a reserved word"

src reservedparam << 'EOF'
fn f(true: Bool) -> Int { return 1; }
EOF
reject reservedparam 1:6 "expected a parameter name, but 'true' is a reserved word"

{
    printf 'fn f() -> Int {\n    let '
    repeat 64 n
    printf ' = 1;\n    return 1;\n}\n'
} > "$T/name64.ok"
reject name64 2:9 "name is longer than 63 characters"

# ---------------------------------------------------------------- syntax

src nosemi << 'EOF'
fn f() -> Int {
    let x = 1
    return x;
}
EOF
reject nosemi 3:5 "expected ';' but found 'return'"

typed 2:10 "expected '{' but found 'return'" << 'EOF'
if b return 1;
EOF
typed 2:29 "expected '{' but found 'return'" << 'EOF'
if b { return 1; } else return 2;
EOF
typed 2:5 "$(by_mode "there is no assignment" "'a' is a parameter and cannot be assigned; only a 'var' can")" << 'EOF'
a = 1;
EOF
typed 2:10 "expected '=' but found ';'" << 'EOF'
let x;
EOF
typed 2:13 "expected an expression but found ';'" << 'EOF'
let x = ;
EOF
typed 2:11 "'return' needs a value" << 'EOF'
return;
EOF
typed 2:14 "expected ';' but found '=' ($(by_mode "there is no assignment" "an assignment is a statement of its own"); '==' compares)" << 'EOF'
return a = 1;
EOF
typed 2:23 "unexpected ';' (no ';' after '}' and no empty statements)" << 'EOF'
if b { return 1; };
EOF
typed 2:18 "comparisons cannot be chained" << 'EOF'
return a < 1 < 2;
EOF
typed 2:19 "comparisons cannot be chained" << 'EOF'
return a == 1 == b;
EOF
typed 2:14 "unexpected '&'; use 'and'" << 'EOF'
return b && b;
EOF
typed 2:14 "unexpected '|'; use 'or'" << 'EOF'
return b || b;
EOF
typed 2:12 "unexpected '!'; use 'not'" << 'EOF'
return !b;
EOF
typed 2:17 "'not' needs parentheses here" << 'EOF'
return b == not b;
EOF
typed 2:13 "Text literals use double quotes" << 'EOF'
let t = 'x';
EOF
typed 2:5 "block comments are not supported" << 'EOF'
/* c */ return 1;
EOF
typed 2:13 "$(by_mode "function calls are not supported" "function 'f' cannot call itself")" << 'EOF'
return f(1);
EOF
typed 2:13 "Int literals have no decimal point" << 'EOF'
return 1.5;
EOF
typed 2:14 "unexpected 'a' in Int literal" << 'EOF'
return 12abc;
EOF
typed 2:14 "unexpected character '\$'" << 'EOF'
return a $ 1;
EOF
typed 2:18 "expected ')' but found ';'" << 'EOF'
return (a + 1;
EOF
typed 2:5 "$(by_mode "expected 'let', 'if', 'return' or '}'" "expected 'let', 'var', 'if', 'for', 'return', an assignment or '}'") but found 'else'" << 'EOF'
else { return 1; }
EOF
typed 2:5 "functions cannot be nested" << 'EOF'
fn g() -> Int { return 1; }
EOF

src noparamtype << 'EOF'
fn f(a) -> Int { return 1; }
EOF
reject noparamtype 1:7 "expected ':' and a type after the parameter name"

src noarrow << 'EOF'
fn f(a: Int) { return 1; }
EOF
reject noarrow 1:14 "expected '->' and a return type"

src badtype << 'EOF'
fn f(a: String) -> Int { return 1; }
EOF
reject badtype 1:9 "expected a type ($(by_mode "Int, Text or Bool" "Int, Text, Bool, Bytes, Samples, File or a record declared above")) but found 'String'"

src lowertype << 'EOF'
fn f(a: Int) -> int { return 1; }
EOF
reject lowertype 1:17 "expected a type ($(by_mode "Int, Text or Bool" "Int, Text, Bool or a record declared above")) but found 'int'"

src trailingcomma << 'EOF'
fn f(a: Int,) -> Int { return 1; }
EOF
reject trailingcomma 1:13 "expected a parameter name but found ')'"

src twofns << 'EOF'
fn f() -> Int { return 1; }
fn g() -> Int { return 2; }
EOF
if [ -n "$V" ]; then reject twofns 2:1 "only one function per file"; else accept twofns 'fn g() -> Int'; fi

src garbage << 'EOF'
fn f() -> Int { return 1; } 7
EOF
reject garbage 1:29 "expected $(by_mode "end of file after the function" "'fn', 'record' or end of file") but found '7'"

src notfn << 'EOF'
int f(void) { return 1; }
EOF
reject notfn 1:1 "expected 'fn' but found 'int'"

printf 'fn f() -> Int {\n    return 1;\n' > "$T/unclosed.ok"
reject unclosed 3:1 "expected '}' but found end of file"

# ---------------------------------------------------------------- literals

typed 2:12 "Int literal is out of range" << 'EOF'
return 9223372036854775808;
EOF
typed 2:14 "Int literal is out of range" << 'EOF'
return -(9223372036854775808);
EOF
typed 2:16 "Int literal is out of range" << 'EOF'
return 1 - 9223372036854775808;
EOF
typed 2:13 "Int literal is out of range" << 'EOF'
return -9223372036854775809;
EOF
typed 2:12 "Int literal is out of range" << 'EOF'
return 18446744073709551616;
EOF
typed 2:12 "Int literal is out of range" << 'EOF'
return 99999999999999999999999999999999999999999;
EOF
typed 2:13 "unterminated Text literal" << 'EOF'
let t = "abc;
EOF
typed 2:15 "unknown escape in Text literal" << 'EOF'
let t = "a\x41";
EOF
typed 2:14 "unknown escape in Text literal" << 'EOF'
let t = "\0";
EOF
typed 2:14 "unknown escape in Text literal" << 'EOF'
let t = "\'";
EOF
typed 2:13 "unterminated Text literal" << 'EOF'
let t = "a\";
EOF

{
    printf 'fn f(a: Text) -> Bool {\n    return a == "'
    repeat 1025 x
    printf '";\n}\n'
} > "$T/toolong.ok"
reject toolong 2:17 "Text literal is longer than 1024 bytes"

# ---------------------------------------------------------------- limits

# params N -> "p1: Int, ..., pN: Int"
params() { awk -v n="$1" 'BEGIN { for (i = 1; i <= n; i++) printf "%sp%d: Int", (i > 1 ? ", " : ""), i }'; }

printf 'fn many(%s) -> Int { return p1 + p32; }\n' "$(params 32)" > "$T/params32.ok"
build params32
run 0 33 params32 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32
printf 'fn many(%s) -> Int { return p1; }\n' "$(params 33)" > "$T/params33.ok"
reject params33 any "more than 32 parameters"

printf 'fn f(a: Int) -> Int { return %sa%s; }\n' "$(repeat 99 '(')" "$(repeat 99 ')')" > "$T/parens99.ok"
build parens99
run 0 4 parens99 4
printf 'fn f(a: Int) -> Int { return %sa%s; }\n' "$(repeat 100 '(')" "$(repeat 100 ')')" > "$T/parens100.ok"
reject parens100 any "nesting is deeper than 100 levels"
printf 'fn f(a: Int) -> Int { return %sa; }\n' "$(repeat 5000 '- ')" > "$T/minuses.ok"
reject minuses any "nesting is deeper than 100 levels"
printf 'fn f(a: Bool) -> Bool { return %sa; }\n' "$(repeat 5000 'not ')" > "$T/nots.ok"
reject nots any "nesting is deeper than 100 levels"

printf 'fn f(a: Int) -> Int { return a%s; }\n' "$(repeat 100 ' + a')" > "$T/chain101.ok"
build chain101
run 0 101 chain101 1
printf 'fn f(a: Int) -> Int { return a%s; }\n' "$(repeat 101 ' + a')" > "$T/chain102.ok"
reject chain102 any "expression nests more than 100 operations; split it with 'let'"
printf 'fn f(a: Int) -> Int { return a%s; }\n' "$(repeat 200000 ' + a')" > "$T/chainhuge.ok"
reject chainhuge any "expression nests more than 100 operations"

printf 'fn f(a: Bool) -> Int { %s return 1; %s return 0; }\n' "$(repeat 99 'if a {')" "$(repeat 99 '}')" > "$T/ifs99.ok"
build ifs99
run 0 1 ifs99 true
run 0 0 ifs99 false
printf 'fn f(a: Bool) -> Int { %s return 1; %s return 0; }\n' "$(repeat 100 'if a {')" "$(repeat 100 '}')" > "$T/ifs100.ok"
reject ifs100 any "nesting is deeper than 100 levels"

{
    printf 'fn pick(a: Int) -> Int {\n    if a == 0 { return 0; }\n'
    awk 'BEGIN { for (i = 1; i <= 60; i++) printf "    else if a == %d { return %d; }\n", i, i * 2 }'
    printf '    else { return -1; }\n}\n'
} > "$T/elseifs.ok"
build elseifs
run 0 0 elseifs 0
run 0 120 elseifs 60
run 0 -1 elseifs 61

{
    printf 'fn lets(a: Int) -> Int {\n'
    awk 'BEGIN { for (i = 1; i <= 1023; i++) printf "    let v%d = a;\n", i }'
    printf '    return v1023;\n}\n'
} > "$T/lets.ok" # 1 parameter + 1023 lets = 1024 names in scope
build lets
run 0 6 lets 6
{
    printf 'fn lets(a: Int) -> Int {\n'
    awk 'BEGIN { for (i = 1; i <= 1024; i++) printf "    let v%d = a;\n", i }'
    printf '    return v1024;\n}\n'
} > "$T/lets1025.ok"
reject lets1025 1025:9 "more than 1024 names in scope"

# ---------------------------------------------------------------- embedding

if "$OK" "emit$V" "$T/parking.ok" > "$T/embed_parking.c" && "$OK" "emit$V" "$T/calc.ok" > "$T/embed_calc.c" \
    && $CC $STRICT -DOK_NO_MAIN tests/embed_host.c "$T/embed_parking.c" "$T/embed_calc.c" -o "$T/embed" 2> "$T/embed.err"; then
    ok
    run 0 "embedded ok" embed
else
    bad "embedding: $(head -5 "$T/embed.err")"
fi

# ---------------------------------------------------------------- conditional expressions (v0.2)

if [ -z "$V" ]; then
    src cond << 'EOF'
fn cond(n: Int, a: Int, b: Int, p: Bool, q: Bool) -> Int {
    if n == 0 { return if p then a + b else a; }            // skips an overflow in either branch
    if n == 1 { return if p then a else a + b; }
    if n == 2 { return if b == 0 then 0 else a / b; }       // skips a division by zero
    if n == 3 { return if b != 0 then a % b else -1; }
    if n == 4 { return if a / b > 0 then 1 else 2; }        // the condition always runs
    if n == 5 { return if p then 1 else 2 + 3; }            // else takes the whole sum
    if n == 6 { return (if p then 1 else 2) + 3; }
    if n == 7 { return 10 * (if p then 1 else 2) - (if q then 3 else 4); }
    if n == 8 { return if p then 1 else if q then 2 else 3; }
    if n == 9 { return if p then if q then 1 else 2 else 3; }
    if n == 10 { return if p or q and false then 1 else 2; } // p or (q and false)
    if n == 11 { return if not p and q then 1 else 2; }
    if n == 12 { return if if p then q else not q then 1 else 2; }
    if n == 13 { if if p then q else false { return 1; } return 2; }
    if n == 14 { return -(if p then a else b); }
    if n == 15 { let x: Int = if p then a + b else 7; return if q then x else 8; } // let is eager
    if n == 16 { return (if p then a + b else a) + (if q then a / 0 else 0); } // left to right
    if n == 17 { return if p then -9223372036854775808 else 9223372036854775807; }
    if n == 18 { return if p then if q then a + b else 5 else a / 0; }
    return 0;
}
EOF
    accept cond 'fn cond(n: Int, a: Int, b: Int, p: Bool, q: Bool) -> Int'
    # shellcheck disable=SC2086
    build cond $SAN
    run 0 $MAX cond 0 $MAX 1 false false
    run 3 "" cond 0 $MAX 1 true false
    said "Int overflow"
    run 0 $MAX cond 1 $MAX 1 true false
    run 3 "" cond 1 $MAX 1 false false
    said "Int overflow"
    run 0 0 cond 2 7 0 false false
    run 0 3 cond 2 7 2 false false
    run 3 "" cond 2 $MIN -1 false false
    said "Int overflow"
    run 0 -1 cond 3 7 0 false false
    run 0 1 cond 3 7 2 false false
    run 3 "" cond 4 7 0 false false
    said "division by zero"
    run 0 1 cond 4 7 2 false false
    run 0 1 cond 5 0 0 true false
    run 0 5 cond 5 0 0 false false
    run 0 4 cond 6 0 0 true false
    run 0 5 cond 6 0 0 false false
    run 0 7 cond 7 0 0 true true
    run 0 16 cond 7 0 0 false false
    run 0 1 cond 8 0 0 true true
    run 0 2 cond 8 0 0 false true
    run 0 3 cond 8 0 0 false false
    run 0 1 cond 9 0 0 true true
    run 0 2 cond 9 0 0 true false
    run 0 3 cond 9 0 0 false true
    run 0 1 cond 10 0 0 true false
    run 0 2 cond 10 0 0 false true
    run 0 1 cond 11 0 0 false true
    run 0 2 cond 11 0 0 true true
    run 0 1 cond 12 0 0 true true
    run 0 2 cond 12 0 0 true false
    run 0 1 cond 12 0 0 false false
    run 0 1 cond 13 0 0 true true
    run 0 2 cond 13 0 0 false true
    run 0 -4 cond 14 4 5 true false
    run 3 "" cond 14 4 $MIN false false
    run 0 8 cond 15 1 2 true false
    run 3 "" cond 15 $MAX 1 true false # the unselected x was still computed by its let
    run 0 7 cond 15 $MAX 1 false true
    run 3 "" cond 16 $MAX 1 true true
    said "Int overflow"
    run 3 "" cond 16 $MAX 1 false true
    said "division by zero"
    run 0 $MAX cond 16 $MAX 1 false false
    run 0 $MIN cond 17 0 0 true false
    run 0 $MAX cond 17 0 0 false false
    run 0 5 cond 18 $MAX 1 true false
    run 3 "" cond 18 $MAX 1 true true
    said "Int overflow"
    run 3 "" cond 18 $MAX 1 false false
    said "division by zero"

    src condtext << 'EOF'
fn condtext(n: Int, a: Text, b: Text) -> Text {
    let picked = if n == 0 then a else if n == 1 then b else "neither";
    return if picked == "" then "empty" else picked;
}
EOF
    build condtext
    run 0 left condtext 0 left right
    run 0 right condtext 1 left right
    run 0 neither condtext 2 left right
    run 0 empty condtext 0 "" right

    src condbool << 'EOF'
fn condbool(p: Bool, a: Int, b: Int) -> Bool {
    let safe = if b == 0 then false else a / b > 2;
    return safe or (if p then a > b else not (a > b)) and a != 0;
}
EOF
    build condbool
    run 0 true condbool false 9 3
    run 0 true condbool true 9 0
    run 0 false condbool false 9 0
    run 0 false condbool false 0 5

    # Layout is free, and comments may sit between the parts.
    printf 'fn lines(a: Int) -> Int {\r\n    return if a > 0 // positive\r\n        then 1\r\n        else(if a<0 then-1 else 0);\r\n}\r\n' > "$T/lines.ok"
    build lines
    run 0 1 lines 5
    run 0 -1 lines -5
    run 0 0 lines 0

    # Names that only begin like the keyword are ordinary names.
    src thenish << 'EOF'
fn thenish(thenx: Int, Then: Int, then_: Bool) -> Int { return if then_ then thenx else Then; }
EOF
    build thenish
    run 0 1 thenish 1 2 true
    run 0 2 thenish 1 2 false

    typed 2:15 "'if' condition must be Bool but is Int" << 'EOF'
return if a then 1 else 2;
EOF
    typed 2:15 "'if' condition must be Bool but is Text" << 'EOF'
return if s then 1 else 2;
EOF
    typed 2:29 "both branches of a conditional expression must have the same type, but 'then' gives Int and 'else' gives Text" << 'EOF'
return if b then 1 else s;
EOF
    typed 2:29 "'then' gives Int and 'else' gives Bool" << 'EOF'
return if b then 1 else if b then true else false;
EOF
    typed 2:12 "function 'f' returns Int, but this value is Text" << 'EOF'
return if b then "x" else s;
EOF
    typed 2:19 "'t' is declared Text but its value is Int" << 'EOF'
let t: Text = if b then 1 else 2;
EOF
    typed 2:14 "'+' needs Int operands, but the right side is Text" << 'EOF'
return a + (if b then "x" else s);
EOF
    typed 2:24 "'+' needs Int operands, but the right side is Bool" << 'EOF'
return if b then 1 + b else 2;
EOF
    typed 2:29 "unknown name 'zz'" << 'EOF'
return if b then 1 else zz;
EOF
    typed 2:8 "'if' condition must be Bool but is Int" << 'EOF'
if if b then 1 else 2 { return 1; }
EOF
    typed 2:23 "expected 'else' (a conditional expression needs both branches) but found ';'" << 'EOF'
return if b then 1;
EOF
    typed 2:17 "expected 'then' but found '1'" << 'EOF'
return if b 1 else 2;
EOF
    typed 2:17 "expected 'then' but found '{'" << 'EOF'
return if b { 1 } else { 2 };
EOF
    typed 2:22 "expected an expression but found 'else'" << 'EOF'
return if b then else 2;
EOF
    typed 2:28 "expected an expression but found ';'" << 'EOF'
return if b then 1 else;
EOF
    typed 2:16 "a conditional expression needs parentheses here" << 'EOF'
return 1 + if b then 1 else 2;
EOF
    typed 2:13 "a conditional expression needs parentheses here" << 'EOF'
return -if b then 1 else 2;
EOF
    typed 2:16 "a conditional expression needs parentheses here" << 'EOF'
return not if b then b else b;
EOF
    typed 2:17 "a conditional expression needs parentheses here" << 'EOF'
return a == if b then 1 else 2;
EOF
    typed 2:18 "a conditional expression needs parentheses here" << 'EOF'
return b and if b then b else b;
EOF
    typed 2:10 "an 'if' statement uses braces" << 'EOF'
if b then return 1;
EOF
    typed 2:9 "expected a name after 'let', but 'then' is a reserved word" << 'EOF'
let then = 1;
EOF
    typed 2:12 "expected an expression but found 'then'" << 'EOF'
return then;
EOF
    typed 2:5 "but found 'then'" << 'EOF'
then { return 1; }
EOF

    # The function body is one level; each nested conditional is one more.
    printf 'fn f(a: Int) -> Int { return %s0; }\n' "$(awk 'BEGIN { for (i = 1; i <= 99; i++) printf "if a == %d then %d else ", i, i * 2 }')" > "$T/conds99.ok"
    build conds99
    run 0 2 conds99 1
    run 0 198 conds99 99
    run 0 0 conds99 100
    printf 'fn f(a: Bool) -> Int { return %s0; }\n' "$(repeat 100 'if a then 1 else ')" > "$T/conds100.ok"
    reject conds100 any "nesting is deeper than 100 levels"
    printf 'fn f(a: Bool) -> Bool { return %sa; }\n' "$(repeat 200000 'if ')" > "$T/condhuge.ok"
    reject condhuge any "nesting is deeper than 100 levels"
fi

# ---------------------------------------------------------------- loops and var (v0.3)

if [ -z "$V" ]; then
    src loops << 'EOF'
fn loops(op: Int, a: Int, b: Int) -> Int {
    var t = 0;
    if op == 0 { for i in a..b { t = t + i; } return t; }
    if op == 1 {                                    // the end is computed once
        var end = b;
        for i in 0..end { end = end + 1; t = t + 1; }
        return t * 1000 + end;
    }
    if op == 2 {                                    // and so is the start
        var start = a;
        for i in start..b { start = 0; t = t + i; }
        return t;
    }
    if op == 3 { for i in 0..a { for j in i..b { t = t + 1; } } return t; }
    if op == 4 { for i in a..b { if i * i > 50 { return i; } } return -1; }
    if op == 5 { t = 1; for i in 1..a + 1 { t = t * i; } return t; }
    if op == 6 { for i in 10 / a..b { t = t + 1; } return t; }
    if op == 7 { for i in 0..10 / a { t = t + 1; } return t; }
    if op == 8 {                                    // a var in the body starts afresh each time
        for i in 0..a { var x: Int = 1; x = x + i; let y = x; x = 0; t = t + y; }
        for i in 0..a { t = t + 1; }                // sibling loops may reuse a name
        return t;
    }
    if op == 9 { for i in 0..a { return i + 100; } return -1; }
    if op == 10 { for i in 0..a { } return t; }
    if op == 11 { for i in if a > 0 then 1 else 2..b { t = t + i; } return t; }
    if op == 12 { let before = t; t = a; return before * 10 + t; } // let copies the value
    if op == 13 { t = a; t = b - t; t = -t; return t; }
    if op == 14 { for i in a..b { t = i; } return t; }
    return 0;
}
EOF
    accept loops 'fn loops(op: Int, a: Int, b: Int) -> Int'
    # shellcheck disable=SC2086
    build loops $SAN
    run 0 10 loops 0 0 5
    run 0 -3 loops 0 -3 3
    run 0 0 loops 0 5 5
    run 0 0 loops 0 5 4
    run 0 0 loops 0 $MAX $MIN
    run 0 $MIN loops 0 $MIN -9223372036854775807
    run 3 "" loops 0 9223372036854775804 $MAX
    said "Int overflow"
    run 0 9223372036854775806 loops 14 9223372036854775803 $MAX # stops before the counter can overflow
    run 0 5010 loops 1 0 5
    run 0 0 loops 1 0 0
    run 0 9 loops 2 2 5
    run 0 9 loops 3 3 4
    run 0 8 loops 4 0 100
    run 0 -1 loops 4 0 8
    run 0 -9 loops 4 -9 100
    run 0 2432902008176640000 loops 5 20 0
    run 3 "" loops 5 21 0
    said "Int overflow"
    run 0 1 loops 5 0 0
    run 3 "" loops 5 $MAX 0
    run 0 3 loops 6 5 5
    run 3 "" loops 6 0 5
    said "division by zero"
    run 0 5 loops 7 2 0
    run 3 "" loops 7 0 0
    run 0 14 loops 8 4 0
    run 0 100 loops 9 3 0
    run 0 -1 loops 9 0 0
    run 0 0 loops 10 1000000 0
    run 0 3 loops 11 1 3
    run 0 2 loops 11 0 3
    run 0 7 loops 12 7 0
    run 0 4 loops 13 9 5
    run 3 "" loops 13 0 $MIN

    # The new words are not reserved: every v0.2 program still means the same.
    src words << 'EOF'
fn words(var: Int, for: Int, in: Int, len: Int, sync: Int, File: Int, Bytes: Text, Samples: Bool) -> Int {
    let read_at = var + for * in;
    let while = if Samples and Bytes == "b" then len else sync;
    let write_at = read_at - while;
    return write_at + File;
}
EOF
    build words
    run 0 14 words 1 2 3 4 5 11 b true
    if "$OK" check-v1 "$T/words.ok" > /dev/null 2>&1; then bad "words: v0.1 accepts a conditional"; else ok; fi
    src wordstoo << 'EOF'
fn wordstoo(n: Int) -> Int {
    var var = 0;
    var for = 1;
    for in in 0..n { var = var + in; for = for * 2; }
    var = var + 1;
    return var * 1000 + for;
}
EOF
    build wordstoo
    run 0 7016 wordstoo 4

    printf 'fn dense(n:Int)->Int{var t=0;for i in-1..n{if i%%2==0{t=t+i;}else{t=t-1;}}return t;}' > "$T/denseloop.ok"
    build denseloop
    run 0 3 denseloop 5

    printf 'fn f(n: Int) -> Int { %s return n; %s return 0; }\n' \
        "$(awk 'BEGIN { for (i = 1; i <= 99; i++) printf "for i%d in 0..n {", i }')" "$(repeat 99 '}')" > "$T/fors99.ok"
    build fors99
    run 0 1 fors99 1
    run 0 0 fors99 0
    printf 'fn f(n: Int) -> Int { %s return n; %s return 0; }\n' \
        "$(awk 'BEGIN { for (i = 1; i <= 100; i++) printf "for i%d in 0..n {", i }')" "$(repeat 100 '}')" > "$T/fors100.ok"
    reject fors100 any "nesting is deeper than 100 levels"

    # ------------------------------------------------ rejected loops and assignments

    typed 2:20 "'x' is a 'let' and cannot be assigned; only a 'var' can" << 'EOF'
let x = 1;     x = 2;
EOF
    typed 2:28 "'i' is a loop index and cannot be assigned" << 'EOF'
for i in 0..a { if b { i = 0; } }
EOF
    typed 2:5 "unknown name 'x'; define it first with 'var'" << 'EOF'
x = 1;
EOF
    typed 2:13 "unknown name 'x'" << 'EOF'
var x = x + 1;
EOF
    typed 2:13 "a 'var' holds an Int, but this value is Bool; use 'let'" << 'EOF'
var x = a == 1;
EOF
    typed 2:13 "a 'var' holds an Int, but this value is Text; use 'let'" << 'EOF'
var x = s;
EOF
    typed 2:19 "'x' is declared Bool but its value is Int" << 'EOF'
var x: Bool = 1;
EOF
    typed 2:19 "a 'var' holds an Int, but this value is Bool" << 'EOF'
var x: Bool = b;
EOF
    typed 2:20 "'x' is Int, but this value is Bool" << 'EOF'
var x = 0; x = b;
EOF
    typed 2:9 "'a' is already defined at line 1, column 6" << 'EOF'
var a = 1;
EOF
    typed 2:20 "'x' is already defined at line 2, column 9" << 'EOF'
var x = 1; let x = 2;
EOF
    typed 2:9 "'a' is already defined" << 'EOF'
for a in 0..3 { }
EOF
    typed 2:25 "'i' is already defined at line 2, column 9" << 'EOF'
for i in 0..3 { for i in 0..3 { } }
EOF
    typed 2:33 "unknown name 'i'" << 'EOF'
for i in 0..3 { }    return i;
EOF
    typed 2:43 "unknown name 'x'" << 'EOF'
for i in 0..3 { var x = i; }   return x;
EOF
    typed 2:17 "unknown name 'i'" << 'EOF'
for i in 0..i { }
EOF
    typed 2:14 "a loop bound must be Int but is Bool" << 'EOF'
for i in b..3 { }
EOF
    typed 2:17 "a loop bound must be Int but is Text" << 'EOF'
for i in 0..s { }
EOF
    typed 2:31 "unreachable statement" << 'EOF'
for i in 0..3 { return 1; let x = 2; }
EOF
    typed 2:11 "expected 'in' but found '='" << 'EOF'
for i = 0..3 { }
EOF
    typed 2:16 "expected '..' but found '{'; a loop is: for i in 0..n { ... }" << 'EOF'
for i in a { }
EOF
    typed 2:18 "expected an expression but found '{'" << 'EOF'
for i in 0.. { }
EOF
    typed 2:19 "expected '{' but found 'return'" << 'EOF'
for i in 0..3 return 1;
EOF
    typed 2:9 "expected a name after 'for', but 'if' is a reserved word" << 'EOF'
for if in 0..3 { }
EOF
    typed 2:9 "expected a name after 'var', but 'let' is a reserved word" << 'EOF'
var let = 1;
EOF
    typed 2:10 "expected '=' but found ';'" << 'EOF'
var x;
EOF
    typed 2:7 "there is no '+='; write: a = a + ...;" << 'EOF'
a += 1;
EOF
    typed 2:5 "expected 'let', 'var', 'if', 'for', 'return' or an assignment" << 'EOF'
break;
EOF
    typed 2:5 "expected 'let', 'var', 'if', 'for', 'return' or an assignment" << 'EOF'
a + 1;
EOF
    typed 2:14 "expected ';' but found '..'" << 'EOF'
let x = 1..2;
EOF
    typed 2:14 "Int literals have no decimal point" << 'EOF'
let x = 1.5;
EOF
    typed 2:13 "'a' is Int; only a record has fields" << 'EOF'
let x = a.b;
EOF
    src looponly << 'EOF'
fn f(a: Int) -> Int {
    for i in 0..a { return i; }
}
EOF
    reject looponly 3:1 "without a 'return'" # the loop may run zero times
fi

# ---------------------------------------------------------------- step, add_fits, min and clamp (v0.4)

if [ -z "$V" ]; then
    src steps << 'EOF'
fn steps(op: Int, a: Int, b: Int, s: Int) -> Int {
    var t = 0;
    if op == 0 { for i in 0..b step s { t = t * 10 + i; } return t; }
    if op == 1 { for i in a..b step s { t = t + 1; } return t; }       // number of passes
    if op == 2 { t = -1; for i in a..b step s { t = i; } return t; }   // last index
    if op == 3 {                                    // end and step are computed once
        var end = b;
        var by = s;
        for i in a..end step by { end = 0; by = by + 1; t = t * 10 + i; }
        return t * 100 + by;
    }
    if op == 4 {                                    // and so is the start
        var start = a;
        for i in start..b step s { start = 100; t = t * 10 + i; }
        return t;
    }
    if op == 5 { for i in 1 / a..9223372036854775807 + b step 0 { } return t; }
    if op == 6 { for i in 0..9223372036854775807 + b step 1 / s { } return t; }
    if op == 7 { for i in 0..b step 3 { for j in i..b step i + 1 { t = t * 10 + j; } } return t; }
    if op == 8 { for i in 0..b step 1 { t = t + i; } return t; }
    if op == 9 { for i in 9223372036854775800..9223372036854775807 step 3 { t = i; } return t; }
    if op == 10 { for i in -9223372036854775808..9223372036854775807 step 9223372036854775807 { t = t + 1; } return t; }
    if op == 11 { for i in 0..if a > 0 then b else a step if a > 0 then s else 1 { t = t * 10 + i; } return t; }
    if op == 12 { for i in a..b step 0 { t = 5; } return t; }
    return 0;
}
EOF
    accept steps 'fn steps(op: Int, a: Int, b: Int, s: Int) -> Int'
    # shellcheck disable=SC2086
    build steps $SAN
    run 0 369 steps 0 0 10 3
    run 0 36 steps 0 0 9 3 # the end is not included
    run 0 0 steps 0 0 1 3
    run 0 0 steps 0 0 0 3
    run 0 0 steps 0 0 -5 3
    run 0 123456789 steps 0 0 10 1
    for s in 0 -1 $MIN; do # a bad step is an error even if the loop is empty
        for b in 10 0 -5 $MIN; do
            run 3 "" steps 0 0 $b $s
            said "runtime error: loop step is not positive"
        done
        run 3 "" steps 1 $MAX $MIN $s
    done
    run 3 "" steps 12 5 1 0
    said "loop step is not positive"
    run 0 1 steps 1 0 $MAX $MAX # the step past the last index would overflow
    run 0 2 steps 1 0 $MAX 9223372036854775806
    run 0 2 steps 1 -1 $MAX $MAX
    run 0 3 steps 1 $MIN $MAX $MAX
    run 0 3 steps 10 0 0 0
    run 0 0 steps 1 $MAX $MIN 1
    run 0 0 steps 1 5 5 $MAX
    run 0 9223372036854775806 steps 2 9223372036854775801 $MAX 5
    run 0 9223372036854775806 steps 9 0 0 0
    run 0 4 steps 1 $MIN -9223372036854775800 2
    run 0 -9223372036854775802 steps 2 $MIN -9223372036854775800 2
    run 0 3 steps 2 -7 5 5
    run 0 14706 steps 3 1 8 3
    run 0 2468 steps 4 2 9 2
    run 3 "" steps 5 0 0 0 # start, end, step, and only then the test of the step
    said "division by zero"
    run 3 "" steps 5 1 1 0
    said "Int overflow"
    run 3 "" steps 5 1 0 0
    said "loop step is not positive"
    run 3 "" steps 6 0 1 0
    said "Int overflow"
    run 3 "" steps 6 0 0 0
    said "division by zero"
    run 0 1233 steps 7 0 4 0
    run 0 10 steps 8 0 5 0
    run 0 24 steps 11 1 5 2
    run 0 0 steps 11 0 5 0

    src limits << 'EOF'
fn limits(op: Int, x: Int, y: Int, z: Int) -> Int {
    if op == 0 { return if add_fits(x, y) then x + y else z; }
    if op == 1 { return min(x, y); }
    if op == 2 { return clamp(x, y, z); }
    if op == 3 { return min(1 / x, 9223372036854775807 + y); }          // left to right, and
    if op == 4 { return clamp(1 / x, 9223372036854775807 + y, z); }     // before clamp looks at its limits
    if op == 5 { return clamp(x, 3, 1); }
    if op == 6 { return min(min(x, y), z) * 10 + clamp(min(x, 5), -5, y); }
    if op == 7 { return if y != 0 and add_fits(x / y, z) or not add_fits(z, 1) then 1 else 0; }
    if op == 8 { return min(x, x) + clamp(x, x, x); }
    let fits = add_fits(x, y);
    let same: Bool = fits == add_fits(y, x);
    return if same then 1 else 0;
}
EOF
    accept limits 'fn limits(op: Int, x: Int, y: Int, z: Int) -> Int'
    # shellcheck disable=SC2086
    build limits $SAN
    run 0 5 limits 0 2 3 -7
    run 0 $MAX limits 0 $MAX 0 -7
    run 0 -7 limits 0 $MAX 1 -7
    run 0 -7 limits 0 1 $MAX -7
    run 0 $MAX limits 0 1 9223372036854775806 -7
    run 0 -7 limits 0 $MAX $MAX -7
    run 0 -1 limits 0 $MAX $MIN -7
    run 0 -1 limits 0 $MIN $MAX -7
    run 0 $MIN limits 0 $MIN 0 -7
    run 0 -7 limits 0 $MIN -1 -7
    run 0 -7 limits 0 -1 $MIN -7
    run 0 $MIN limits 0 -1 -9223372036854775807 -7
    run 0 -7 limits 0 $MIN $MIN -7
    run 0 2 limits 1 2 3 0
    run 0 2 limits 1 3 2 0
    run 0 $MIN limits 1 $MAX $MIN 0
    run 0 $MIN limits 1 $MIN $MAX 0
    run 0 4 limits 1 4 4 0
    run 0 5 limits 2 5 0 10
    run 0 0 limits 2 -1 0 10
    run 0 10 limits 2 11 0 10
    run 0 0 limits 2 0 0 10
    run 0 10 limits 2 10 0 10
    run 0 7 limits 2 100 7 7
    run 0 $MAX limits 2 $MAX $MIN $MAX
    run 0 $MIN limits 2 $MIN $MIN $MAX
    run 0 $MIN limits 2 $MAX $MIN $MIN
    run 3 "" limits 2 5 1 0
    said "runtime error: clamp with lo above hi"
    run 3 "" limits 2 5 $MAX $MIN
    run 3 "" limits 3 0 1 0
    said "division by zero"
    run 3 "" limits 3 1 1 0
    said "Int overflow"
    run 0 1 limits 3 1 0 0
    run 3 "" limits 4 0 1 0
    said "division by zero"
    run 3 "" limits 4 1 1 0
    said "Int overflow"
    run 3 "" limits 4 1 0 0
    said "clamp with lo above hi"
    run 3 "" limits 5 2 0 0
    said "clamp with lo above hi"
    run 0 14 limits 6 4 7 1
    run 0 1 limits 7 $MAX 1 0
    run 0 0 limits 7 $MAX 1 1
    run 0 1 limits 7 0 0 $MAX
    run 0 12 limits 8 6 0 0
    run 0 1 limits 9 $MAX 1 0

    # Ranges that the compiler knows, at the ends of the types it picks from them.
    src ranges << 'EOF'
fn ranges(op: Int, a: Int) -> Int {
    let r16 = a % 65536;                    // -65535..65535
    if op == 0 { return r16 * 32768; }
    if op == 1 { return r16 * 65536; }
    if op == 2 { return r16 * r16; }
    if op == 3 { return (r16 + 2147418112) - r16 + r16; }
    if op == 4 { return r16 * 140737488355328 * 2; }
    if op == 5 { return a % 9223372036854775807 + 1; }
    if op == 6 { return a % 9223372036854775807 + 2; }
    if op == 7 { return -(a % 9223372036854775807) - 2; }
    if op == 8 { return -clamp(a, -2147483648, 5); }
    if op == 9 { return clamp(a, -2147483648, 2147483647) + 1; }
    if op == 10 { return clamp(a, -2147483648, 2147483647) - 1; }
    if op == 11 { return clamp(a, -2147483648, -1) / -1; }
    if op == 12 { return clamp(a, -7, 7) / 2 * 10 + clamp(a, -7, 7) % 4; }
    if op == 13 { return 100 / clamp(a, 0, 7); }
    if op == 14 { return 100 % clamp(a, 0, 7); }
    if op == 15 { return if r16 == 3000000000 or 3000000000 < r16 then 1 else if r16 > -3000000000 then 2 else 3; }
    if op == 16 { return -(if a > 0 then 1 else -9223372036854775808); }
    if op == 17 { return (if a > 0 then 2147483647 else 1) + (if a > 0 then 1 else 0); }
    if op == 18 { return 2147483647 + 1 + (-2147483648 - 1) * 2; }
    if op == 19 { return 9223372036854775807 * clamp(a, -1, 2); }
    if op == 20 { return clamp(a, -9223372036854775808, 0) / 1 + (a % 3) * -3074457345618258602; }
    let low = clamp(a, -9223372036854775808, -9223372036854775807);
    if op == 21 { return low / 1; }
    if op == 22 { return low % 9223372036854775807; }
    if op == 24 { return clamp(r16, 0, 65535) / clamp(a % 7, 1, 3) * 40000; }
    if op == 25 { return clamp(-r16, -65535, 0) / clamp(a % 7, 1, 3) * 40000; }
    if op == 31 { return a % 9223372036854775807 - 3; }
    if op == 26 { return clamp(a % 4, 5, 9) + 2147483643; }
    if op == 27 { return clamp(a % 4, -9, -5) - 2147483644; }
    if op == 28 { return (if a > 0 then 1 else 2147483647) + 1; }
    if op == 29 { return (if a > 0 then -1 else -2147483648) - 1; }
    if op == 30 { return min(a % 4, 2147483647) + min(r16, -5) - 2147483644; }
    return -low;
}
EOF
    # shellcheck disable=SC2086
    build ranges $SAN
    run 0 2147450880 ranges 0 65535
    run 0 -2147450880 ranges 0 -65535
    run 0 4294901760 ranges 1 65535
    run 0 -4294901760 ranges 1 -65535
    run 0 4294836225 ranges 2 -65535
    run 0 2147483647 ranges 3 65535
    run 0 9223090561878065152 ranges 4 32767
    run 3 "" ranges 4 32768
    run 0 -9223372036854775808 ranges 4 -32768
    run 3 "" ranges 4 -32769
    run 0 $MAX ranges 5 9223372036854775806
    run 0 1 ranges 5 $MAX
    run 0 0 ranges 5 $MIN
    run 3 "" ranges 6 9223372036854775806
    said "Int overflow"
    run 0 $MAX ranges 6 9223372036854775805
    run 0 $MIN ranges 7 9223372036854775806
    run 0 2147483648 ranges 8 $MIN
    run 0 -5 ranges 8 $MAX
    run 0 2147483648 ranges 9 $MAX
    run 0 -2147483649 ranges 10 $MIN
    run 0 2147483648 ranges 11 $MIN
    run 0 1 ranges 11 $MAX
    run 0 33 ranges 12 9
    run 0 -33 ranges 12 -9
    run 0 14 ranges 13 9
    run 3 "" ranges 13 -9
    said "division by zero"
    run 0 2 ranges 14 9
    run 3 "" ranges 14 0
    said "division by zero"
    run 0 2 ranges 15 65535
    run 0 -1 ranges 16 1
    run 3 "" ranges 16 0
    run 0 2147483648 ranges 17 1
    run 0 -2147483650 ranges 18 0
    run 0 -$MAX ranges 19 -5
    run 3 "" ranges 19 5
    run 0 -6148914691236517205 ranges 20 -9223372036854775807
    run 0 -6148914691236517204 ranges 20 5
    run 0 $MIN ranges 21 $MIN
    run 0 -9223372036854775807 ranges 21 0
    run 0 -1 ranges 22 $MIN
    run 0 0 ranges 22 0
    run 0 2621360000 ranges 24 65534
    run 0 -2621360000 ranges 25 65534
    run 3 "" ranges 31 -9223372036854775806
    run 0 2147483648 ranges 26 0
    run 0 -2147483649 ranges 27 0
    run 0 2147483648 ranges 28 0
    run 0 -2147483649 ranges 29 0
    run 0 -2147549182 ranges 30 -65535
    run 0 $MAX ranges 23 0
    run 3 "" ranges 23 $MIN
    said "Int overflow"

    # The new words are not reserved either.
    src step << 'EOF'
fn step(step: Int, min: Int, clamp: Int, add_fits: Bool) -> Int {
    var n = 0;
    for i in 0..step step step { n = n + 1; }
    for i in 0..(step) step(min) { n = n + 10; }
    for i in 0..if add_fits then step else 0 step if add_fits then 1 else clamp { n = n + 100; }
    return n + min(min, clamp) * 1000 + clamp(clamp, min, step) * 10000;
}
EOF
    accept step 'fn step(step: Int, min: Int, clamp: Int, add_fits: Bool) -> Int'
    build step
    run 0 32621 step 6 3 2 true

    # Older programs mean the same: no use of the new words depends on the version.
    src oldwords << 'EOF'
fn oldwords(n: Int) -> Int {
    var step = 1;
    var min = 0;
    let clamp = 2;
    for add_fits in min..step { min = min + clamp; step = step + add_fits; }
    for i in -2..n { min = min + step; }
    return min;
}
EOF
    build oldwords
    run 0 7 oldwords 3

    typed 2:24 "a loop step must be Int but is Bool" << 'EOF'
for i in 0..3 step b { }
EOF
    typed 2:24 "unknown name 'i'" << 'EOF'
for i in 0..3 step i { }
EOF
    typed 2:24 "expected an expression but found '{'" << 'EOF'
for i in 0..3 step { }
EOF
    typed 2:26 "expected '{' but found 'step'" << 'EOF'
for i in 0..3 step 2 step 2 { }
EOF
    typed 2:19 "expected '{' but found 'by'" << 'EOF'
for i in 0..3 by 2 { }
EOF
    typed 2:16 "expected '..' but found 'step'" << 'EOF'
for i in 3 step 2 { }
EOF
    typed 2:18 "too few arguments; the call is min(a, b)" << 'EOF'
let x = min(a);
EOF
    typed 2:23 "too many arguments; the call is min(a, b)" << 'EOF'
let x = min(a, a, a);
EOF
    typed 2:23 "too few arguments; the call is clamp(x, lo, hi)" << 'EOF'
let x = clamp(a, a);
EOF
    typed 2:26 "argument 2 of clamp(x, lo, hi) must be Int but is Bool" << 'EOF'
let x = clamp(1 + a, b, a);
EOF
    typed 2:22 "argument 1 of add_fits(x, y) must be Int but is Text" << 'EOF'
let x = add_fits(s, a);
EOF
    typed 2:28 "'+' needs Int operands, but the left side is Bool" << 'EOF'
let x = add_fits(a, a) + 1;
EOF
    typed 2:13 "a 'var' holds an Int, but this value is Bool" << 'EOF'
var x = add_fits(a, a);
EOF
    typed 2:8 "'if' condition must be Bool but is Int" << 'EOF'
if min(a, a) { }
EOF
    typed 2:5 "a call is not a statement; use its result, for example: let result = clamp(...);" << 'EOF'
clamp(a, 1, 2);
EOF
    typed 2:16 "unknown function 'max'; only len, read_at, write_at, sync, add_fits, min, clamp and functions defined earlier in this file can be called" << 'EOF'
let x = max(a, 1);
EOF
fi

# ---------------------------------------------------------------- Bytes, Samples and File (v0.3)

if [ -z "$V" ]; then
    # native NAME SIGNATURE: like accept and build, for a function that only C
    # can call. Its C has no main and must agree with systems_abi.h.
    native() {
        accept "$1" "$2"
        "$OK" emit "$T/$1.ok" > "$T/$1.c"
        if grep -q 'main(' "$T/$1.c"; then bad "$1: has a main"; else ok; fi
        cat "$T/$1.c" tests/systems_abi.h > "$T/$1.abi.c"
        for compiler in "$CC" gcc clang; do
            command -v "$compiler" > /dev/null 2>&1 || continue
            if $compiler $STRICT -fsyntax-only "$T/$1.abi.c" 2> "$T/$1.err"; then
                ok
            else
                bad "$1: $compiler: $(head -5 "$T/$1.err")"
            fi
        done
    }

    src elem << 'EOF'
fn elem(op: Int, b: Bytes, s: Samples, i: Int, v: Int) -> Int {
    if op == 0 { return b[i]; }
    if op == 1 { return s[i]; }
    if op == 2 { b[i] = v; return b[i]; }
    if op == 3 { s[i] = v; return s[i]; }
    if op == 4 { return len(b) * 1000 + len(s); }
    for k in 0..len(b) + 1 { b[k] = v; }
    return 0;
}
EOF
    native elem 'fn elem(op: Int, b: Bytes, s: Samples, i: Int, v: Int) -> Int'

    src order << 'EOF'
fn order(op: Int, file: File, b: Bytes, i: Int, d: Int) -> Int {
    if op == 0 { return b[0] + read_at(file, b, 0, 1); }
    if op == 1 { return read_at(file, b, 0, 1) + b[0]; }
    if op == 2 { b[i] = 1 / d; return 0; }
    if op == 3 { b[1 / d] = 9223372036854775807 + 1; return 0; }
    if op == 4 { if i >= 0 and i < len(b) and b[i] > 0 { return 1; } return -1; }
    if op == 5 { return if d == 0 then 0 else read_at(file, b, 0, 1); }
    if op == 6 { return read_at(file, b, 0, 1 / d); }
    b[1] = 42;
    return write_at(file, b, 0, len(b) + 1);
}
EOF
    native order 'fn order(op: Int, file: File, b: Bytes, i: Int, d: Int) -> Int'

    src io << 'EOF'
fn io(op: Int, file: File, b: Bytes, offset: Int, count: Int) -> Int {
    if op == 0 { return read_at(file, b, offset, count); }
    if op == 1 { let n = write_at(file, b, offset, count); return n; }
    var status = 0;
    status = sync(file);
    return status;
}
EOF
    native io 'fn io(op: Int, file: File, b: Bytes, offset: Int, count: Int) -> Int'

    src sort << 'EOF'
fn sort(b: Bytes) -> Int {
    let len = len(b);           // a built-in name is still free for a variable
    for i in 0..len {
        var low = i;
        for j in i + 1..len { if b[j] < b[low] { low = j; } }
        let t = b[i];
        b[i] = b[low];
        b[low] = t;
    }
    return len;
}
EOF
    native sort 'fn sort(b: Bytes) -> Int'

    src gain << 'EOF'
fn gain(s: Samples, num: Int, den: Int) -> Int {
    var clipped = 0;
    for i in 0..len(s) {
        let v = s[i] * num / den;
        if v > 32767 {
            s[i] = 32767;
            clipped = clipped + 1;
        } else if v < -32768 {
            s[i] = -32768;
            clipped = clipped + 1;
        } else {
            s[i] = v;
        }
    }
    return clipped;
}
EOF
    native gain 'fn gain(s: Samples, num: Int, den: Int) -> Int'

    src shift << 'EOF'
fn shift(file: File, buf: Bytes, size: Int, by: Int) -> Int {
    var at = 0;
    for part in 0..(size + len(buf) - 1) / len(buf) {
        let n = if size - at < len(buf) then size - at else len(buf);
        if read_at(file, buf, at, n) != n { return -1; }
        for i in 0..n { buf[i] = (buf[i] + by) % 256; }
        if write_at(file, buf, at, n) != n { return -1; }
        at = at + n;
    }
    return if sync(file) == 0 then at else -1;
}
EOF
    native shift 'fn shift(file: File, buf: Bytes, size: Int, by: Int) -> Int'

    src kinds << 'EOF'
fn kinds(b: Bytes, t: Text, p: Bool, file: File) -> Bool {
    return p and t == "go" and len(b) == 2 and b[0] == 1;
}
EOF
    native kinds 'fn kinds(b: Bytes, t: Text, p: Bool, file: File) -> Bool'

    # Loops that get a preflight. twin.c is the same function with every
    # preflight made to fail, so that only the copy with all checks runs.
    src reach << 'EOF'
fn reach(op: Int, d: Bytes, s: Bytes, from: Int, to: Int, by: Int, scale: Int, off: Int) -> Int {
    var n = 0;
    if op == 0 { for i in from..to step by { d[i * scale + off] = s[i]; n = n + 1; } return n; }
    if op == 1 { for i in from..to { d[i] = s[i * scale + off]; n = n + 1; } return n; }
    if op == 2 { for i in from..to step by { d[i] = min(d[i] + s[len(s) - 1 - i], 255); n = n + 1; } return n; }
    if op == 3 {
        for y in 0..to step 2 {
            for x in y..from step by {
                let at = y * scale + x;
                d[at] = (s[at] + s[at + off] + 1) / 2;
                n = n + 1;
            }
        }
        return n;
    }
    if op == 4 { for i in from..to { d[i] = d[s[i]]; n = n + 1; } return n; }         // one index depends on data,
    if op == 5 { for i in from..to { d[n] = s[i]; n = n + by; } return n; }           // one on a var of the loop
    if op == 6 { for i in from..to { d[i] = s[i] * scale + off; n = n + 1; } return n; }
    if op == 7 { for i in from..to step by { if s[i] == scale { return i; } } return -1; }
    if op == 8 { for i in from..to { d[clamp(i + off, 0, len(d) - 1)] = s[i % len(s)]; n = n + 1; } return n; }
    if op == 9 { for i in 0..10 { if i > 0 { d[i] = d[i - 1]; } d[i] = d[i] / 2; } return n; }
    if op == 10 { n = off; for i in from..to { d[i + n] = s[i]; } return n; }         // n does not change here
    return -1;
}
EOF
    native reach 'fn reach(op: Int, d: Bytes, s: Bytes, from: Int, to: Int, by: Int, scale: Int, off: Int) -> Int'
    sed 's/ bool \(ok_f[0-9]*\) = / bool \1 = false \&\& /; s/ok_fn_reach/ok_fn_twin/' "$T/reach.c" > "$T/twin.c"
    loops=$(grep -c ' bool ok_f[0-9]* = ' "$T/reach.c")
    if [ "$loops" -eq 11 ] && [ "$(grep -c 'false &&' "$T/twin.c")" -eq 11 ]; then ok; else bad "reach: $loops preflights, want 11"; fi
    src plain << 'EOF'
fn plain(a: Samples, b: Samples, d: Samples, n: Int) -> Int {
    for i in 0..n { d[i] = clamp((3 * a[i] + 2 * b[i]) / 4, -32768, 32767); }
    return n;
}
EOF
    "$OK" emit "$T/plain.ok" > "$T/plain.c"
    # The fast copy of the loop has no check and no way out, so a C compiler can vectorize it.
    if awk '/^ *if \(ok_f[0-9]*\) \{$/ { n++; next } /^ *\} else \{$/ { if (n == 2) n = 3 }
            n == 2 && /return|ok_get|ok_put/ { bad = 1 } END { exit !(n == 3 && !bad) }' "$T/plain.c"; then ok; else
        bad "plain: the fast copy still has checks"
    fi

    src returnsync << 'EOF'
fn returnsync(File: File, Bytes: Bytes) -> Int { return sync(File) + len((Bytes)); }
EOF
    accept returnsync 'fn returnsync(File: File, Bytes: Bytes) -> Int'

    # The host runs plain, optimized as the benchmark does, and with sanitizers.
    ASAN="-g -fsanitize=address,undefined -fno-sanitize-recover=all"
    parts=
    for name in elem order io sort gain shift kinds; do parts="$parts $T/$name.c"; done
    hosted=0
    for compiler in "$CC" gcc clang; do
        command -v "$compiler" > /dev/null 2>&1 || continue
        for flags in "-O0" "-O3" "-O1 $ASAN"; do
            # shellcheck disable=SC2086
            if [ "$flags" = "-O1 $ASAN" ] && ! { $compiler $ASAN "$T/san.c" -o "$T/san" && "$T/san"; } 2> /dev/null; then
                echo "note: no AddressSanitizer with $compiler; skipping that run"
                continue
            fi
            hosted=$((hosted + 1))
            # shellcheck disable=SC2086
            if $compiler $STRICT $flags -DOK_NO_MAIN tests/systems_host.c $parts -o "$T/systems$hosted" 2> "$T/systems.err"; then
                ok
                run 0 "systems ok" "systems$hosted" "$T/systems$hosted.data"
            else
                bad "systems: $compiler $flags: $(head -5 "$T/systems.err")"
            fi
            # shellcheck disable=SC2086
            if $compiler $STRICT $flags -DOK_NO_MAIN tests/loops_host.c "$T/reach.c" "$T/twin.c" -o "$T/loops$hosted" 2> "$T/loops.err"; then
                ok
                run 0 "loops ok" "loops$hosted"
            else
                bad "loops: $compiler $flags: $(head -5 "$T/loops.err")"
            fi
        done
    done

    # typed3 WHERE TEXT: like typed, with borrowed parameters
    typed3() {
        n=$((n + 1))
        {
            echo 'fn f(a: Int, s: Text, p: Bool, b: Bytes, w: Samples, h: File) -> Int {'
            printf '    '
            cat
            echo '    return 0;'
            echo '}'
        } > "$T/type$n.ok"
        reject "type$n" "$1" "$2"
    }

    typed3 2:12 "'b' is a buffer; use an element of it, its len, or pass it to a function" << 'EOF'
return b;
EOF
    typed3 2:13 "'w' is a buffer" << 'EOF'
let c = w;
EOF
    typed3 2:13 "'h' is a File; it can only be passed to a function" << 'EOF'
let c = h;
EOF
    typed3 2:12 "'h' is a File" << 'EOF'
return h + 1;
EOF
    typed3 2:8 "'h' is a File" << 'EOF'
if h == h { }
EOF
    typed3 2:8 "'b' is a buffer" << 'EOF'
if b != b { }
EOF
    typed3 2:22 "'b' is a buffer" << 'EOF'
if len(if p then b else b) == 0 { }
EOF
    typed3 2:5 "'b' is a buffer and cannot be assigned as a whole; assign its elements" << 'EOF'
b = 1;
EOF
    typed3 2:5 "'h' is a parameter and cannot be assigned" << 'EOF'
h = 3;
EOF
    typed3 2:12 "only a parameter can have type File; use Int, Text, Bool or a record here" << 'EOF'
let f: File = h;
EOF
    typed3 2:12 "only a parameter can have type Bytes" << 'EOF'
var c: Bytes = b;
EOF
    typed3 2:12 "'a' is Int; only Bytes and Samples have elements" << 'EOF'
return a[0];
EOF
    typed3 2:12 "'s' is Text; only Bytes and Samples have elements" << 'EOF'
return s[0];
EOF
    typed3 2:5 "'h' is File; only Bytes and Samples have elements" << 'EOF'
h[0] = 1;
EOF
    typed3 2:12 "unknown name 'zz'" << 'EOF'
return zz[0];
EOF
    typed3 2:14 "an index must be Int but is Bool" << 'EOF'
return b[p];
EOF
    typed3 2:7 "an index must be Int but is Text" << 'EOF'
w["x"] = 1;
EOF
    typed3 2:14 "'w' is a buffer" << 'EOF'
return b[w];
EOF
    typed3 2:12 "an element of 'b' is Int, but this value is Bool" << 'EOF'
b[0] = p;
EOF
    typed3 2:12 "'w' is a buffer" << 'EOF'
b[0] = w;
EOF
    typed3 2:15 "expected ']' but found ';'" << 'EOF'
return b[0;
EOF
    typed3 2:14 "expected an expression but found ']'" << 'EOF'
return b[];
EOF
    typed3 2:9 "expected '=' but found ';'" << 'EOF'
b[0];
EOF
    typed3 2:15 "expected ']' but found '..'" << 'EOF'
return b[0..2];
EOF
    typed3 2:16 "expected ';' but found '['" << 'EOF'
return b[0][0];
EOF
    typed3 2:16 "argument 1 of len(buffer) must be a Bytes or Samples parameter but is Text" << 'EOF'
return len(s);
EOF
    typed3 2:16 "argument 1 of len(buffer) must be a Bytes or Samples parameter but is File" << 'EOF'
return len(h);
EOF
    typed3 2:16 "argument 1 of len(buffer) must be a Bytes or Samples parameter but is Int" << 'EOF'
return len(b[0]);
EOF
    typed3 2:20 "argument 1 of read_at(file, bytes, offset, count) must be File but is Int" << 'EOF'
return read_at(3, b, 0, 1);
EOF
    typed3 2:20 "argument 1 of read_at(file, bytes, offset, count) must be File but is Text" << 'EOF'
return read_at("/etc/passwd", b, 0, 1);
EOF
    typed3 2:23 "argument 2 of read_at(file, bytes, offset, count) must be Bytes but is Samples" << 'EOF'
return read_at(h, w, 0, 1);
EOF
    typed3 2:27 "argument 3 of write_at(file, bytes, offset, count) must be Int but is Bool" << 'EOF'
return write_at(h, b, p, 1);
EOF
    typed3 2:30 "argument 4 of write_at(file, bytes, offset, count) must be Int but is File" << 'EOF'
return write_at(h, b, 0, h);
EOF
    typed3 2:17 "argument 1 of sync(file) must be File but is Bytes" << 'EOF'
return sync(b);
EOF
    typed3 2:17 "unknown name 'zz'" << 'EOF'
return sync(zz);
EOF
    typed3 2:16 "too few arguments; the call is len(buffer)" << 'EOF'
return len();
EOF
    typed3 2:19 "too many arguments; the call is len(buffer)" << 'EOF'
return len(b, w);
EOF
    typed3 2:27 "too few arguments; the call is read_at(file, bytes, offset, count)" << 'EOF'
return read_at(h, b, 0);
EOF
    typed3 2:18 "expected ',' or ')' but found 'w'" << 'EOF'
return len(b w);
EOF
    typed3 2:5 "a call is not a statement; use its result, for example: let result = sync(...);" << 'EOF'
sync(h);
EOF
    typed3 2:16 "unknown function 'open'; only len, " << 'EOF'
return open("/etc/passwd");
EOF
    typed3 2:13 "function 'f' cannot call itself; there is no recursion" << 'EOF'
return f(1);
EOF
    typed3 2:12 "unknown name 'len'" << 'EOF'
return len;
EOF
    typed3 2:12 "function 'f' returns Int, but this value is Bool" << 'EOF'
return sync(h) == 0;
EOF

    src retbytes << 'EOF'
fn f(b: Bytes) -> Bytes { return b; }
EOF
    reject retbytes 1:19 "only a parameter can have type Bytes; use Int, Text, Bool or a record here"
    src retfile << 'EOF'
fn f(h: File) -> File { return h; }
EOF
    reject retfile 1:18 "only a parameter can have type File"

    printf 'fn f(b: Bytes) -> Int { return %s0%s; }\n' "$(repeat 99 'b[')" "$(repeat 99 ']')" > "$T/index99.ok"
    accept index99 'fn f(b: Bytes) -> Int'
    printf 'fn f(b: Bytes) -> Int { return %s0%s; }\n' "$(repeat 100 'b[')" "$(repeat 100 ']')" > "$T/index100.ok"
    reject index100 any "nesting is deeper than 100 levels"
    printf 'fn f(h: File, b: Bytes) -> Int { return %s0%s; }\n' "$(repeat 50000 'read_at(h, b, 0, ')" "$(repeat 50000 ')')" > "$T/callhuge.ok"
    reject callhuge any "nesting is deeper than 100 levels"
fi

# ---------------------------------------------------------------- several functions in a file (v0.5)

if [ -z "$V" ]; then
    src calls << 'EOF'
fn half(n: Int) -> Int { return n / 2; }
fn even(n: Int) -> Bool { let half = half(n); return half * 2 == n; }   // a variable can have the name of a function
fn word(n: Int, other: Text) -> Text { if even(n) { return "even"; } return other; }
fn grow(n: Int, by: Int, upto: Int) -> Int { var x = n; for i in 0..upto step by { x = x * 2; } return x; }
fn seven() -> Int { return 7; }
fn cut(n: Int, a: Int, b: Int) -> Int { return clamp(n, a, b); }
fn calls(op: Int, a: Int, b: Int, s: Text, p: Bool) -> Int {
    if op == 0 { return half(a) - half(half(b)) * seven(); }
    if op == 1 { return if word(a, s) == "even" then 1 else if word(a, s) == s then 2 else 3; }
    if op == 2 { return grow(a, b, 4); }
    if op == 3 { if p and grow(a, 1, 1) > 0 { return 1; } return 0; }
    if op == 4 { if p or grow(a, 1, 1) > 0 { return 1; } return 0; }
    if op == 5 { return if p then grow(a, 1, 1) else half(a); }
    if op == 6 { return half(100 / a) + half(9223372036854775807 + b); }   // the first error counts
    if op == 7 { return half(a + b) + half(1 / 0); }
    if op == 8 { return cut(a, b, 10); }
    if op == 9 { let unused = grow(a, 1, 1); return 0; }
    if op == 10 { var t = 0; for i in half(a)..half(b) { t = t + half(i); } return t; }
    if op == 11 { return min(half(a), 3) + cut(clamp(half(b), 0, 255), 1, 300) * -seven(); }
    return -half(a);
}
EOF
    accept calls 'fn calls(op: Int, a: Int, b: Int, s: Text, p: Bool) -> Int'
    # shellcheck disable=SC2086
    build calls -O2 $SAN
    run 0 -9 calls 0 10 8 x true
    run 0 1 calls 1 8 0 x true
    run 0 2 calls 1 7 0 x true
    run 0 48 calls 2 3 1 x true
    run 0 12 calls 2 3 2 x true
    run 3 "" calls 2 3 0 x true
    said "loop step is not positive"
    run 3 "" calls 2 $MAX 1 x true
    said "Int overflow"
    run 0 1 calls 3 1 0 x true
    run 0 0 calls 3 $MAX 0 x false
    run 3 "" calls 3 $MAX 0 x true
    run 0 1 calls 4 $MAX 0 x true
    run 3 "" calls 4 $MAX 0 x false
    run 0 4611686018427387903 calls 5 $MAX 0 x false
    run 3 "" calls 5 $MAX 0 x true
    run 3 "" calls 6 0 1 x true
    said "division by zero"
    run 3 "" calls 6 1 1 x true
    said "Int overflow"
    run 0 4611686018427387953 calls 6 1 0 x true
    run 3 "" calls 7 $MAX 1 x true
    said "Int overflow"
    run 3 "" calls 7 1 1 x true
    said "division by zero"
    run 0 10 calls 8 11 1 x true
    run 3 "" calls 8 11 12 x true
    said "clamp with lo above hi"
    run 3 "" calls 9 $MAX 0 x true
    run 0 9 calls 10 4 14 x true
    run 0 -4 calls 11 100 2 x true
    run 0 -1784 calls 11 2 $MAX x true
    run 0 4611686018427387904 calls 12 $MIN 0 x true

    # The command line is that of the last function, whatever comes before it.
    src lasttext << 'EOF'
fn first(b: Bytes, i: Int) -> Int { return b[i]; }
fn pass(a: Text, b: Text, p: Bool) -> Text { return if p then a else b; }
fn lasttext(a: Text, p: Bool) -> Text { return pass(a, pass("x\ty", "?", not p), p); }
EOF
    accept lasttext 'fn lasttext(a: Text, p: Bool) -> Text'
    build lasttext -O2
    run 0 hello lasttext hello true
    run 0 "x	y" lasttext hello false
    run 2 "" lasttext hello
    said "usage: $T/lasttext <a: Text> <p: Bool>"
    src lastbool << 'EOF'
fn below(n: Int, to: Int) -> Bool { return n < to; }
fn lastbool(n: Int) -> Bool { return not below(n, 3) and below(n, 5) == true; }
EOF
    build lastbool -O2
    run 0 true lastbool 4
    run 0 false lastbool 2

    # A file with one function can still use the name of a built-in one, which a call means as before.
    src lonemin << 'EOF'
fn min(a: Int, b: Int) -> Int { return min(a, b) * 10; }
EOF
    accept lonemin 'fn min(a: Int, b: Int) -> Int'
    build lonemin
    run 0 20 lonemin 3 2

    src trail << 'EOF'
fn tick(log: Bytes, id: Int) -> Int {       // log[0] counts the calls, the ids follow
    log[0] = log[0] + 1;
    log[log[0]] = id;
    return id;
}
fn yes(log: Bytes, id: Int) -> Bool { return tick(log, id) > 0; }
fn weigh(a: Int, b: Int, c: Int, d: Int) -> Int { return a * 1000 + b * 100 + c * 10 + d; }
fn both(a: Bytes, b: Bytes) -> Int { a[1] = 4; let seen = b[1]; b[2] = 2; b[0] = 2; return seen * 10 + a[2]; }
fn trail(op: Int, log: Bytes, d: Int) -> Int {
    if op == 0 { return tick(log, 1) + tick(log, 2) * tick(log, 3); }
    if op == 1 { log[tick(log, 5) - 2] = tick(log, 6); log[0] = 3; return 0; }
    if op == 2 { var n = 0; for i in tick(log, 1)..tick(log, 9) step tick(log, 2) { n = n + i; } return n; }
    if op == 3 { if yes(log, d) or yes(log, 2) { return 1; } return 0; }
    if op == 4 { if yes(log, d) and yes(log, 2) { return 1; } return 0; }
    if op == 5 { return if yes(log, d) then tick(log, 2) else tick(log, 3); }
    if op == 6 { return log[0] * 100 + tick(log, 4) * 10 + log[0]; }
    if op == 7 { let before = log[0]; let id = tick(log, 4); return before * 100 + log[0] * 10 + id; }
    if op == 8 { return tick(log, tick(log, tick(log, 3) + 1) + 1); }
    if op == 9 { return tick(log, 1) + tick(log, 300) + tick(log, 3); }
    if op == 10 { return weigh(tick(log, 1), tick(log, 2), 3 / d, tick(log, 3) / 3); }
    return both(log, log);
}
EOF
    native trail 'fn trail(op: Int, log: Bytes, d: Int) -> Int'

    src tones << 'EOF'
fn level(value: Int, white: Int, lift: Int, keep: Bool) -> Int {
    let v = value * 255 / white + lift;
    return if keep then clamp(v, 0, 255) else v;
}
fn pick(b: Bytes, i: Int) -> Int { return b[i]; }
fn poke(b: Bytes, i: Int, v: Int) -> Int { b[i] = v; return v; }
fn tones(op: Int, s: Bytes, d: Bytes, count: Int, white: Int, lift: Int) -> Int {
    var n = 0;
    if op == 0 {                                            // one call for each channel
        for i in 0..count {
            d[3 * i] = level(s[3 * i], white, lift, true);
            d[3 * i + 1] = level(s[3 * i + 1], white, lift, true);
            d[3 * i + 2] = level(s[3 * i + 2], white, lift, true);
        }
        return count;
    }
    if op == 1 {                                            // the same, nested
        for y in 0..count step 4 {
            for x in y..min(y + 4, count) {
                for c in 0..3 { d[3 * x + c] = level(s[3 * x + c], white, lift, true); n = n + 1; }
            }
        }
        return n;
    }
    if op == 2 { for i in 0..count { d[i] = level(s[i], white, lift, false); } return n; }
    if op == 3 { for i in 0..count { let at = pick(s, i); d[at] = i + 1; n = n + s[i]; } return n; }
    if op == 4 { for i in 0..count { n = n + poke(s, i, min(white, 255)); d[s[i]] = 1; } return n; }
    for i in 0..count { n = n + poke(d, i, pick(s, i)) + d[i]; }
    return n;
}
EOF
    native tones 'fn tones(op: Int, s: Bytes, d: Bytes, count: Int, white: Int, lift: Int) -> Int'
    sed 's/ bool \(ok_f[0-9]*\) = / bool \1 = false \&\& /; s/ok_fn_/ok_twin_/g' "$T/tones.c" > "$T/tonestwin.c"
    loops=$(grep -c ' bool ok_f[0-9]* = ' "$T/tones.c")
    if [ "$loops" -eq 6 ]; then ok; else bad "tones: $loops preflights, want 6"; fi

    src exif << 'EOF'
fn load(file: File, b: Bytes, at: Int, count: Int) -> Bool { return read_at(file, b, at, count) == count; }
fn u16(b: Bytes, at: Int, big: Bool) -> Int {
    return if big then b[at] * 256 + b[at + 1] else b[at] + b[at + 1] * 256;
}
fn u32(b: Bytes, at: Int, big: Bool) -> Int {
    return if big then u16(b, at, big) * 65536 + u16(b, at + 2, big) else u16(b, at, big) + u16(b, at + 2, big) * 65536;
}
fn orientation(file: File, b: Bytes) -> Int {
    if not load(file, b, 0, 8) { return -1; }
    let big = b[0] == 77;
    if u16(b, 2, big) != 42 { return -1; }
    let start = u32(b, 4, big);
    if not load(file, b, start, 2) { return -1; }
    for i in 0..u16(b, 0, big) {
        if not load(file, b, start + 2 + 12 * i, 12) { return -1; }
        if u16(b, 0, big) == 274 { return u16(b, 8, big); }
    }
    return 1;
}
EOF
    native exif 'fn orientation(file: File, b: Bytes) -> Int'

    hosted=0
    for compiler in "$CC" gcc clang; do
        command -v "$compiler" > /dev/null 2>&1 || continue
        for flags in "-O0" "-O2" "-O3" "-O2 -fPIC -fno-inline" "-O1 $ASAN"; do
            # shellcheck disable=SC2086
            if [ "$flags" = "-O1 $ASAN" ] && ! { $compiler $ASAN "$T/san.c" -o "$T/san" && "$T/san"; } 2> /dev/null; then continue; fi
            hosted=$((hosted + 1))
            # shellcheck disable=SC2086
            if $compiler $STRICT $flags -DOK_NO_MAIN tests/calls_host.c "$T/trail.c" "$T/tones.c" "$T/tonestwin.c" "$T/exif.c" \
                -o "$T/calls$hosted" 2> "$T/calls.err"; then
                ok
                run 0 "calls ok" "calls$hosted" "$T/calls$hosted.data"
            else
                bad "calls: $compiler $flags: $(head -5 "$T/calls.err")"
            fi
        done
    done

    # file WHERE TEXT: a file with several functions, on stdin, is rejected
    file() {
        n=$((n + 1))
        cat > "$T/file$n.ok"
        reject "file$n" "$1" "$2"
    }

    file 1:25 "unknown function 'g'; only len, read_at, write_at, sync, add_fits, min, clamp and functions defined earlier in this file can be called" << 'EOF'
fn f() -> Int { return g(); }
fn g() -> Int { return 1; }
EOF
    file 2:31 "function 'g' cannot call itself; there is no recursion" << 'EOF'
fn f() -> Int { return 1; }
fn g(n: Int) -> Int { return g(n); }
EOF
    file 3:4 "function 'f' is already defined at line 1, column 4" << 'EOF'
fn f() -> Int { return 1; }
fn g() -> Int { return 1; }
fn f(n: Int) -> Int { return n; }
EOF
    file 2:4 "'clamp' is a built-in function; in a file with several functions, none can have its name" << 'EOF'
fn f() -> Int { return 1; }
fn clamp(n: Int) -> Int { return n; }
EOF
    file 1:4 "'len' is a built-in function; in a file with several functions, none can have its name" << 'EOF'
fn len() -> Int { return 1; }
fn f() -> Int { return 1; }
EOF
    file 2:26 "too many arguments; the call is f()" << 'EOF'
fn f() -> Int { return 1; }
fn g() -> Int { return f(1); }
EOF
    file 2:27 "too few arguments; the call is f(n: Int, s: Text)" << 'EOF'
fn f(n: Int, s: Text) -> Int { return n; }
fn g() -> Int { return f(1); }
EOF
    # want PARAMETER ARGUMENT GOT: no conversions for any type
    for case in Int:s:Text Int:p:Bool Int:h:File Int:b:Bytes Bool:a:Int Bool:1:Int Text:a:Int Text:true:Bool Bytes:w:Samples \
        Bytes:h:File Bytes:a:Int "Bytes:b[0]:Int" Bytes:s:Text Samples:b:Bytes File:a:Int File:b:Bytes; do
        want=${case%%:*} got=${case##*:} arg=${case#*:}
        file 3:17 "argument 2 of g(x: Int, y: $want) must be $want but is $got" << EOF
fn g(x: Int, y: $want) -> Int { return x; }
fn f(a: Int, s: Text, p: Bool, b: Bytes, w: Samples, h: File) -> Int {
    return g(a, ${arg%:*});
}
EOF
    done
    file 2:28 "'b' is a buffer; use an element of it, its len, or pass it to a function" << 'EOF'
fn g(b: Bytes) -> Int { return b[0]; }
fn f(b: Bytes) -> Int { if b == b { return g(b); } return 0; }
EOF
    file 2:48 "'b' is a buffer" << 'EOF'
fn g(b: Bytes) -> Int { return b[0]; }
fn f(b: Bytes) -> Int { return g(if 1 < 2 then b else b); }
EOF
    file 2:27 "'if' condition must be Bool but is Int" << 'EOF'
fn g() -> Int { return 1; }
fn f() -> Int { return if g() then 1 else 2; }
EOF
    file 2:24 "function 'f' returns Int, but this value is Bool" << 'EOF'
fn g() -> Bool { return true; }
fn f() -> Int { return g(); }
EOF
    file 2:17 "a call is not a statement; use its result, for example: let result = g(...);" << 'EOF'
fn g() -> Int { return 1; }
fn f() -> Int { g(); return 1; }
EOF
    file 2:24 "unknown name 'x'" << 'EOF'
fn g(x: Int) -> Int { let y = x; return y; }
fn f() -> Int { return x; }
EOF
    file 2:24 "unknown name 'g'" << 'EOF'
fn g() -> Int { return 1; }
fn f() -> Int { return g; }
EOF
    file 1:43 "function 'g' can reach its end without a 'return'" << 'EOF'
fn g(p: Bool) -> Int { if p { return 1; } }
fn f() -> Int { return true; }
EOF
    file 2:1 "functions cannot be nested; close the one before with '}' first" << 'EOF'
fn g(p: Bool) -> Int { if p { return 1; } return 2;
fn f() -> Int { return 1; }
EOF
    file 3:1 "expected 'fn', 'record' or end of file but found 'let'" << 'EOF'
fn g() -> Int { return 1; }
fn f() -> Int { return 1; }
let x = 1;
EOF

    # Limits: 256 functions, here each calling the one before; 32 arguments; 100 levels, where a call is one.
    chain() {
        awk -v n="$1" 'BEGIN { print "fn f1(n: Int) -> Int { return n; }"
            for (i = 2; i <= n; i++) printf "fn f%d(n: Int) -> Int { return f%d(n) + 1; }\n", i, i - 1 }'
    }
    chain 256 > "$T/chain256.ok"
    accept chain256 'fn f256(n: Int) -> Int'
    build chain256
    run 0 260 chain256 5
    run 3 "" chain256 9223372036854775553
    chain 257 > "$T/chain257.ok"
    reject chain257 257:1 "more than 256 functions"
    {
        printf 'fn sum(%s) -> Int { return p1 * 100 + p31 * 10 + p32; }\n' "$(params 32)"
        printf 'fn args32(n: Int) -> Int { return sum(%s n); }\n' "$(awk 'BEGIN { for (i = 1; i < 32; i++) printf "%d, ", i }')"
    } > "$T/args32.ok"
    build args32
    run 0 414 args32 4
    printf 'fn g(n: Int) -> Int { return n + 1; }\nfn deep(n: Int) -> Int { return %sn%s; }\n' "$(repeat 99 'g(')" "$(repeat 99 ')')" > "$T/deep99.ok"
    build deep99
    run 0 100 deep99 1
    printf 'fn g(n: Int) -> Int { return n + 1; }\nfn deep(n: Int) -> Int { return %sn%s; }\n' "$(repeat 100 'g(')" "$(repeat 100 ')')" > "$T/deep100.ok"
    reject deep100 any "nesting is deeper than 100 levels"
fi

# ---------------------------------------------------------------- random programs against another implementation

if [ -z "$V" ]; then
    if python3 -c 'import sys; sys.exit(sys.version_info < (3, 7))' 2> /dev/null; then
        if python3 tests/fuzz.py --ok "$OK" --cc "$CC" --dir "$T/fuzz" > "$T/fuzz.out" 2>&1; then
            ok
        else
            bad "fuzz: $(head -5 "$T/fuzz.out")"
        fi
    else
        echo "note: no python3; skipping tests/fuzz.py"
    fi
fi

# ---------------------------------------------------------------- the examples in GUIDE.md

if [ -z "$V" ]; then
    awk -v dir="$T" '
        /^```/ { inside = !inside; if (inside) { count++; file = "" } next }
        inside && file == "" { file = /^fn / || /^\/\/ / ? dir "/guide" count ".ok" : "-" }
        inside && file != "-" { print > file }' GUIDE.md
    checked=0
    for f in "$T"/guide*.ok; do
        checked=$((checked + 1))
        if "$OK" check "$f" > /dev/null 2> "$T/stderr"; then ok; else bad "GUIDE.md: $(cat "$T/stderr")"; fi
    done
    if [ "$checked" -eq 5 ]; then ok; else bad "GUIDE.md: found $checked examples, want 5"; fi
fi

# ---------------------------------------------------------------- v0.1 rules behind check-v1 / emit-v1

if [ -n "$V" ]; then
    src v1then << 'EOF'
fn v1then(then: Int) -> Int { return then + 1; }
EOF
    build v1then
    run 0 3 v1then 2
    typed 2:13 "expected an expression but found 'if'" << 'EOF'
let v = if b then 1 else 2;
EOF
    typed 2:12 "expected an expression but found 'if'" << 'EOF'
return if b then 1 else 2;
EOF
    typed 2:17 "expected an expression but found 'if'" << 'EOF'
return a + (if b then 1 else 2);
EOF
    typed 2:10 "expected '{' but found 'then'" << 'EOF'
if b then { return 1; }
EOF
    typed 2:5 "expected 'let', 'if' or 'return'; there is no assignment" << 'EOF'
var x = 1;
EOF
    typed 2:5 "expected 'let', 'if' or 'return'; there is no assignment" << 'EOF'
for i in 0..3 { }
EOF
    typed 2:13 "unexpected character '['" << 'EOF'
return a[0];
EOF
    typed 2:13 "unexpected character '.'" << 'EOF'
return 1..2;
EOF
    typed 2:15 "function calls are not supported" << 'EOF'
return len(s);
EOF
    src v1bytes << 'EOF'
fn f(b: Bytes) -> Int { return 1; }
EOF
    reject v1bytes 1:9 "expected a type (Int, Text or Bool) but found 'Bytes'"
    # A program valid in both versions gives the same C in both.
    for f in parking calc logic text scope; do
        if "$OK" emit "$T/$f.ok" > "$T/$f.v2.c" && cmp -s "$T/$f.c" "$T/$f.v2.c"; then ok; else bad "$f: emit and emit-v1 differ"; fi
    done
fi

echo "ok$V: $pass passed, $failed failed"
[ "$failed" -eq 0 ]
