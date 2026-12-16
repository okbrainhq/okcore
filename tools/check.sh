#!/bin/sh
# OkCore test selection. Each suite runs only when the content fingerprint of
# its inputs (files + toolchain/environment) differs from its last passing run.
#   sh tools/check.sh plan  [suite...]  read-only: what would run, and why
#   sh tools/check.sh check [suite...]  run changed suites, record passes
#   sh tools/check.sh test  [suite...]  run suites unconditionally, record passes
# Normally called by `make check-plan|check|test`. Env: MAKE NODE CURL STRICT
# OK_BUILD_CONFIG (set by the Makefile). State lives in build/check/.
set -u
cd "$(dirname "$0")/.." || exit 2
ALL="unit web http sdk selftest"
STATE=build/check
MAKE=${MAKE:-make} NODE=${NODE:-node} CURL=${CURL:-curl}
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
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM

# --- fingerprint every source file (git not needed; untracked files count) ---
find . \( -name .git -o -path ./build \) -prune -o -type f -exec $HASH {} + > "$tmp/raw" ||
  { echo "check: cannot fingerprint the tree" >&2; exit 2; }

# Map each file to the suites it affects. Unknown files affect every suite.
awk -v all="$ALL" '{
  h = $1; p = $0; sub(/^[^ ]+ [ *]?/, "", p); sub(/^\.\//, "", p)
  if (p ~ /^docs\// || p ~ /^[^\/]*\.md$/ || p ~ /^\.git(ignore|attributes)$/ ||
      p ~ /(^|\/)(\.DS_Store|[^\/]*~|\.[^\/]*\.swp)$/) next
  if (p == "Makefile" || p == "tools/check.sh")        s = all
  else if (p ~ /^(src|include)\//)                     s = "unit http sdk"
  else if (p ~ /^tests\/[^\/]*\.[ch]$/)                s = "unit"
  else if (p ~ /^web\//)                               s = "web http sdk"
  else if (p ~ /^examples\/hello\/[^\/]*\.[ch]$/)      s = "http sdk"
  else if (p ~ /^examples\/hello\//)                   s = "web http sdk"
  else if (p ~ /^examples\//)                          s = "sdk"
  else if (p ~ /^tests\/([^\/]*\.m?js|web\/.*)$/)      s = "web"
  else if (p == "tests/test_hello.sh")                 s = "http sdk"
  else if (p == "tests/test_check.sh")                 s = "selftest"
  else if (p == "tools/embed.c")                       s = "http sdk"
  else if (p == "tools/sdk.sh")                        s = "sdk selftest"
  else if (p == "LICENSE")                             s = "sdk"
  else                                                 s = all
  n = split(s, a, " "); for (i = 1; i <= n; i++) print a[i] "\t" p "\t" h
}' "$tmp/raw" > "$tmp/files"

first() { "$@" 2>/dev/null | sed -n 1p; }
OS=$(uname -srm 2>/dev/null || echo unknown)
NODE_V=$(first "$NODE" --version)
CURL_V=$(first "$CURL" --version)

manifest() { # suite -> sorted "path<TAB>hash" lines incl. env:* pseudo-files
  awk -F'\t' -v s="$1" '$1 == s { print $2 "\t" $3 }' "$tmp/files"
  printf 'env:os\t%s\n' "$OS"
  case $1 in web) printf 'env:node\t%s\n' "$NODE_V" ;;
             *)   printf 'env:build\t%s\n' "$CONFIG" ;; esac
  case $1 in http|sdk) printf 'env:curl\t%s\n' "$CURL_V" ;; esac
}

missing() { # suite -> reason it cannot run here, or nothing
  case $1 in
    unit) set -- tests/test_*.c; [ -f "$1" ] || echo "no tests/test_*.c" ;;
    web) if [ ! -f tests/test_web.mjs ]; then echo "missing tests/test_web.mjs"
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
  manifest "$s" | LC_ALL=C sort > "$tmp/$s.cur"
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
    web)  "$NODE" tests/test_web.mjs ;;
    http) $MAKE --no-print-directory build/hello && sh tests/test_hello.sh build/hello ;;
    sdk)  $MAKE --no-print-directory sdk || return 1
          for r in "$(pwd -P)" "$(pwd)"; do
            if grep -rlF "$r" build/sdk; then echo "sdk: files above embed absolute path $r"; return 1; fi
          done
          d="$tmp/copy/sdk"   # outside the repo: proves the SDK is self-contained
          sh build/sdk/bin/ok-sdk fetch build/sdk "$d" &&
          (cd "$d" && $MAKE --no-print-directory) &&
          sh tests/test_hello.sh "$d/build/hello" &&
          sh "$d/bin/ok-sdk" verify "$d" || return 1
          rm -rf "$tmp/copy" ;;
    selftest) sh tests/test_check.sh ;;
  esac
}

mkdir -p "$STATE" || exit 2
rc=0 passed="" failed="" incomplete="" skipped=""
for s in $suites; do
  case " $torun " in *" $s "*) ;; *) skipped="$skipped $s"; echo "ok-check: $s SKIP"; continue;; esac
  rm -f "$STATE/$s.pass"            # never leave a stale pass behind a run
  m=$(missing "$s")
  if [ -n "$m" ]; then incomplete="$incomplete $s"; echo "ok-check: $s INCOMPLETE ($m)"; continue; fi
  echo "== $s"
  if (run_suite "$s"); then
    cp "$tmp/$s.cur" "$STATE/$s.pass.tmp" && mv -f "$STATE/$s.pass.tmp" "$STATE/$s.pass"
    passed="$passed $s"; echo "ok-check: $s PASS"
  else
    failed="$failed $s"; rc=1; echo "ok-check: $s FAIL"
  fi
done
echo "ok-summary: passed:${passed:- -} failed:${failed:- -} incomplete:${incomplete:- -} skipped:${skipped:- -}"
if [ -n "$incomplete" ]; then
  echo "warning: INCOMPLETE suites were not run and not recorded (STRICT=1 makes this an error)" >&2
  [ "${STRICT:-0}" = 1 ] && rc=1
fi
exit $rc
