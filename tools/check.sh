#!/bin/sh
# OkCore test selection. Each suite runs only when the content fingerprint of
# its inputs (files + toolchain/environment) differs from its last passing run.
#   sh tools/check.sh plan  [suite...]  read-only: what would run, and why
#   sh tools/check.sh check [suite...]  run changed suites, record passes
#   sh tools/check.sh test  [suite...]  run suites unconditionally, record passes
# Normally called by `make check-plan|check|test`. Env: MAKE NODE CURL STRICT
# OK_BUILD_CONFIG (set by the Makefile). State lives in build/check/; check and
# test hold the lock build/check.lock (a second concurrent run fails, rc 2).
set -u
cd "$(dirname "$0")/.." || exit 2
ALL="unit web http sdk selftest"
STATE=build/check
MAKE=${MAKE:-make} NODE=${NODE:-node} CURL=${CURL:-curl}
export NODE CURL   # tests/test_hello.sh uses the same curl that is fingerprinted
CONFIG=${OK_BUILD_CONFIG:-unknown (not run via make)}

mode=${1:-plan}; [ $# -gt 0 ] && shift
case $mode in plan|check|test) ;; *) echo "usage: $0 plan|check|test [suite...]" >&2; exit 2;; esac
suites=${*:-$ALL}
for s in $suites; do
  case " $ALL " in *" $s "*) ;; *) echo "unknown suite: $s (have: $ALL)" >&2; exit 2;; esac
done

if command -v sha256sum >/dev/null 2>&1; then HASH=sha256sum
elif command -v shasum >/dev/null 2>&1; then HASH="shasum -a 256"
elif command -v sha256 >/dev/null 2>&1; then HASH="sha256 -r"
else echo "check: need sha256sum, shasum or sha256" >&2; exit 2; fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/okcheck.XXXXXX") || exit 2
LOCK=$STATE.lock locked=0
trap 'rm -rf "$tmp"; if [ $locked = 1 ]; then rm -rf "$LOCK"; fi' EXIT
trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM

