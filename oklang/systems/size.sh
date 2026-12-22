#!/bin/sh
# Reproducible code-size and v4 feature-adoption summary for oklang/systems/.
# Pure static source analysis: does not compile, run, or score correctness/perf.
# Usage: sh systems/size.sh   (from any directory)
# Needs standard POSIX sh, awk, and sha256sum.

cd "$(dirname "$0")/.." || exit 2
LC_ALL=C
export LC_ALL

fingerprint() { sha256sum "$@" | sha256sum | cut -c1-16; }

# Verify expected inputs exist.
for f in systems/TASKS.md systems/v3.md systems/v4.md \
         systems/base/audio.ok systems/base/image.ok systems/base/disk.ok \
         systems/ref/audio.c systems/ref/image.c systems/ref/disk.c; do
    if [ ! -r "$f" ]; then
        printf 'missing required file: %s\n' "$f" >&2
        exit 2
    fi
done

printf '== Input fingerprints (sha256, first 16 hex chars)\n'
printf 'TASKS.md:         %s\n' "$(fingerprint systems/TASKS.md)"
printf 'v3.md / v3/*.ok:  %s / %s\n' "$(fingerprint systems/v3.md)" "$(fingerprint systems/v3/*/*.ok)"
printf 'v4.md / v4/*.ok:  %s / %s\n' "$(fingerprint systems/v4.md)" "$(fingerprint systems/v4/*/*.ok)"
printf 'base/*.ok:        %s\n' "$(fingerprint systems/base/audio.ok systems/base/image.ok systems/base/disk.ok)"
if [ -r systems/current/audio.ok ] && [ -r systems/current/image.ok ] && [ -r systems/current/disk.ok ]; then
    printf 'current/*.ok:     %s\n' "$(fingerprint systems/current/audio.ok systems/current/image.ok systems/current/disk.ok)"
fi
printf 'ref/*.c:          %s\n' "$(fingerprint systems/ref/audio.c systems/ref/image.c systems/ref/disk.c)"

# Single awk pass over all files; outputs structured tables to stdout.
# Comment & whitespace rules:
#   - .ok files: strip // to end of line; count non-whitespace bytes outside
#     comments (whitespace inside "..." literals counts and is tracked).
#   - .c files:  strip // line comments and /* ... */ block comments; count
#     non-whitespace bytes outside comments (whitespace inside "..." or '...'
#     literals counts and is tracked).
#   - code lines: lines with >= 1 non-whitespace byte outside comments.
# Feature detection (for .ok files, outside comments and string literals):
#   - clamp, add_fits, min: identifier immediately followed by optional space + '('
#   - step: `for ... .. ... step ... {` loop header (does not match a variable named `step`)
models=$(for d in systems/v3/*/; do [ -d "$d" ] || continue; d=${d%/}; printf '%s ' "${d##*/}"; done)
has_current=0
if [ -r systems/current/audio.ok ] && [ -r systems/current/image.ok ] && [ -r systems/current/disk.ok ]; then
    has_current=1
fi
for m in $models; do
    for r in v3 v4; do
        for t in audio image disk; do
            if [ ! -r "systems/$r/$m/$t.ok" ]; then
                printf 'missing submission file: systems/%s/%s/%s.ok\n' "$r" "$m" "$t" >&2
                exit 2
            fi
        done
    done
done

awk -v models_str="$models" -v has_current="$has_current" '
function strip_file(path, is_c,    line, n, i, c, c2, in_blk, in_q, qch, code, has_code, chars, lines, lit_ws, all_code) {
    in_blk = 0
    chars = 0; lines = 0; lit_ws = 0; all_code = ""
    while ((getline line < path) > 0) {
        n = length(line)
        code = ""; has_code = 0; in_q = 0; qch = ""
        for (i = 1; i <= n; i++) {
            c = substr(line, i, 1)
            c2 = (i < n) ? substr(line, i, 2) : ""
            if (in_blk) {
                if (c2 == "*/") { in_blk = 0; i++ }
                continue
            }
            if (in_q) {
                chars++
                has_code = 1
                if (c ~ /[ \t]/) lit_ws++
                if (c == "\\" && i < n) { i++; chars++ }
                else if (c == qch) { in_q = 0; qch = "" }
                continue
            }
            if (c2 == "//") break
            if (is_c && c2 == "/*") { in_blk = 1; i++; continue }
            if (c == "\"" || (is_c && c == "\x27")) {
                in_q = 1; qch = c
                chars++; has_code = 1
                code = code " "
                continue
            }
            code = code c
            if (c ~ /[ \t\r]/) continue
            chars++; has_code = 1
        }
        if (has_code) lines++
        all_code = all_code " " code
    }
    close(path)
    out_lines = lines
    out_chars = chars
    out_litws = lit_ws
    out_code = all_code
}

