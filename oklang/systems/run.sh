#!/bin/sh
# Check, emit, link and test systems submissions, each task on its own.
#   sh systems/run.sh systems/base          correctness
#   sh systems/run.sh systems/base perf     correctness, then paired timings
# Run from the oklang directory. Only audio.ok, image.ok and disk.ok are read
# from the submission; any other file there is ignored and never run.
# Environment: OK=compiler (./ok)  REF=C references (systems/ref)  CC=cc
#   SEED=1  ROUNDS=12 (perf, at least 9)  CPU=number (perf)  KEEP=1 (keep build files)
# Exit: 0 all tasks pass, 1 some task failed, 2 setup problem.
LC_ALL=C
export LC_ALL
usage() { echo 'usage: sh systems/run.sh DIR [perf]   (from oklang)' >&2; exit 2; }
setup() { printf 'setup: %s\n' "$*" >&2; exit 2; }
[ $# -eq 1 ] || { [ $# -eq 2 ] && [ "$2" = perf ]; } || usage
[ -f systems/runner.c ] && [ -d "$1" ] || usage
case $1 in /*) sub=$1 ;; *) sub=./$1 ;; esac
mode=${2:-test} ok=${OK:-./ok} ref=${REF:-systems/ref} cc=${CC:-cc} seed=${SEED:-1} rounds=${ROUNDS:-12}
case $seed$rounds in *[!0-9]*) setup 'SEED and ROUNDS must be numbers' ;; esac
[ -x "$ok" ] || setup "no compiler at $ok"

mkdir -p build || exit 2
work=$(mktemp -d build/systems.XXXXXXXXXX) || exit 2
work=$PWD/$work
trap '[ -n "${KEEP:-}" ] && echo "kept $work" || rm -rf "$work"' 0
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir "$work/files" && cp "$ok" "$work/ok" || exit 2   # a rebuild meanwhile cannot mix compilers

# Limits for the compiler and cc: CPU s, wall s, memory KiB, file size (512-byte blocks in dash, KiB in bash).
capped() { ( ulimit -c 0; ulimit -t 60; ulimit -v 4194304; ulimit -f 131072; exec timeout -k 5 60 "$@" ) </dev/null; }
flags='-std=c11 -O3 -DOK_NO_MAIN'      # identical for C and emitted code; separate files, no LTO
compile() { capped "$cc" $flags "$@"; }
hash() { sha256sum < "$1" | cut -c1-16; }

capped "$cc" -std=c11 -O2 -Wall -Wextra -c systems/runner.c -o "$work/runner.o" || setup 'cannot build runner.c'
printf 'compiler %s sha256 %s; %s; flags %s; seed %s\n' "$ok" "$(hash "$work/ok")" "$("$cc" --version | head -n 1)" "$flags" "$seed"
[ "$ref" = systems/ref ] || printf 'NOTE: C references come from REF=%s\n' "$ref"

raw=
if [ "$mode" = perf ]; then
    # Prefer a core that is not CPU 0 and has the highest maximum frequency.
    cpu=${CPU:-$(for c in $(taskset -cp $$ | sed 's/.*: //; s/,/ /g'); do seq $(echo "$c" | sed 's/-/ /'); done |
        while read -r c; do
            echo "$(cat "/sys/devices/system/cpu/cpu$c/cpufreq/cpuinfo_max_freq" 2>/dev/null || echo 0) $((c > 0)) $c"
        done | sort -k1,1nr -k2,2nr -k3,3n | awk 'NR == 1 { print $3 }')}
    out=$(mktemp -d "build/systems-perf-$(date -u +%Y%m%dT%H%M%SZ).XXXX") || exit 2
    raw=$out/raw.tsv
    {
        echo '# oklang-systems-raw 1'
        printf '# date %s\n# submission %s\n# ok sha256 %s\n# runner sha256 %s\n' "$(date -u +%FT%TZ)" "$1" "$(hash "$work/ok")" "$(hash systems/runner.c)"
        printf '# cc %s\n# flags %s\n' "$("$cc" --version | head -n 1)" "$flags"
        printf '# host %s; %s\n' "$(uname -srm)" "$(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | head -n 1)"
        printf '# cpu %s max %s kHz governor %s\n' "$cpu" "$(cat "/sys/devices/system/cpu/cpu$cpu/cpufreq/cpuinfo_max_freq" 2>/dev/null)" \
            "$(cat "/sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_governor" 2>/dev/null)"
        printf '# load before %s\n' "$(cat /proc/loadavg)"
        printf '# scratch filesystem %s\n' "$(findmnt -no SOURCE,FSTYPE,OPTIONS -T "$work")"
    } > "$raw"
fi

failed=0
for task in audio image disk; do
    case $task in
        audio) fn=mix;    sig='fn mix(a: Samples, b: Samples, dst: Samples) -> Int' ;;
        image) fn=shrink; sig='fn shrink(src: Bytes, dst: Bytes, width: Int, height: Int) -> Int' ;;
        disk)  fn=copy;   sig='fn copy(input: File, output: File, scratch: Bytes, start: Int, count: Int) -> Int' ;;
    esac
    w=$work/$task
    result() { printf 'RESULT %s %s\n' "$task" "$1"; [ "$1" = pass ] || failed=1; }
    printf '== %s\n' "$task"

    # The reference must pass the same cases, or nothing can be compared with it.
    { [ -f "$ref/$task.c" ] && cp "$ref/$task.c" "$w.ref.c" &&
      compile -c "$w.ref.c" -o "$w.c.o" && compile "-Dc_fn_$fn=c2_fn_$fn" -c "$w.ref.c" -o "$w.c2.o" &&
      capped "$cc" "$work/runner.o" "$w.c.o" -o "$w.ref"; } || { [ -f "$ref/$task.c" ] || echo "  no $ref/$task.c"; result setup-reference; continue; }
    if ! timeout -k 5 300 env -i "$w.ref" test "$task" c "$work/files" "$seed" > "$w.log" 2>&1; then
        sed 's/^/  reference:/' "$w.log"
        rm -f "$work"/files/*
        result setup-reference; continue
    fi

    if [ -h "$sub/$task.ok" ] || [ ! -f "$sub/$task.ok" ]; then
        echo "  no regular file $1/$task.ok"; result missing; continue
    fi
    head -c 1048577 "$sub/$task.ok" > "$w.ok"
    if ! capped "$work/ok" check "$w.ok" > "$w.sig" 2> "$w.err"; then
        sed "s|^$w.ok|  $task.ok|" "$w.err" | head -n 5; result check-failed; continue
    fi
    if [ "$(cat "$w.sig")" != "$sig" ]; then
        printf '  signature: %s\n  expected:  %s\n' "$(head -c 400 "$w.sig")" "$sig"; result wrong-signature; continue
    fi
    # Nothing is linked unless the emitted C has the agreed ABI, defines only its
    # own function and calls only positional I/O, sync and plain memory helpers.
    if ! { capped "$work/ok" emit "$w.ok" > "$w.c" &&
           compile -Werror -DOK_PROTOS -include systems/runner.c -fsyntax-only "$w.c" &&
           compile -c "$w.c" -o "$w.ok.o"; } 2> "$w.err"; then
        sed 's/^/  /' "$w.err" | head -n 12; result emit-failed; continue
    fi
    extra=$({ nm -g --defined-only "$w.ok.o" | awk -v f="ok_fn_$fn" '$3 != f { print "defines " $3 }'
              nm -u "$w.ok.o" | awk -v t=$task '
                  t == "disk" && $2 ~ /^(pread|pread64|pwrite|pwrite64|fsync|fdatasync|__errno_location)$/ { next }
                  $2 !~ /^(mem(cpy|move|set|cmp)|strcmp|__stack_chk_fail|_GLOBAL_OFFSET_TABLE_)$/ { print "uses " $2 }'; })
    if [ -n "$extra" ]; then
        printf '  emitted C is not self-contained: %s\n' "$(echo "$extra" | tr '\n' ' ')"; result emit-failed; continue
    fi
    capped "$cc" "$work/runner.o" "$w.ok.o" -o "$w.run" || { result emit-failed; continue; }
    timeout -k 5 300 env -i "$w.run" test "$task" ok "$work/files" "$seed" > "$w.log" 2>&1
    rc=$?
    cat "$w.log"
    rm -f "$work"/files/*
    case $rc in
        0) ;;
        1) result fail; continue ;;
        *) echo "  runner exit $rc"; result setup-runner; continue ;;
    esac

    if [ -n "$raw" ]; then
        sync_ref=$(nm -u "$w.c.o" | grep -o 'f[a-z]*sync') sync_ok=$(nm -u "$w.ok.o" | grep -o 'f[a-z]*sync')
        [ "$sync_ref" = "$sync_ok" ] || echo "  WARNING: C calls $sync_ref but OkLang calls $sync_ok; real-sync times are not comparable"
        cp "$w.ok" "$out/$task.ok"; cp "$w.c" "$out/$task.emitted.c"; cp "$w.ref.c" "$out/$task.ref.c"
        printf '# %s sha256: ok %s emitted %s reference %s\n' "$task" "$(hash "$w.ok")" "$(hash "$w.c")" "$(hash "$w.ref.c")" >> "$raw"
        capped "$cc" "$work/runner.o" "$w.c.o" "$w.ok.o" "$w.c2.o" -o "$w.perf" &&
        timeout -k 5 600 env -i "$w.perf" perf "$task" "$work/files" "$raw" "$rounds" "$cpu"
        rc=$?
        rm -f "$work"/files/*
        [ $rc -eq 0 ] || { result perf-failed; continue; }
    fi
    result pass
done
if [ -n "$raw" ]; then
    printf '# load after %s\n' "$(cat /proc/loadavg)" >> "$raw"
    sed -n 's/^# \(host\|cpu\|load\|scratch\)/\1/p' "$raw"
    printf 'raw series: %s\n' "$raw"
fi
exit "$failed"