if [ "$mode" != plan ]; then
  # One check/test at a time per tree: pass files, stamps and build/sdk are shared.
  mkdir -p "$STATE" || exit 2
  for try in 1 2; do
    if mkdir "$LOCK" 2>/dev/null; then locked=1; echo $$ > "$LOCK/pid"; break; fi
    pid=$(cat "$LOCK/pid" 2>/dev/null)
    if [ $try = 1 ] && [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then
      echo "check: removing stale lock of dead pid $pid" >&2; rm -rf "$LOCK"; continue
    fi
    echo "check: another check/test is running (pid ${pid:-?}); remove $LOCK if not" >&2; exit 2
  done
  # make -i/-n/-t would let suites pass on stale or unbuilt binaries.
  if printf '.PHONY: p\np:\n\t@false\n' | $MAKE -s -f - p >/dev/null 2>&1; then
    echo "check: refusing to run: \$MAKE ignores errors or does not build (-i/-n/-t in MAKEFLAGS?)" >&2; exit 2
  fi
fi

# --- fingerprint every source file (git not needed; untracked files count) ---
find . \( -name .git -o -path ./build -o -path ./oklang \) -prune -o -type f -exec $HASH {} + > "$tmp/raw" ||
  { echo "check: cannot fingerprint the tree" >&2; exit 2; }

# web/ files embedded in build/hello (the Makefile's ASSET_FILES) also affect
# http; other web/ files (live.js, live.css, ...) only ship in the SDK. Read-only
# query; if it fails every web/ file is treated as embedded (conservative).
embedded=$(printf 'include Makefile\n.PHONY: ok-print-assets\nok-print-assets:\n\t@echo $(ASSET_FILES)\n' |
  MAKEFLAGS= MFLAGS= $MAKE --no-print-directory -s -f - ok-print-assets 2>/dev/null) || embedded=""
[ -n "$embedded" ] || embedded="*"

# Map each file to the suites it affects. Unknown files affect every suite.
awk -v all="$ALL" -v emb=" $embedded " '{
  h = $1; p = $0; sub(/^[^ ]+ [ *]?/, "", p); sub(/^\.\//, "", p)
  if (p ~ /^docs\// || p ~ /^[^\/]*\.md$/ || p ~ /^\.git(ignore|attributes)$/ ||
      p ~ /^\.(idea|vscode)\// ||
      p ~ /(^|\/)(\.DS_Store|[^\/]*~|\.[^\/]*\.sw[a-p]|#[^\/]*#|\.#[^\/]*)$/) next
  if (p == "Makefile" || p == "tools/check.sh")        s = all
  else if (p ~ /^(src|include)\//)                     s = "unit http sdk"
  else if (p ~ /^tests\/[^\/]*\.[ch]$/)                s = "unit"
  else if (p ~ /^web\//)                               s = (emb == " * " || index(emb, " " p " ")) ? "web http sdk" : "web sdk"
  else if (p ~ /^examples\/hello\/[^\/]*\.[ch]$/)      s = "http sdk"
  else if (p ~ /^examples\/hello\//)                   s = "web http sdk"
  else if (p ~ /^examples\//)                          s = "sdk"
  else if (p ~ /^tests\/([^\/]*\.m?js|web\/.*)$/)      s = "web"
  else if (p == "tests/test_hello.sh")                 s = "http sdk"
  else if (p == "tests/test_check.sh")                 s = "selftest"
  else if (p == "tools/embed.c")                       s = "http sdk"
  else if (p == "tools/ok-compare.mjs")                s = "web sdk"
  else if (p == "tools/sdk.sh")                        s = "sdk selftest"
  else if (p == "LICENSE")                             s = "sdk"
  else                                                 s = all
  n = split(s, a, " "); for (i = 1; i <= n; i++) print a[i] "\t" p "\t" h
}' "$tmp/raw" > "$tmp/files"

first() { "$@" 2>/dev/null | sed -n 1p; }
OS=$(uname -srm 2>/dev/null || echo unknown)
NODE_V=$(first "$NODE" --version) NODE_P=$(command -v "$NODE" 2>/dev/null)
CURL_V=$(first "$CURL" --version) CURL_P=$(command -v "$CURL" 2>/dev/null)

manifest() { # suite -> sorted "path<TAB>hash" lines incl. env:* pseudo-files
  awk -F'\t' -v s="$1" '$1 == s { print $2 "\t" $3 }' "$tmp/files"
  printf 'env:os\t%s\n' "$OS"
  case $1 in web) printf 'env:node\t%s %s\n' "$NODE_P" "$NODE_V" ;;
             *)   printf 'env:build\t%s\n' "$CONFIG" ;; esac
  case $1 in http|sdk) printf 'env:curl\t%s %s\n' "$CURL_P" "$CURL_V" ;; esac
}

missing() { # suite -> reason it cannot run here, or nothing
  case $1 in
    unit) set -- tests/test_*.c; [ -f "$1" ] || echo "no tests/test_*.c" ;;
    web) if [ ! -f tests/test_web.mjs ]; then echo "missing tests/test_web.mjs"
         elif [ ! -f tests/test_compare.mjs ]; then echo "missing tests/test_compare.mjs"
         elif [ ! -f tests/test_live.mjs ]; then echo "missing tests/test_live.mjs"
         elif [ -z "$NODE_V" ]; then echo "node not found ($NODE)"; fi ;;
    http|sdk) if [ ! -f tests/test_hello.sh ]; then echo "missing tests/test_hello.sh"
         elif [ -z "$CURL_V" ]; then echo "curl not found ($CURL)"; fi ;;
    selftest) [ -f tests/test_check.sh ] || echo "missing tests/test_check.sh" ;;
  esac
}

why() { # old new -> short description of the difference
  awk -F'\t' 'NR == FNR { old[$1] = $2; next }
    function add(k, n) { if (n <= 4) return " " k; if (n == 5) return " ..."; return "" }
    { seen[$1] = 1
      if (!($1 in old)) a = a add($1, ++na)
      else if (old[$1] != $2) c = c add($1, ++nc) }
    END { for (k in old) if (!(k in seen)) d = d add(k, ++nd)
      r = ""; if (nc) r = r "changed(" nc "):" c "; "
      if (na) r = r "added(" na "):" a "; "; if (nd) r = r "removed(" nd "):" d "; "
      sub(/; $/, "", r); print r }' "$1" "$2"
}

# --- plan ---------------------------------------------------------------------
torun=""
for s in $suites; do
  manifest "$s" | LC_ALL=C sort > "$tmp/$s.cur" && [ -s "$tmp/$s.cur" ] ||
    { echo "check: cannot write manifest for $s" >&2; exit 2; }
  if [ "$mode" = test ]; then act=RUN reason="full run requested"
  elif [ ! -f "$STATE/$s.pass" ]; then act=RUN reason="no recorded pass"
  elif cmp -s "$STATE/$s.pass" "$tmp/$s.cur"; then act=SKIP reason="unchanged since last pass"
  else act=RUN reason=$(why "$STATE/$s.pass" "$tmp/$s.cur"); fi
  if [ $act = RUN ]; then
    torun="$torun $s"; m=$(missing "$s")
    [ -n "$m" ] && reason="$reason [incomplete here: $m]"
  fi
  printf 'ok-plan: %-8s %-4s %s\n' "$s" "$act" "$reason"