function count_calls(s, name,    rest, cnt, pat) {
    cnt = 0; rest = s
    pat = "(^|[^A-Za-z0-9_])" name "[ \t\r\n]*\\("
    while (match(rest, pat)) {
        cnt++
        rest = substr(rest, RSTART + RLENGTH)
    }
    return cnt
}

function count_step_loops(s,    rest, hdr, after, cnt, p, d) {
    cnt = 0; rest = s
    while (match(rest, /(^|[^A-Za-z0-9_])for([^A-Za-z0-9_]|$)/)) {
        rest = substr(rest, RSTART + RLENGTH)
        p = index(rest, "{")
        if (p == 0) break
        hdr = substr(rest, 1, p - 1)
        d = index(hdr, "..")
        if (d > 0) {
            after = substr(hdr, d + 2)
            if (after ~ /[^ \t\r\n].*[^A-Za-z0-9_]step([ \t\r\n]+[^ \t\r\n]|\()/) cnt++
        }
        rest = substr(rest, p + 1)
    }
    return cnt
}

function count_word(s, w,    rest, cnt, pat) {
    cnt = 0; rest = s
    pat = "(^|[^A-Za-z0-9_])" w "([^A-Za-z0-9_]|$)"
    while (match(rest, pat)) {
        cnt++
        rest = substr(rest, RSTART + RLENGTH - 1)
    }
    return cnt
}

function pct(a, b) {
    if (a == 0) return "n/a"
    return sprintf("%+.1f%%", 100.0 * (b - a) / a)
}

BEGIN {
    ntasks = split("audio image disk", tasks, " ")
    nmodels = split(models_str, models, " ")
    has_current = (has_current == 1)

    for (ri = 1; ri <= 2; ri++) {
        r = (ri == 1) ? "v3" : "v4"
        for (mi = 1; mi <= nmodels; mi++) {
            m = models[mi]
            for (ti = 1; ti <= ntasks; ti++) {
                t = tasks[ti]
                p = "systems/" r "/" m "/" t ".ok"
                strip_file(p, 0)
                L[r, m, t] = out_lines
                C[r, m, t] = out_chars
                W[r, m, t] = out_litws
                F_clamp[r, m, t] = count_calls(out_code, "clamp")
                F_add[r, m, t]   = count_calls(out_code, "add_fits")
                F_min[r, m, t]   = count_calls(out_code, "min")
                F_step[r, m, t]  = count_step_loops(out_code)
                F_then[r, m, t]  = count_word(out_code, "then")
                F_var[r, m, t]   = count_word(out_code, "var")

                # Aggregates
                ML[r, m] += out_lines; MC[r, m] += out_chars
                TL[r, t] += out_lines; TC[r, t] += out_chars
                AL[r]    += out_lines; AC[r]    += out_chars
                lit_ok   += out_litws

                M_clamp[r, m] += F_clamp[r, m, t]
                M_add[r, m]   += F_add[r, m, t]
                M_min[r, m]   += F_min[r, m, t]
                M_step[r, m]  += F_step[r, m, t]
                M_then[r, m]  += F_then[r, m, t]
                M_var[r, m]   += F_var[r, m, t]

                T_clamp[r, t] += F_clamp[r, m, t]
                T_add[r, t]   += F_add[r, m, t]
                T_min[r, t]   += F_min[r, m, t]
                T_step[r, t]  += F_step[r, m, t]
                T_then[r, t]  += F_then[r, m, t]
                T_var[r, t]   += F_var[r, m, t]

                if (F_clamp[r, m, t] > 0) TU_clamp[r, t]++
                if (F_add[r, m, t]   > 0) TU_add[r, t]++
                if (F_min[r, m, t]   > 0) TU_min[r, t]++
                if (F_step[r, m, t]  > 0) TU_step[r, t]++
            }
            if (M_clamp[r, m] > 0) MU_clamp[r]++
            if (M_add[r, m]   > 0) MU_add[r]++
            if (M_min[r, m]   > 0) MU_min[r]++
            if (M_step[r, m]  > 0) MU_step[r]++
            if (M_clamp[r, m] + M_add[r, m] + M_min[r, m] + M_step[r, m] > 0) MU_any[r]++
        }
    }

    printf "\n== By model and task: code chars (audio+image+disk=total) and code lines\n"
    printf "%-9s  %-22s %-22s  %-13s %-13s\n", "model", "v3 chars", "v4 chars", "v3 lines", "v4 lines"
    for (mi = 1; mi <= nmodels; mi++) {
        m = models[mi]
        printf "%-9s  %-22s %-22s  %-13s %-13s\n", m, \
            sprintf("%d+%d+%d=%d", C["v3",m,"audio"], C["v3",m,"image"], C["v3",m,"disk"], MC["v3",m]), \
            sprintf("%d+%d+%d=%d", C["v4",m,"audio"], C["v4",m,"image"], C["v4",m,"disk"], MC["v4",m]), \
            sprintf("%d+%d+%d=%d", L["v3",m,"audio"], L["v3",m,"image"], L["v3",m,"disk"], ML["v3",m]), \
            sprintf("%d+%d+%d=%d", L["v4",m,"audio"], L["v4",m,"image"], L["v4",m,"disk"], ML["v4",m])
    }

    printf "\n== v3 -> v4 by model (totals across audio + image + disk)\n"
    printf "%-9s  %-19s  %-15s  %5s %8s %3s %4s  %s\n", \
        "model", "code chars (delta)", "code lines", "clamp", "add_fits", "min", "step", "v4-total (v3->v4 then)"
    for (mi = 1; mi <= nmodels; mi++) {
        m = models[mi]
        v4sum = M_clamp["v4",m] + M_add["v4",m] + M_min["v4",m] + M_step["v4",m]
        printf "%-9s  %4d -> %-4d %6s  %3d -> %-3d %6s  %5d %8d %3d %4d  %d (%d->%d)\n", \
            m, MC["v3",m], MC["v4",m], pct(MC["v3",m], MC["v4",m]), \
            ML["v3",m], ML["v4",m], pct(ML["v3",m], ML["v4",m]), \
            M_clamp["v4",m], M_add["v4",m], M_min["v4",m], M_step["v4",m], \
            v4sum, M_then["v3",m], M_then["v4",m]
    }
    tot_clamp = T_clamp["v4","audio"] + T_clamp["v4","image"] + T_clamp["v4","disk"]
    tot_add   = T_add["v4","audio"]   + T_add["v4","image"]   + T_add["v4","disk"]
    tot_min   = T_min["v4","audio"]   + T_min["v4","image"]   + T_min["v4","disk"]
    tot_step  = T_step["v4","audio"]  + T_step["v4","image"]  + T_step["v4","disk"]
    tot_v4    = tot_clamp + tot_add + tot_min + tot_step
    tot_then3 = T_then["v3","audio"] + T_then["v3","image"] + T_then["v3","disk"]
    tot_then4 = T_then["v4","audio"] + T_then["v4","image"] + T_then["v4","disk"]
    printf "%-9s  %4d -> %-4d %6s  %3d -> %-3d %6s  %5d %8d %3d %4d  %d (%d->%d)\n", \
        "ALL", AC["v3"], AC["v4"], pct(AC["v3"], AC["v4"]), \
        AL["v3"], AL["v4"], pct(AL["v3"], AL["v4"]), \
        tot_clamp, tot_add, tot_min, tot_step, tot_v4, tot_then3, tot_then4

    printf "\n== v3 -> v4 by task (sum across all %d models)\n", nmodels
    printf "%-9s  %-21s  %-15s  %10s %10s %10s %10s\n", \
        "task", "code chars (delta)", "code lines", "clamp", "add_fits", "min", "step"
    for (ti = 1; ti <= ntasks; ti++) {
        t = tasks[ti]
        printf "%-9s  %5d -> %-5d %6s  %3d -> %-3d %6s  %4d (%d/%d) %4d (%d/%d) %4d (%d/%d) %4d (%d/%d)\n", \
            t, TC["v3",t], TC["v4",t], pct(TC["v3",t], TC["v4",t]), \
            TL["v3",t], TL["v4",t], pct(TL["v3",t], TL["v4",t]), \
            T_clamp["v4",t], TU_clamp["v4",t]+0, nmodels, \
            T_add["v4",t],   TU_add["v4",t]+0,   nmodels, \
            T_min["v4",t],   TU_min["v4",t]+0,   nmodels, \
            T_step["v4",t],  TU_step["v4",t]+0,  nmodels
    }
    printf "%-9s  %5d -> %-5d %6s  %3d -> %-3d %6s  %4d (%d/%d) %4d (%d/%d) %4d (%d/%d) %4d (%d/%d)\n", \
        "ALL", AC["v3"], AC["v4"], pct(AC["v3"], AC["v4"]), \
        AL["v3"], AL["v4"], pct(AL["v3"], AL["v4"]), \
        tot_clamp, MU_clamp["v4"]+0, nmodels, \
        tot_add,   MU_add["v4"]+0,   nmodels, \
        tot_min,   MU_min["v4"]+0,   nmodels, \
        tot_step,  MU_step["v4"]+0,  nmodels
    printf "v3 v4-feature uses: clamp=%d add_fits=%d min=%d step-loops=%d (models using any: v3 %d/%d, v4 %d/%d)\n", \
        T_clamp["v3","audio"]+T_clamp["v3","image"]+T_clamp["v3","disk"], \
        T_add["v3","audio"]+T_add["v3","image"]+T_add["v3","disk"], \
        T_min["v3","audio"]+T_min["v3","image"]+T_min["v3","disk"], \
        T_step["v3","audio"]+T_step["v3","image"]+T_step["v3","disk"], \
        MU_any["v3"]+0, nmodels, MU_any["v4"]+0, nmodels
    printf "v3 -> v4 conditional expressions (then): %d -> %d; mutable vars (var): %d -> %d; literal whitespace chars (.ok): %d\n", \
        tot_then3, tot_then4, \
        T_var["v3","audio"]+T_var["v3","image"]+T_var["v3","disk"], \
        T_var["v4","audio"]+T_var["v4","image"]+T_var["v4","disk"], \
        lit_ok

    printf "\n== Descriptive size comparison: base .ok vs ref C (not a correctness/perf score)\n"
    for (ti = 1; ti <= ntasks; ti++) {
        t = tasks[ti]
        strip_file("systems/base/" t ".ok", 0)
        BC[t] = out_chars; BL[t] = out_lines; B_lit += out_litws
        BC_all += out_chars; BL_all += out_lines
        if (has_current) {
            strip_file("systems/current/" t ".ok", 0)
            UC[t] = out_chars; UL[t] = out_lines; U_lit += out_litws
            UC_all += out_chars; UL_all += out_lines
        }
        strip_file("systems/ref/" t ".c", 1)
        RC[t] = out_chars; RL[t] = out_lines; R_lit += out_litws
        RC_all += out_chars; RL_all += out_lines
    }
    if (has_current) {
        printf "%-9s  %-14s %-14s %-14s  %-10s %-10s\n", \
            "task", "base .ok", "current .ok", "ref C", "base/ref", "curr/ref"
        for (ti = 1; ti <= ntasks; ti++) {
            t = tasks[ti]
            printf "%-9s  %4d ch %2d ln  %4d ch %2d ln  %4d ch %2d ln  %5.2fx ch  %5.2fx ch\n", \
                t, BC[t], BL[t], UC[t], UL[t], RC[t], RL[t], BC[t] / RC[t], UC[t] / RC[t]
        }
        printf "%-9s  %4d ch %2d ln  %4d ch %2d ln  %4d ch %2d ln  %5.2fx ch  %5.2fx ch\n", \
            "ALL", BC_all, BL_all, UC_all, UL_all, RC_all, RL_all, BC_all / RC_all, UC_all / RC_all
    } else {
        printf "%-9s  %-14s %-14s  %-10s\n", "task", "base .ok", "ref C", "base/ref"
        for (ti = 1; ti <= ntasks; ti++) {
            t = tasks[ti]
            printf "%-9s  %4d ch %2d ln  %4d ch %2d ln  %5.2fx ch\n", \
                t, BC[t], BL[t], RC[t], RL[t], BC[t] / RC[t]
        }
        printf "%-9s  %4d ch %2d ln  %4d ch %2d ln  %5.2fx ch\n", \
            "ALL", BC_all, BL_all, RC_all, RL_all, BC_all / RC_all
    }
    printf "literal whitespace chars: base=%d current=%d ref=%d\n", B_lit+0, U_lit+0, R_lit+0
}
'
