#!/bin/sh
# Run from the oklang directory. Fixture rows are pipe-delimited literal arguments.
# Optional environment: OK=path of the compiler (default ./ok);
# OK_RULES=-v1 scores with `check-v1`/`emit-v1` (language v0.1 rules).

if [ "$#" -ne 1 ]; then
    printf 'Usage: sh bench/score.sh bench/v1/<model> (from oklang)\n' >&2
    exit 2
fi
case $1 in
    /*) model=$1 ;;
    *) model=./$1 ;;
esac
if [ ! -d "$model" ] || [ ! -d bench/cases ]; then
    printf 'score: run from oklang with an existing submission folder: %s\n' "$model" >&2
    exit 2
fi

ok=${OK:-./ok}
rules=${OK_RULES:-}

scratch=${TMPDIR:-/tmp}
case $scratch in
    /*) ;;
    *) scratch=./$scratch ;;
esac
work=$(mktemp -d "$scratch/oklang-score.XXXXXXXXXX") || exit 2
trap 'rm -rf "$work"' 0
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
ulimit -c 0

# sed's list format makes whitespace and otherwise invisible output visible.
show_output() {
    if [ -s "$2" ]; then
        printf '    %s:\n' "$1"
        LC_ALL=C sed -n 'l' "$2"
    fi
}

run_cases() {
    passed=0
    while IFS='|' read -r id expected a b c d e f g; do
        case $id in ''|\#*) continue ;; esac
        case $task in
            photos) set -- "$a" "$b" "$c" "$d" ;;
            mix)    set -- "$a" "$b" "$c" "$d" "$e" ;;
            disk)   set -- "$a" "$b" "$c" "$d" "$e" "$f" "$g" ;;
        esac
        printf '%s\n' "$expected" > "$work/expected"
        if "$work/program" "$@" </dev/null > "$work/out" 2> "$work/err"; then
            run_rc=0
        else
            run_rc=$?
        fi
        if [ "$run_rc" -eq 0 ] && cmp -s "$work/expected" "$work/out"; then
            passed=$((passed + 1))
        else
            printf '  FAIL %s; args:' "$id"
            printf ' <%s>' "$@"
            printf '\n    expected exit 0 and stdout line <%s>; got exit %s\n' "$expected" "$run_rc"
            if [ -s "$work/out" ]; then
                show_output stdout "$work/out"
                printf '    stdout bytes (hex; a final newline is 0a):\n'
                od -An -v -tx1 "$work/out"
            else
                printf '    stdout: (empty)\n'
            fi
            show_output stderr "$work/err"
        fi
    done < "$cases"
}

result=0
for entry in "$model"/* "$model"/.[!.]* "$model"/..?*; do
    [ -e "$entry" ] || [ -L "$entry" ] || continue
    case ${entry##*/} in
        photos.ok|mix.ok|disk.ok) ;;
        *.ok)
            printf 'score: unexpected .ok entry: %s\n' "$entry" >&2
            result=1
            ;;
    esac
done

for task in photos mix disk; do
    submission=$model/$task.ok
    cases=bench/cases/$task.txt
    # The exact signature TASKS.md requires, as `ok check` prints it.
    case $task in
        photos) signature='fn admit(free: Int, size: Int, inbox: Int, reserve: Int) -> Text' ;;
        mix)    signature='fn frames(length: Int, hasFrom: Bool, start: Int, hasTo: Bool, end: Int) -> Int' ;;
        disk)   signature='fn patch(op: Text, usable: Bool, n: Int, len: Int, current: Int, avail: Int, reserve: Int) -> Text' ;;
    esac
    printf '%s.ok\n' "$task"
    if [ ! -r "$cases" ] || ! total=$(awk '!/^(#|$)/ { count++ } END { print count+0 }' "$cases") || [ "$total" -eq 0 ]; then
        printf '  check SKIP; compile SKIP; cases unavailable: %s\n' "$cases" >&2
        result=2
        continue
    fi
    if [ ! -f "$submission" ] || [ ! -r "$submission" ]; then
        printf '  check FAIL (missing or unreadable: %s)\n  compile SKIP\n  passed 0/%s (not run)\n' "$submission" "$total"
    elif "$ok" "check$rules" "$submission" > "$work/out" 2> "$work/err"; then
        printf '  check PASS\n'
        printf '%s\n' "$signature" > "$work/expected"
        if ! cmp -s "$work/expected" "$work/out"; then
            printf '  signature FAIL; expected <%s>\n' "$signature"
            show_output got "$work/out"
            printf '  compile SKIP\n  passed 0/%s (not run)\n' "$total"
            [ "$result" -ne 0 ] || result=1
            continue
        fi
        printf '  signature PASS\n'
        if "$ok" "emit$rules" "$submission" > "$work/program.c" 2> "$work/err"; then
            if cc -std=c11 "$work/program.c" -o "$work/program" > "$work/out" 2> "$work/err"; then
                printf '  compile PASS (emit + cc)\n'
                run_cases
                printf '  passed %s/%s\n' "$passed" "$total"
                [ "$passed" -eq "$total" ] && continue
            else
                printf '  compile FAIL (cc exit %s)\n' "$?"
                show_output stdout "$work/out"
                show_output stderr "$work/err"
                printf '  passed 0/%s (not run)\n' "$total"
            fi
        else
            printf '  compile FAIL (emit exit %s; cc not run)\n' "$?"
            show_output stderr "$work/err"
            printf '  passed 0/%s (not run)\n' "$total"
        fi
    else
        printf '  check FAIL (exit %s)\n' "$?"
        show_output stdout "$work/out"
        show_output stderr "$work/err"
        printf '  compile SKIP\n  passed 0/%s (not run)\n' "$total"
    fi
    [ "$result" -ne 0 ] || result=1
done
exit "$result"