done
[ "$mode" = plan ] && exit 0

# --- run ----------------------------------------------------------------------
run_suite() {
  case $1 in
    unit) bins=""
          for c in tests/test_*.c; do bins="$bins build/$(basename "$c" .c)"; done
          $MAKE --no-print-directory $bins || return 1
          for b in $bins; do echo "-- $b"; "$b" || return 1; done ;;
    web)  "$NODE" tests/test_web.mjs && "$NODE" --test tests/test_compare.mjs &&
          "$NODE" --test tests/test_live.mjs ;;
    http) $MAKE --no-print-directory build/hello && sh tests/test_hello.sh build/hello ;;
    sdk)  $MAKE --no-print-directory sdk || return 1
          for r in "$(pwd -P)" "$(pwd)"; do
            if grep -rlF "$r" build/sdk; then echo "sdk: files above embed absolute path $r"; return 1; fi
          done
          d="$tmp/copy/sdk"   # outside the repo: proves the SDK is self-contained
          $MAKE --no-print-directory -C build/sdk fetch DEST="$d" || return 1
          # Every public header and web file (jobs.h, live.js, live.css, ...) must
          # arrive byte-identical in the fetched copy.
          for f in include/ok/*.h web/* src/ok_web.c src/ok_http_head.h; do
            [ -f "$f" ] || continue
            cmp -s "$f" "$d/$f" || { echo "sdk: fetched copy lacks or differs: $f"; return 1; }
          done
          $MAKE --no-print-directory -C "$d" &&
          sh tests/test_hello.sh "$d/build/hello" &&
          $MAKE --no-print-directory -C "$d" verify || return 1
          # The embeddable HTTP subset, vendored from the fetched SDK, compiles on its own.
          v="$tmp/vendor"
          $MAKE --no-print-directory -C "$d" vendor-http DEST="$v" &&
          sh "$d/bin/ok-sdk" vendor-check "$v" &&
          cmp -s include/ok/http.h "$v/include/ok/http.h" && cmp -s src/ok_web.c "$v/src/ok_web.c" &&
          cmp -s src/ok_http_head.h "$v/src/ok_http_head.h" &&
          ${CC:-cc} -std=c11 -Wall -Wextra -Wpedantic -Werror -I"$v/include" -c "$v/src/ok_web.c" -o "$tmp/ok_web.o" ||
            { echo "sdk: vendor-http copy failed"; return 1; }
          rm -rf "$v" "$tmp/ok_web.o"
          rm -rf "$tmp/copy" ;;
    selftest) sh tests/test_check.sh ;;
  esac
}

rc=0 passed="" failed="" incomplete="" skipped=""
for s in $suites; do
  case " $torun " in *" $s "*) ;; *) skipped="$skipped $s"; echo "ok-check: $s SKIP"; continue;; esac
  pf=$STATE/$s.pass
  rm -f "$pf" && [ ! -e "$pf" ] ||  # never leave a stale pass behind a run
    { failed="$failed $s"; rc=1; echo "ok-check: $s FAIL (cannot clear $pf)"; continue; }
  m=$(missing "$s")
  if [ -n "$m" ]; then incomplete="$incomplete $s"; echo "ok-check: $s INCOMPLETE ($m)"; continue; fi
  echo "== $s"
  if ! (run_suite "$s"); then
    failed="$failed $s"; rc=1; echo "ok-check: $s FAIL"
  elif cp "$tmp/$s.cur" "$pf.$$" && mv -f "$pf.$$" "$pf" && cmp -s "$tmp/$s.cur" "$pf"; then
    passed="$passed $s"; echo "ok-check: $s PASS"
  else
    rm -f "$pf.$$"; failed="$failed $s"; rc=1; echo "ok-check: $s FAIL (passed but could not record $pf)"
  fi
done
result=PASS; [ $rc = 0 ] || result=FAIL
if [ -n "$incomplete" ]; then
  if [ "${STRICT:-1}" = 0 ]; then
    [ $rc = 0 ] && result=INCOMPLETE
    echo "warning: STRICT=0: INCOMPLETE suites were not run and not recorded:$incomplete" >&2
  else
    rc=1 result=FAIL
    echo "error: INCOMPLETE suites were not run:$incomplete (STRICT=0 to accept)" >&2
  fi
fi
echo "ok-summary: $result passed:${passed:- -} failed:${failed:- -} incomplete:${incomplete:- -} skipped:${skipped:- -}"
exit $rc
