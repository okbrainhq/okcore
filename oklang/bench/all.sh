#!/bin/sh
# Score both benchmark rounds, each under its own language rules, and measure
# code size. Usage: sh bench/all.sh   (from any directory)
#   bench/v1: GUIDE-v1, v0.1 rules (ok check-v1 / emit-v1)
#   bench/v2: GUIDE-v2, v0.2 rules (ok check / emit, the compiler default)
# Works on a private copy of ./ok, or a private build of src/ok.c if ./ok is
# missing, so a rebuild during the run cannot mix compilers.
# Exit: 0 all pass, 1 some submission failed, 2 setup problem.

cd "$(dirname "$0")/.." || exit 2
LC_ALL=C
export LC_ALL
tmp=$(mktemp -d bench/.all.XXXXXXXXXX) || exit 2
trap 'rm -rf "$tmp"' 0
trap 'exit 130' INT
trap 'exit 143' TERM

if [ -x ./ok ]; then
    cp ./ok "$tmp/ok" || exit 2
    from='copy of ./ok'
else
    cc -std=c11 -O2 -Wall -Wextra -Wpedantic -o "$tmp/ok" src/ok.c || exit 2
    from='built from src/ok.c'
fi
printf 'compiler: %s, sha256 %s\n' "$from" "$(sha256sum < "$tmp/ok" | cut -d' ' -f1)"
printf 'cc: %s; %s\n' "$(cc --version | head -n 1)" "$(uname -sm)"

# Fingerprint of named files (names and contents), to show nothing changed.
fingerprint() { sha256sum "$@" | sha256sum | cut -c1-16; }
printf 'tasks+cases: %s\n' "$(fingerprint bench/TASKS.md bench/cases/*.txt)"

# Prints "lines chars conditionals literal-whitespace" for one source file.
#   lines: lines with any code (not blank, not only a // comment)
#   chars: source bytes outside comments, without whitespace. Whitespace inside
#          a Text literal is significant, so it counts, and is also reported.
#   conditionals: `then` keywords, one per conditional expression
measure() {
    awk '
    {
        code = ""; quoted = 0; n = length($0)
        for (i = 1; i <= n; i++) {
            c = substr($0, i, 1)
            if (quoted) {
                chars++
                if (c ~ /[ \t]/) literal++
                if (c == "\\") { i++; chars++ }
                else if (c == "\"") quoted = 0
                continue
            }
            if (substr($0, i, 2) == "//") break
            code = code c
            if (c ~ /[ \t\r]/) continue
            chars++
            if (c == "\"") quoted = 1
        }
        if (code ~ /[^ \t\r]/) lines++
        gsub(/[^A-Za-z0-9_]/, " ", code)
        words = split(code, word, " ")
        for (i = 1; i <= words; i++) if (word[i] == "then") conds++
    }
    END { print lines+0, chars+0, conds+0, literal+0 }' "$1"
}

status=0
: > "$tmp/data"
for round in v1 v2; do
    case $round in
        v1) rules=-v1; name='v0.1 rules (check-v1/emit-v1)' ;;
        v2) rules=;    name='v0.2 rules (check/emit)' ;;
    esac
    printf '\n== %s: %s; guide %s, submissions %s\n' "$round" "$name" \
        "$(fingerprint "bench/GUIDE-$round.md")" "$(fingerprint bench/"$round"/*/*.ok)"
    printf '%-9s %6s %5s %5s %6s  %-14s %-18s %s\n' model photos mix disk total \
        'code lines' 'code chars' 'conditionals (photos+mix+disk=total)'
    for dir in bench/"$round"/*/; do
        dir=${dir%/}
        model=${dir##*/}
        TMPDIR=$tmp OK=$tmp/ok OK_RULES=$rules sh bench/score.sh "$dir" > "$tmp/log" 2>&1
        rc=$?
        [ "$rc" -le "$status" ] || status=$rc
        for task in photos mix disk; do
            if [ -r "$dir/$task.ok" ]; then measure "$dir/$task.ok"; else echo 0 0 0 0; fi
        done > "$tmp/sizes"
        # score.sh prints three "passed X/Y" lines, in the same task order.
        sed -n 's/^  passed \([0-9]*\)\/\([0-9]*\).*/\1 \2/p' "$tmp/log" |
            paste -d' ' - "$tmp/sizes" |
            awk -v round="$round" -v model="$model" -v data="$tmp/data" '
            {
                score[NR] = $1 "/" $2; p += $1; t += $2
                l = l s $3; c = c s $4; k = k s $5; s = "+"
                lines += $3; chars += $4; conds += $5; literal += $6
            }
            END {
                printf "%-9s %6s %5s %5s %6s  %-14s %-18s %s\n", model, score[1], score[2], score[3],
                    p "/" t, l "=" lines, c "=" chars, k "=" conds
                if (literal) printf "  note: %d whitespace characters inside Text literals are counted\n", literal
                print round, model, p, t, lines, chars, conds, literal+0 >> data
            }'
        if [ "$rc" -ne 0 ]; then
            printf '  score.sh exit %s; full log:\n' "$rc"
            sed 's/^/  | /' "$tmp/log"
        fi
    done
done

printf '\n== v1 -> v2 (one sample per model per round)\n'
awk '
function change(a, b) { return a ? sprintf("%+.0f%%", 100 * (b - a) / a) : "n/a" }
function row(m) {
    printf "%-9s %9s %9s  %4d -> %-4d %5s  %5d -> %-5d %5s  %d\n", m,
        p["v1", m] "/" t["v1", m], p["v2", m] "/" t["v2", m],
        l["v1", m], l["v2", m], change(l["v1", m], l["v2", m]),
        c["v1", m], c["v2", m], change(c["v1", m], c["v2", m]), k["v2", m]
}
{
    if (!($2 in seen)) { seen[$2] = 1; order[++n] = $2 }
    p[$1, $2] = $3; t[$1, $2] = $4; l[$1, $2] = $5; c[$1, $2] = $6; k[$1, $2] = $7
    p[$1, "ALL"] += $3; t[$1, "ALL"] += $4; l[$1, "ALL"] += $5; c[$1, "ALL"] += $6; k[$1, "ALL"] += $7
    literal += $8
    if ($7) users[$1]++
}
END {
    printf "%-9s %9s %9s  %18s  %20s  %s\n", "model", "v1 pass", "v2 pass", "code lines", "code chars", "v2 conditionals"
    for (i = 1; i <= n; i++) row(order[i])
    row("ALL")
    printf "models using conditional expressions: v1 %d, v2 %d\n", users["v1"], users["v2"]
    printf "whitespace characters inside Text literals: %d\n", literal
}' "$tmp/data"
exit "$status"
