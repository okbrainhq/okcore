#!/bin/sh
# Self-test for the build/check/SDK tooling (Makefile, tools/check.sh,
# tools/sdk.sh). Copies them into a disposable stub project outside the repo
# (no git, fake node/curl) and proves selective runs, caching and the SDK.
# Usage: sh tests/test_check.sh   (KEEP=1 keeps the fixture for debugging)
set -u
repo=$(cd "$(dirname "$0")/.." && pwd)
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES SUITES STRICT NODE CURL OK_BUILD_CONFIG
M=${MAKE:-make}
work=$(mktemp -d "${TMPDIR:-/tmp}/okselftest.XXXXXX") || exit 2
[ "${KEEP:-0}" = 1 ] && echo "fixture: $work" || trap 'rm -rf "$work"' EXIT
trap 'exit 130' INT TERM
P=$work/proj LOG=$work/run.log OUT=$work/out
export OKFX_LOG=$LOG NODE=$work/bin/node CURL=$work/bin/curl
npass=0 nfail=0

# --- stub project -------------------------------------------------------------
mkdir -p "$P/tools" "$P/src" "$P/include/ok" "$P/tests" "$P/web" "$P/examples/hello" "$work/bin"
cp "$repo/Makefile" "$P/" && cp "$repo/tools/check.sh" "$repo/tools/sdk.sh" "$P/tools/" || exit 2
echo "stub license" > "$P/LICENSE"
printf '#!/bin/sh\n[ "$1" = --version ] && { echo v0-fake; exit 0; }\necho web >> "$OKFX_LOG"\n' > "$work/bin/node"
printf '#!/bin/sh\necho "curl 0-fake"\n' > "$work/bin/curl"
chmod +x "$work/bin/node" "$work/bin/curl"
cat > "$P/include/ok/ok.h" <<'EOF'
#ifndef OK_OK_H
#define OK_OK_H
const char *ok_version(void);
#endif
EOF
printf '#define OK_PRIV_VERSION "0.1.0"\n' > "$P/src/priv.h"
printf '#include "ok/ok.h"\n#include "priv.h"\nconst char *ok_version(void) { return OK_PRIV_VERSION; }\n' > "$P/src/core.c"
cat > "$P/tools/embed.c" <<'EOF'
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
  int i, c;
  printf("#define OK_ASSET_COUNT %d\nstatic const char *const ok_asset_names[] = {\n", argc - 1);
  for (i = 1; i < argc; i++) {
    char *eq = strchr(argv[i], '=');
    unsigned long sum = 0;
    FILE *f = eq ? fopen(eq + 1, "rb") : NULL;
    if (!f) return 1;
    while ((c = getc(f)) != EOF) sum = sum * 31 + (unsigned long)c;
    fclose(f);
    printf("  \"%.*s\", /* %lu */\n", (int)(eq - argv[i]), argv[i], sum);
  }
  printf("};\n");
  return 0;
}
EOF
cat > "$P/examples/hello/main.c" <<'EOF'
#include <stdio.h>
#include "ok/ok.h"
#include "assets.h"
int main(void) {
  printf("http://127.0.0.1:8080/ %s %d %s\n", ok_version(), OK_ASSET_COUNT, ok_asset_names[0]);
  return 0;
}
EOF
for f in examples/hello/index.html examples/hello/app.js examples/hello/app.css web/ok.css web/ok.js; do
  echo "/* $f */" > "$P/$f"
done
echo "// web test (run by fake node)" > "$P/tests/test_web.mjs"
cat > "$P/tests/test_hello.sh" <<'EOF'
#!/bin/sh
out=$("$1") || exit 1
case $out in http://127.0.0.1:*) ;; *) echo "unexpected: $out"; exit 1;; esac
case $1 in build/hello) echo http;; *) echo sdk;; esac >> "$OKFX_LOG"
EOF
printf '#!/bin/sh\necho selftest >> "$OKFX_LOG"\n' > "$P/tests/test_check.sh"
host_test() { # expected version -> tests/test_host.c (passes only for "0.1.0")
  cat > "$P/tests/test_host.c" <<EOF
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ok/ok.h"
int main(void) {
  const char *log = getenv("OKFX_LOG");
  FILE *f;
  if (strcmp(ok_version(), "$1") != 0) return 1;
  if (log && (f = fopen(log, "a")) != NULL) { fputs("unit\n", f); fclose(f); }
  return 0;
}
EOF
}
host_test 0.1.0

