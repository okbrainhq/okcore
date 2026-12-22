#!/bin/sh
# Score every submission folder below DIR: sh systems/score.sh DIR [perf]   (from oklang)
# One row per subfolder with cases passed per task, or the reason a task did not run.
# Full logs go to a new build/systems-score.* folder. Same environment as run.sh.
# Exit: 0 all pass, 1 some submission failed, 2 setup problem.
if [ $# -lt 1 ] || [ $# -gt 2 ] || { [ $# -eq 2 ] && [ "$2" != perf ]; } || [ ! -d "$1" ] || [ ! -f systems/run.sh ]; then
    echo 'usage: sh systems/score.sh DIR [perf]   (from oklang)' >&2
    exit 2
fi
mkdir -p build && logs=$(mktemp -d build/systems-score.XXXXXXXXXX) || exit 2
trap 'exit 130' INT
trap 'exit 143' TERM
OK=${OK:-./ok}
cp "$OK" "$logs/ok" || exit 2     # the same compiler for every row
OK=$logs/ok
export OK
status=0 n=0
printf '%-16s %-16s %-16s %-16s\n' submission audio image disk
for dir in "$1"/*/; do
    [ -d "$dir" ] || continue
    dir=${dir%/} name=${dir##*/} n=$((n + 1))
    sh systems/run.sh "$dir" ${2:+"$2"} > "$logs/$name.log" 2>&1
    rc=$?
    [ "$rc" -le "$status" ] || status=$rc
    awk -v name="$name" '
        /^== / { task = $2 }
        /^  passed / { n[task] = $2 }
        /^RESULT / { r[$2] = $3 }
        function cell(t) { return !(t in r) ? "not-run" : r[t] == "pass" || r[t] == "fail" ? n[t] : r[t] }
        END { printf "%-16s %-16s %-16s %-16s\n", name, cell("audio"), cell("image"), cell("disk") }' "$logs/$name.log"
done
[ "$n" -gt 0 ] || { echo "no subfolders in $1" >&2; exit 2; }
echo "logs: $logs"
exit "$status"