# --- helpers --------------------------------------------------------------------
ok()   { npass=$((npass + 1)); echo "ok   - $*"; }
bad()  { nfail=$((nfail + 1)); echo "FAIL - $*"; sed 's/^/     | /' "$OUT" | tail -n 25; }
tick() { sleep 1; }   # keep make's mtime ordering valid on 1s-resolution filesystems
mk()   { : > "$LOG"; (cd "$P" && env ${MKENV:-} $M --no-print-directory "$@") > "$OUT" 2>&1; rc=$?; }
ran()  { sort -u "$LOG" | tr '\n' ' ' | sed 's/ $//'; }
status() { awk -v s="$2" -v k="$1" '$1 == k && $2 == s { print $3 }' "$OUT"; }
plan_is() { # "RUN suites..." / "SKIP suites..." expectations for the last plan
  want=$1; shift
  for s in "$@"; do [ "$(status ok-plan: "$s")" = "$want" ] || return 1; done
}
expect() { # description, expected rc, expected ran set
  case $2 in fail) [ "$rc" != 0 ];; *) [ "$rc" = "$2" ];; esac && rc_ok=1 || rc_ok=0
  if [ $rc_ok = 1 ] && [ "$(ran)" = "$3" ]; then ok "$1 (ran: ${3:-none})"
  else echo "     rc=$rc ran=[$(ran)] want rc=$2 ran=[$3]"; bad "$1"; fi
}
newer() { [ -n "$(find "$P/$1" -newer "$work/ref" 2>/dev/null)" ]; }
mark() { touch "$work/ref"; tick; }
check_plan() { # description, RUN suites, SKIP suites
  mk check-plan
  if [ $rc = 0 ] && plan_is RUN $2 && plan_is SKIP $3; then ok "$1"; else bad "$1"; fi
}
ALL="unit web http sdk selftest"

# --- scenarios -----------------------------------------------------------------
echo "fixture (not a git repo): $P"
mk -j4
[ $rc = 0 ] && [ -f "$P/build/libokcore.a" ] && [ -x "$P/build/ok-embed" ] && [ -x "$P/build/hello" ] &&
  ok "make -j4 builds libokcore.a, ok-embed, hello" || bad "default build"
mark; mk
[ $rc = 0 ] && ! newer build/libokcore.a && ! newer build/hello && ok "second make rebuilds nothing" || bad "no-op make"

mk -j4 check;  expect "first check runs every suite" 0 "http sdk selftest unit web"
mk check;      expect "unchanged tree: check skips everything" 0 ""
mark; find "$P" | sort > "$work/before"; mk check-plan; find "$P" | sort > "$work/after"
[ $rc = 0 ] && plan_is SKIP $ALL && [ -z "$(find "$P" -newer "$work/ref")" ] && cmp -s "$work/before" "$work/after" &&
  ok "check-plan is read-only and reports all SKIP" || bad "check-plan read-only"

touch "$P/src/core.c" "$P/web/ok.css"
check_plan "mtime-only touch is not a change (content fingerprints)" "" "$ALL"
mk; [ $rc = 0 ] || bad "rebuild after touch"

mark; echo "/* edit */" >> "$P/web/ok.css"
check_plan "web edit plans web+http+sdk" "web http sdk" "unit selftest"
grep -q 'changed(1): web/ok.css' "$OUT" && ok "plan names the changed file" || bad "plan reason"
mk check; expect "web edit: runs web+http+sdk, not unit" 0 "http sdk web"
newer build/assets.h && newer build/hello && ! newer build/libokcore.a &&
  ok "web edit regenerated assets.h + hello, left libokcore.a" || bad "web edit rebuild set"

tick; echo "/* edit */" >> "$P/examples/hello/main.c"
mk check; expect "example main.c edit: only integration suites" 0 "http sdk"

mark; echo "/* edit */" >> "$P/src/priv.h"
mk check; expect "private header edit: unit+http+sdk" 0 "http sdk unit"
newer build/obj/src/core.o && ok "depfile rebuilt core.o after priv.h edit" || bad "depfile"

tick; printf '#include "ok/ok.h"\nint ok_extra(void) { return 42; }\n' > "$P/src/extra.c"
check_plan "added source plans unit+http+sdk" "unit http sdk" "web selftest"
grep -q 'added(1): src/extra.c' "$OUT" && ok "plan reports addition" || bad "addition reason"
mk check; expect "added source runs C suites" 0 "http sdk unit"
ar t "$P/build/libokcore.a" | grep -q extra.o && ok "libokcore.a gained extra.o" || bad "lib addition"
rm "$P/src/extra.c"
check_plan "deleted source plans C suites" "unit http sdk" "web selftest"
grep -q 'removed(1): src/extra.c' "$OUT" && ok "plan reports deletion" || bad "deletion reason"
mk check; expect "deleted source runs C suites" 0 "http sdk unit"
ar t "$P/build/libokcore.a" | grep -q extra.o && bad "lib still has extra.o" || ok "libokcore.a dropped extra.o"

mkdir -p "$P/misc" && echo note > "$P/misc/notes.txt"
check_plan "unknown untracked file conservatively plans all suites" "$ALL" ""
rm -r "$P/misc"
mkdir -p "$P/docs" && echo doc > "$P/docs/x.md" && echo readme > "$P/README.md"
check_plan "docs/README only: nothing to run" "" "$ALL"

tick; host_test broken
mk check; expect "failing unit test fails check" fail ""
[ "$(status ok-check: unit)" = FAIL ] && ok "unit reported FAIL" || bad "unit FAIL status"
tick; host_test 0.1.0
check_plan "after a failure, reverting does not resurrect a stale pass" "unit" "web http sdk selftest"
mk check; expect "fixed test passes" 0 "unit"
mk check; expect "then cached" 0 ""

mark; mk check CFLAGS=-O1; expect "CFLAGS change reruns C suites, not web" 0 "http sdk selftest unit"
newer build/obj/src/core.o && newer build/ok-embed && ok "flag change rebuilt objects and ok-embed" || bad "flag invalidation"
check_plan "back to default flags plans C suites again" "unit http sdk selftest" "web"
mk check; expect "default flags rerun" 0 "http sdk selftest unit"

tick; echo "/* edit */" >> "$P/web/ok.js"
MKENV="NODE=$work/none/node"; mk check; MKENV=; expect "node missing: web INCOMPLETE, rc 0" 0 "http sdk"
[ "$(status ok-check: web)" = INCOMPLETE ] && ok "web reported INCOMPLETE" || bad "INCOMPLETE status"
MKENV="NODE=$work/none/node STRICT=1"; mk check; MKENV=; expect "STRICT=1 makes INCOMPLETE fail" fail ""
mk check; expect "node back: web runs (no false cache)" 0 "web"
mv "$P/tests/test_web.mjs" "$work/"
mk check; [ "$(status ok-check: web)" = INCOMPLETE ] && grep -q 'missing tests/test_web.mjs' "$OUT" &&
  ok "missing web test file is INCOMPLETE, not PASS" || bad "missing test file"
mv "$work/test_web.mjs" "$P/tests/"
mk check; expect "restored test file runs web" 0 "web"

cp "$P/tools/check.sh" "$work/check.sh.orig"; echo "# edit" >> "$P/tools/check.sh"
check_plan "tool script edit plans every suite" "$ALL" ""
cp "$work/check.sh.orig" "$P/tools/check.sh"
check_plan "reverted tool edit matches last pass again" "" "$ALL"
mark; echo "/* edit */" >> "$P/tools/embed.c"
mk check; expect "embed tool edit runs http+sdk" 0 "http sdk"
newer build/ok-embed && newer build/hello && ok "embed edit rebuilt ok-embed and hello" || bad "embed rebuild"

mk test; expect "make test runs everything unconditionally" 0 "http sdk selftest unit web"
mk run; [ $rc = 0 ] && grep -q 'http://127.0.0.1:8080/' "$OUT" && ok "make run starts hello" || bad "make run"

# --- SDK -----------------------------------------------------------------------
mk sdk; S=$P/build/sdk
has_all() { for f in "$@"; do [ -f "$S/$f" ] || { echo "     missing $f"; return 1; }; done; }
[ $rc = 0 ] && [ "$(cat "$S/VERSION")" = 0.1.0 ] && has_all include/ok/ok.h lib/libokcore.a bin/ok-embed bin/ok-sdk \
  web/ok.css web/ok.js examples/hello/main.c examples/hello/index.html LICENSE SHA256SUMS Makefile README.md &&
  ok "make sdk stages the 0.1.0 layout" || bad "sdk layout"
grep -rlF "$P" "$S" >/dev/null && bad "SDK embeds the absolute build path" || ok "SDK has no absolute build paths"
C=$work/consumer/okcore-sdk
sh "$S/bin/ok-sdk" fetch "$S" "$C" > "$OUT" 2>&1 && ok "offline fetch copies + verifies" || bad "fetch"
mv "$P" "$work/moved"   # the original tree is gone: SDK must stand alone
(cd "$C" && $M --no-print-directory && build/hello) > "$OUT" 2>&1 && grep -q 'http://127.0.0.1' "$OUT" &&
  ok "copied SDK builds and runs hello with only SDK files" || bad "standalone SDK build"
(cd "$C" && $M --no-print-directory verify) > "$OUT" 2>&1 && ok "SDK verify passes with consumer build/ present" || bad "verify"
mv "$work/moved" "$P"
echo "x" >> "$C/include/ok/ok.h"
! sh "$C/bin/ok-sdk" verify "$C" > "$OUT" 2>&1 && grep -q 'modified: include/ok/ok.h' "$OUT" &&
  ok "verify detects modified file" || bad "tampered file not detected"
sh "$S/bin/ok-sdk" fetch "$S" "$C" > "$OUT" 2>&1 && bad "fetch overwrote existing dir" || ok "fetch refuses existing destination"
echo stray > "$S/stray.txt"
! sh "$S/bin/ok-sdk" verify "$S" > "$OUT" 2>&1 && grep -q 'unlisted: stray.txt' "$OUT" &&
  ok "verify detects unlisted file" || bad "unlisted file not detected"
rm "$S/stray.txt"

mk clean; [ ! -d "$P/build" ] && ok "make clean removes build/" || bad "clean"
check_plan "after clean nothing is cached" "$ALL" ""
mk -j8 check; expect "parallel check from clean passes" 0 "http sdk selftest unit web"

echo "selftest: $npass passed, $nfail failed"
[ $nfail = 0 ]
