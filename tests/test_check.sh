#!/bin/sh
# Self-test for the build/check/SDK tooling (Makefile, tools/check.sh,
# tools/sdk.sh). Copies them into a disposable stub project outside the repo
# (no git, fake node/curl) and proves selective runs, caching, content-based
# rebuilds (old-mtime edits), locking, unsafe make flags and the SDK.
# Usage: sh tests/test_check.sh   (KEEP=1 keeps the fixture for debugging)
set -u
repo=$(cd "$(dirname "$0")/.." && pwd)
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES SUITES STRICT NODE CURL OK_BUILD_CONFIG
M=${MAKE:-make}
work=$(mktemp -d "${TMPDIR:-/tmp}/okselftest.XXXXXX") || exit 2
[ "${KEEP:-0}" = 1 ] && echo "fixture: $work" || trap 'rm -rf "$work"' EXIT
trap 'exit 130' INT TERM
P=$work/proj LOG=$work/run.log OUT=$work/out NLOG=$work/node.log
export OKFX_LOG=$LOG OKFX_NODELOG=$NLOG NODE=$work/bin/node CURL=$work/bin/curl
npass=0 nfail=0

# --- stub project -------------------------------------------------------------
mkdir -p "$P/tools" "$P/src" "$P/include/ok" "$P/tests" "$P/web" "$P/examples/hello" "$work/bin"
cp "$repo/Makefile" "$P/" && cp "$repo/tools/check.sh" "$repo/tools/sdk.sh" "$repo/tools/ok-compare.mjs" "$P/tools/" || exit 2
echo "stub license" > "$P/LICENSE"
printf '#!/bin/sh\n[ "$1" = --version ] && { echo v0-fake; exit 0; }\necho web >> "$OKFX_LOG"\necho "$*" >> "$OKFX_NODELOG"\n' > "$work/bin/node"
printf '#!/bin/sh\necho "curl 0-fake"\n' > "$work/bin/curl"
chmod +x "$work/bin/node" "$work/bin/curl"
cat > "$P/include/ok/ok.h" <<'EOF'
#ifndef OK_OK_H
#define OK_OK_H
#define OK_VERSION "0.1.0"
const char *ok_version(void);
#endif
EOF
printf '#ifndef OK_JOBS_H\n#define OK_JOBS_H\nint ok_jobs_stub(void);\n#endif\n' > "$P/include/ok/jobs.h"
printf '#ifndef OK_HTTP_H\n#define OK_HTTP_H\n#define OK_HTTP_VERSION "0.1.0"\nint ok_web_stub(void);\n#endif\n' > "$P/include/ok/http.h"
printf '#ifndef OK_HTTP_HEAD_H\n#define OK_HTTP_HEAD_H\nstatic inline int ok_hhead_stub(void) { return 0; }\n#endif\n' > "$P/src/ok_http_head.h"
printf '#include "ok/http.h"\n#include "ok_http_head.h"\nint ok_web_stub(void) { return ok_hhead_stub(); }\n' > "$P/src/ok_web.c"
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
for f in examples/hello/index.html examples/hello/app.js examples/hello/app.css web/ok.css web/ok.js \
         web/live.js web/live.css; do  # live.* ship in the SDK but are not embedded in hello
  echo "/* $f */" > "$P/$f"
done
echo "// web test (run by fake node)" > "$P/tests/test_web.mjs"
echo "// compare test (run by fake node)" > "$P/tests/test_compare.mjs"
echo "// live test (run by fake node)" > "$P/tests/test_live.mjs"
cat > "$P/tests/test_hello.sh" <<'EOF'
#!/bin/sh
"${CURL:?CURL not exported}" --version >/dev/null || exit 1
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
edit_old() { # file text: append text but keep the file's old mtime (make can't see it)
  touch -r "$1" "$work/mt" && printf '%s\n' "$2" >> "$1" && touch -r "$work/mt" "$1"; }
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

mark; : > "$NLOG"; echo "/* edit */" >> "$P/web/live.js"
check_plan "non-embedded UI edit (web/live.js) plans web+sdk only" "web sdk" "unit http selftest"
mk check; expect "live.js edit: web+sdk, no C unit/http tests" 0 "sdk web"
! newer build/assets.h && ! newer build/hello && ! newer build/libokcore.a &&
  ok "live.js edit rebuilt no C artifacts" || bad "live.js edit rebuild set"
grep -qx -- '--test tests/test_live.mjs' "$NLOG" && grep -qx 'tests/test_web.mjs' "$NLOG" &&
  grep -qx -- '--test tests/test_compare.mjs' "$NLOG" && ok "web suite runs test_web, test_compare and test_live" ||
  { cp "$NLOG" "$OUT"; bad "web suite node invocations"; }
cmp -s "$P/web/live.js" "$P/build/sdk/web/live.js" && ok "sdk suite restaged the edited live.js" || bad "live.js in sdk"
echo "/* edit */" >> "$P/web/live.css"
check_plan "web/live.css edit plans web+sdk only" "web sdk" "unit http selftest"
mk check; expect "live.css edit: web+sdk" 0 "sdk web"
echo "// edit" >> "$P/tests/test_live.mjs"
check_plan "test_live.mjs edit plans web only" "web" "unit http sdk selftest"
mk check; expect "test_live.mjs edit runs web only" 0 "web"
echo "/* edit */" >> "$P/include/ok/jobs.h"
check_plan "jobs.h edit plans unit+http+sdk" "unit http sdk" "web selftest"
mk check; expect "jobs.h edit runs C suites" 0 "http sdk unit"

tick; echo "/* edit */" >> "$P/examples/hello/main.c"
mk check; expect "example main.c edit: only integration suites" 0 "http sdk"

mark; echo "/* edit */" >> "$P/src/priv.h"
mk check; expect "private header edit: unit+http+sdk" 0 "http sdk unit"
newer build/obj/src/core.o && ok "depfile rebuilt core.o after priv.h edit" || bad "depfile"

# Content changes that keep (or restore) an old mtime must still rebuild.
cp -p "$P/src/priv.h" "$work/priv.h.orig"
edit_old "$P/src/priv.h" '#undef OK_PRIV_VERSION
#define OK_PRIV_VERSION "0.9.9"'
mk check; expect "priv.h edit with old mtime: rebuilt, so unit FAILS" fail "http sdk"
[ "$(status ok-check: unit)" = FAIL ] && ok "unit FAIL is real (no stale test binary)" || bad "old-mtime priv.h"
cp -p "$work/priv.h.orig" "$P/src/priv.h"
mk check; expect "priv.h restored with old mtime: rebuilt again and passes" 0 "http sdk unit"
mark; edit_old "$P/web/ok.css" '/* old mtime */'; mk
newer build/assets.h && newer build/hello && ! newer build/libokcore.a &&
  ok "old-mtime web edit: make regenerates assets.h + hello, not the library" || bad "old-mtime web"
mark; edit_old "$P/tools/embed.c" '/* old mtime */'; mk
newer build/ok-embed && ! newer build/libokcore.a && ok "old-mtime embed.c edit rebuilds ok-embed" || bad "old-mtime embed"
mark; edit_old "$P/examples/hello/main.c" '/* old mtime */'; mk
newer build/obj/hello/main.o && newer build/hello && ! newer build/libokcore.a &&
  ok "old-mtime example edit rebuilds hello only" || bad "old-mtime example"
mark; edit_old "$P/tests/test_host.c" '/* old mtime */'; mk tests
newer build/test_host && ! newer build/libokcore.a && ok "old-mtime test source edit rebuilds test_host" || bad "old-mtime test"
mark; edit_old "$P/include/ok/ok.h" '/* old mtime */'; mk sdk
newer build/libokcore.a && cmp -s "$P/build/libokcore.a" "$P/build/sdk/lib/libokcore.a" &&
  cmp -s "$P/include/ok/ok.h" "$P/build/sdk/include/ok/ok.h" &&
  ok "old-mtime public header edit: make sdk rebuilds and stages fresh lib/header" || bad "old-mtime sdk"
mk check; expect "all old-mtime edits are selected by content" 0 "http sdk unit web"
mark; mk; ! newer build/libokcore.a && ! newer build/hello && ! newer build/assets.h &&
  ok "no-change make after stamps rebuilds nothing" || bad "stamp no-op"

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
mkdir -p "$P/.idea" && echo x > "$P/.idea/ws.xml" && echo x > "$P/src/.core.c.swo" && echo x > "$P/src/#core.c#"
check_plan "editor metadata (.idea/, .*.swo, #*#) is ignored" "" "$ALL"
mark; mk; ! newer build/libokcore.a && ok "editor metadata in src/ does not rebuild the library" || bad "editor metadata rebuild"
rm -r "$P/.idea" "$P/src/.core.c.swo" "$P/src/#core.c#"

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
MKENV="NODE=$work/none/node"; mk check; MKENV=; expect "node missing: web INCOMPLETE fails by default" fail "http sdk"
[ "$(status ok-check: web)" = INCOMPLETE ] && ok "web reported INCOMPLETE" || bad "INCOMPLETE status"
MKENV="NODE=$work/none/node STRICT=0"; mk check; MKENV=; expect "STRICT=0 accepts INCOMPLETE" 0 ""
grep -q '^ok-summary: INCOMPLETE' "$OUT" && ok "STRICT=0 summary is labelled INCOMPLETE" || bad "STRICT=0 label"
mk check; expect "node back: web runs (no false cache)" 0 "web"
mv "$P/tests/test_web.mjs" "$work/"
mk check; [ $rc != 0 ] && [ "$(status ok-check: web)" = INCOMPLETE ] && grep -q 'missing tests/test_web.mjs' "$OUT" &&
  ok "missing web test file is INCOMPLETE and fails, not PASS" || bad "missing test file"
mv "$work/test_web.mjs" "$P/tests/"
mk check; expect "restored test file runs web" 0 "web"
mv "$P/tests/test_live.mjs" "$work/"
mk check; [ $rc != 0 ] && [ "$(status ok-check: web)" = INCOMPLETE ] && grep -q 'missing tests/test_live.mjs' "$OUT" &&
  ok "missing test_live.mjs is INCOMPLETE and fails" || bad "missing test_live.mjs"
mv "$work/test_live.mjs" "$P/tests/"
mk check; expect "restored test_live.mjs runs web" 0 "web"

cp "$P/tools/check.sh" "$work/check.sh.orig"; echo "# edit" >> "$P/tools/check.sh"
check_plan "tool script edit plans every suite" "$ALL" ""
cp "$work/check.sh.orig" "$P/tools/check.sh"
check_plan "reverted tool edit matches last pass again" "" "$ALL"
mark; echo "/* edit */" >> "$P/tools/embed.c"
mk check; expect "embed tool edit runs http+sdk" 0 "http sdk"
newer build/ok-embed && newer build/hello && ok "embed edit rebuilt ok-embed and hello" || bad "embed rebuild"
echo "// edit" >> "$P/tools/ok-compare.mjs"
check_plan "ok-compare edit plans web+sdk" "web sdk" "unit http selftest"
mk check; expect "ok-compare edit runs web+sdk, not unit" 0 "sdk web"

cp "$work/bin/curl" "$work/bin/curl2"
MKENV="CURL=$work/bin/curl2"; check_plan "same curl at another path plans http+sdk" "http sdk" "unit web selftest"; MKENV=
grep -q 'changed(1): env:curl' "$OUT" && ok "plan names env:curl" || bad "curl path fingerprint"
MKENV="-u CURL PATH=$work/bin:$PATH"; check_plan "CURL unset resolves curl on PATH (same fingerprint)" "" "$ALL"
mk test SUITES=http; MKENV=; expect "check.sh exports the CURL it fingerprints" 0 "http"

for f in -i -n -t; do
  mk $f check SUITES=unit; [ $rc != 0 ] && grep -q refusing "$OUT" && [ -z "$(ran)" ] &&
    ok "make $f check is refused" || bad "make $f check not refused"
done
: > "$LOG"; (cd "$P" && MAKEFLAGS=i sh tools/check.sh test unit) > "$OUT" 2>&1; rc=$?
[ $rc = 2 ] && grep -q refusing "$OUT" && [ -z "$(ran)" ] && ok "check.sh refuses MAKEFLAGS=i" || bad "check.sh -i probe"

L=$P/build/check.lock
mkdir "$L" && echo $$ > "$L/pid"
mk check; [ $rc != 0 ] && grep -q 'another check/test is running' "$OUT" && [ -d "$L" ] &&
  ok "held lock: second check fails safely, lock kept" || bad "held lock"
sh -c 'exit 0' & dead=$!; wait $dead; echo $dead > "$L/pid"
mk check; [ $rc = 0 ] && grep -q 'stale lock' "$OUT" && [ ! -d "$L" ] && ok "stale lock is recovered" || bad "stale lock"
(cd "$P" && $M -s test SUITES=sdk > "$work/c1" 2>&1; echo $? >> "$work/c1") &
(cd "$P" && $M -s test SUITES=sdk > "$work/c2" 2>&1; echo $? >> "$work/c2") &
wait
n_ok=$(cat "$work/c1" "$work/c2" | grep -c '^ok-check: sdk PASS') n_lk=$(cat "$work/c1" "$work/c2" | grep -c 'another check')
[ "$n_ok" = 1 ] && [ "$n_lk" = 1 ] && [ ! -d "$L" ] && ok "concurrent make test: one runs, one refused, lock released" ||
  { cat "$work/c1" "$work/c2" > "$OUT"; bad "concurrent runs"; }
rm -f "$P/build/check/web.pass"; mkdir -p "$P/build/check/web.pass/x"
mk test SUITES=web; [ $rc != 0 ] && [ "$(status ok-check: web)" = FAIL ] && ok "unrecordable pass is FAIL, not PASS" || bad "record failure"
rm -r "$P/build/check/web.pass"

mk test; expect "make test runs everything unconditionally" 0 "http sdk selftest unit web"
mk run; [ $rc = 0 ] && grep -q 'http://127.0.0.1:8080/' "$OUT" && ok "make run starts hello" || bad "make run"

# --- SDK -----------------------------------------------------------------------
mk sdk; S=$P/build/sdk
has_all() { for f in "$@"; do [ -f "$S/$f" ] || { echo "     missing $f"; return 1; }; done; }
listed() { d=$1; shift; for f in "$@"; do grep -q "  $f\$" "$d/SHA256SUMS" || { echo "     unlisted $f"; return 1; }; done; }
same() { a=$1 b=$2; shift 2; for f in "$@"; do cmp -s "$a/$f" "$b/$f" || { echo "     differs $f"; return 1; }; done; }
[ $rc = 0 ] && [ "$(cat "$S/VERSION")" = 0.1.0 ] && has_all include/ok/ok.h lib/libokcore.a bin/ok-embed bin/ok-sdk bin/ok-compare.mjs \
  web/ok.css web/ok.js examples/hello/main.c examples/hello/index.html LICENSE SHA256SUMS Makefile README.md \
  include/ok/jobs.h web/live.js web/live.css include/ok/http.h src/ok_web.c src/ok_http_head.h &&
  listed "$S" include/ok/jobs.h web/live.js web/live.css include/ok/http.h src/ok_web.c src/ok_http_head.h &&
  ok "make sdk stages the SDK layout incl. jobs.h, http.h, ok_web.c, ok_http_head.h, live.js, live.css in SHA256SUMS" || bad "sdk layout"
grep -rlF "$P" "$S" >/dev/null && bad "SDK embeds the absolute build path" || ok "SDK has no absolute build paths"
mk sdk VERSION=9.9.9; [ $rc != 0 ] && grep -q 'does not match OK_VERSION 0.1.0' "$OUT" && [ "$(cat "$S/VERSION")" = 0.1.0 ] &&
  ok "VERSION override that mismatches ok.h is rejected" || bad "VERSION mismatch"
cp -p "$P/include/ok/ok.h" "$work/ok.h.orig"; sed 's/"0.1.0"/"0.2.0"/' "$work/ok.h.orig" > "$P/include/ok/ok.h"
mk sdk; [ $rc = 0 ] && [ "$(cat "$S/VERSION")" = 0.2.0 ] && ok "SDK VERSION follows OK_VERSION" || bad "VERSION from header"
cp -p "$work/ok.h.orig" "$P/include/ok/ok.h"; mk sdk
C=$work/consumer/okcore-sdk
mk -C "$S" fetch DEST=rel; [ $rc != 0 ] && [ ! -e "$S/rel" ] && ok "make fetch rejects a relative DEST" || bad "relative DEST"
mk -C "$S" fetch DEST="$C"; [ $rc = 0 ] && ok "make -C build/sdk fetch copies + verifies" || bad "fetch"
same "$P" "$C" include/ok/jobs.h web/live.js web/live.css &&
  ok "fetched SDK has identical jobs.h, live.js, live.css" || bad "fetch required files"
# An SDK whose manifest consistently omits a required file must not verify or fetch.
R=$work/req-sdk; cp -R "$S" "$R"; rm "$R/web/live.js"; grep -v '  web/live.js$' "$S/SHA256SUMS" > "$R/SHA256SUMS"
! sh "$R/bin/ok-sdk" verify "$R" > "$OUT" 2>&1 && grep -q 'required: web/live.js' "$OUT" &&
  ! sh "$R/bin/ok-sdk" fetch "$R" "$work/req-copy" >> "$OUT" 2>&1 && [ ! -e "$work/req-copy" ] &&
  ok "verify/fetch reject an SDK lacking web/live.js even with a consistent manifest" || bad "required file check"
rm -rf "$R"
# vendor-http: the embeddable HTTP subset + LICENSE, VERSION, SHA256SUMS; local edits are protected.
V=$work/vendor/okcore
mk vendor-http DEST=rel; [ $rc != 0 ] && [ ! -e "$P/rel" ] && ok "make vendor-http rejects a relative DEST" || bad "vendor relative DEST"
mk -C "$S" vendor-http DEST="$V"
[ $rc = 0 ] && same "$P" "$V" include/ok/http.h src/ok_web.c src/ok_http_head.h && [ "$(cat "$V/VERSION")" = 0.1.0 ] &&
  [ "$(awk '{ print $2 }' "$V/SHA256SUMS" | tr '\n' ' ')" = "include/ok/http.h src/ok_web.c src/ok_http_head.h LICENSE VERSION " ] &&
  sh "$S/bin/ok-sdk" vendor-check "$V" > "$OUT" 2>&1 && ok "vendor-http from the SDK copies and records the files" || bad "vendor-http"
echo "/* local patch */" >> "$V/src/ok_web.c"
! sh "$S/bin/ok-sdk" vendor-check "$V" > "$OUT" 2>&1 && mk -C "$S" vendor-http DEST="$V" && [ $rc != 0 ] &&
  grep -q 'local changes' "$OUT" && grep -q 'local patch' "$V/src/ok_web.c" &&
  ok "vendor-check detects and vendor-http keeps a local edit" || bad "vendor local edit"
MKENV="FORCE=1"; mk vendor-http DEST="$V"; MKENV=
[ $rc = 0 ] && same "$P" "$V" src/ok_web.c src/ok_http_head.h && sh "$S/bin/ok-sdk" vendor-check "$V" > "$OUT" 2>&1 &&
  ok "FORCE=1 vendor-http from the repo refreshes the copy" || bad "vendor FORCE"
W=$work/vendor/plain; mkdir -p "$W/src"; echo mine > "$W/src/ok_web.c"
mk vendor-http DEST="$W"; [ $rc != 0 ] && [ "$(cat "$W/src/ok_web.c")" = mine ] &&
  ok "vendor-http does not overwrite unrecorded files" || bad "vendor unrecorded"
WD=$work/vendor/plain-dangling; mkdir -p "$WD/src"; ln -s "$work/no-such-target" "$WD/src/ok_http_head.h"
mk vendor-http DEST="$WD"; [ $rc != 0 ] && [ -L "$WD/src/ok_http_head.h" ] &&
  ok "vendor-http does not overwrite an unrecorded dangling symlink" || bad "vendor unrecorded dangling symlink"
# Verified stock pre-patch (4-entry) vendor directory refreshes without FORCE=1,
# while edits and any existing unmanaged src/ok_http_head.h (incl. symlinks) are protected.
if command -v sha256sum >/dev/null 2>&1; then LH=sha256sum
elif command -v shasum >/dev/null 2>&1; then LH="shasum -a 256"; else LH="sha256 -r"; fi
make_legacy_vendor() {
  rm -rf "$1"; mkdir -p "$1/include/ok" "$1/src"
  cp "$P/include/ok/http.h" "$1/include/ok/http.h"
  printf '/* old stock ok_web.c */\n' > "$1/src/ok_web.c"
  cp "$P/LICENSE" "$1/LICENSE"
  echo "0.1.0" > "$1/VERSION"
  (cd "$1" && for f in include/ok/http.h src/ok_web.c LICENSE VERSION; do $LH "$f"; done) |
    awk '{ h = $1; p = $0; sub(/^[^ ]+ [ *]?/, "", p); print h "  " p }' > "$1/SHA256SUMS"
}
LV=$work/vendor/legacy-ok; make_legacy_vendor "$LV"
mk -C "$S" vendor-http DEST="$LV"
[ $rc = 0 ] && same "$P" "$LV" include/ok/http.h src/ok_web.c src/ok_http_head.h LICENSE &&
  sh "$S/bin/ok-sdk" vendor-check "$LV" > "$OUT" 2>&1 &&
  ok "vendor-http refreshes an unchanged stock pre-patch vendor dir without FORCE=1" || bad "vendor legacy refresh"
LV=$work/vendor/legacy-edit; make_legacy_vendor "$LV"
echo "/* local edit */" >> "$LV/src/ok_web.c"
mk -C "$S" vendor-http DEST="$LV"
[ $rc != 0 ] && grep -q 'local edit' "$LV/src/ok_web.c" && [ ! -e "$LV/src/ok_http_head.h" ] &&
  ok "vendor-http refuses to refresh a locally edited pre-patch vendor dir" || bad "vendor legacy edit"
LV=$work/vendor/legacy-hdr; make_legacy_vendor "$LV"
echo "/* custom */" > "$LV/src/ok_http_head.h"
mk -C "$S" vendor-http DEST="$LV"
[ $rc != 0 ] && grep -q 'custom' "$LV/src/ok_http_head.h" && grep -q 'old stock ok_web.c' "$LV/src/ok_web.c" &&
  ok "vendor-http protects an unmanaged private header in a pre-patch vendor dir" || bad "vendor legacy private header"
LV=$work/vendor/legacy-sym; make_legacy_vendor "$LV"
echo "/* symlink target */" > "$work/vendor/sym-target.h"
ln -s "$work/vendor/sym-target.h" "$LV/src/ok_http_head.h"
mk -C "$S" vendor-http DEST="$LV"
[ $rc != 0 ] && [ -L "$LV/src/ok_http_head.h" ] && grep -q 'symlink target' "$work/vendor/sym-target.h" &&
  grep -q 'old stock ok_web.c' "$LV/src/ok_web.c" &&
  ok "vendor-http protects a live symlink private header in a pre-patch vendor dir" || bad "vendor legacy live symlink"
LV=$work/vendor/legacy-dsym; make_legacy_vendor "$LV"
ln -s "$work/vendor/nonexistent-target.h" "$LV/src/ok_http_head.h"
mk -C "$S" vendor-http DEST="$LV"
[ $rc != 0 ] && [ -L "$LV/src/ok_http_head.h" ] && grep -q 'old stock ok_web.c' "$LV/src/ok_web.c" &&
  ok "vendor-http protects a dangling symlink private header in a pre-patch vendor dir" || bad "vendor legacy dangling symlink"
# vendor-check trusts only a complete manifest and a hasher that succeeded.
X=$work/vendor/x; mk vendor-http DEST="$X"
vchk() { sh "$S/bin/ok-sdk" vendor-check "$X" > "$OUT" 2>&1; }
cp "$X/SHA256SUMS" "$work/vsums"; cp "$X/include/ok/http.h" "$work/vhttp"; cp "$X/LICENSE" "$work/vlic"
vreset() { cp "$work/vsums" "$X/SHA256SUMS"; cp "$work/vhttp" "$X/include/ok/http.h"; cp "$work/vlic" "$X/LICENSE"; }
: > "$X/SHA256SUMS"; rm "$X/include/ok/http.h"
! vchk && grep -q 'not a complete vendored manifest' "$OUT" && ok "vendor-check rejects an empty SHA256SUMS with the header missing" || bad "vendor empty manifest"
vreset; rm "$X/LICENSE"; grep -v '  LICENSE$' "$work/vsums" | grep -v '  VERSION$' > "$X/SHA256SUMS"
! vchk && ok "vendor-check rejects a truncated manifest matching a truncated copy" || bad "vendor truncated manifest"
vreset; rm "$X/LICENSE"
! vchk && grep -q 'missing LICENSE' "$OUT" && ok "vendor-check reports a missing vendored file" || bad "vendor missing file"
vreset; sed -n 1p "$work/vsums" > "$X/SHA256SUMS"; cat "$work/vsums" >> "$X/SHA256SUMS"
! vchk && ok "vendor-check rejects duplicated manifest lines" || bad "vendor duplicate line"
vreset; awk 'NR == 2 { l = $0; next } { print } NR == 3 { print l }' "$work/vsums" > "$X/SHA256SUMS"
! vchk && ok "vendor-check rejects reordered manifest lines" || bad "vendor reordered"
vreset; sed '1s/^\(.\)./\1G/' "$work/vsums" > "$X/SHA256SUMS"
! vchk && ok "vendor-check rejects a malformed hash" || bad "vendor malformed hash"
vreset; vchk && ok "vendor-check accepts the restored copy" || bad "vendor restored"
# A hasher that prints a correct sum but exits non-zero (here: only on the last
# file, so the output is complete) must fail, not pass.
if command -v sha256sum >/dev/null 2>&1; then RH=$(command -v sha256sum)
elif command -v shasum >/dev/null 2>&1; then RH="$(command -v shasum) -a 256"; else RH="$(command -v sha256) -r"; fi
mkdir -p "$work/shim"; printf '#!/bin/sh\n%s "$@" || exit\n[ "$1" != VERSION ]\n' "$RH" > "$work/shim/sha256sum"
chmod +x "$work/shim/sha256sum"
! PATH="$work/shim:$PATH" sh "$S/bin/ok-sdk" vendor-check "$X" > "$OUT" 2>&1 && vchk &&
  ok "vendor-check propagates a hash command failure" || bad "vendor hash failure"
! PATH="$work/shim:$PATH" sh "$P/tools/sdk.sh" vendor-http "$P" "$work/vendor/shim" > "$OUT" 2>&1 &&
  [ ! -f "$work/vendor/shim/SHA256SUMS" ] && ok "vendor-http writes no manifest when hashing fails" || bad "vendor-http hash failure"
# A staged SDK that lost (or never had) its manifest is not a repo checkout.
R=$work/nosums-sdk; cp -R "$S" "$R"; rm "$R/SHA256SUMS"
! sh "$R/bin/ok-sdk" vendor-http "$R" "$work/vendor/nosums" > "$OUT" 2>&1 && grep -q 'SDK without SHA256SUMS' "$OUT" &&
  [ ! -e "$work/vendor/nosums" ] && (cd "$R" && $M --no-print-directory vendor-http DEST="$work/vendor/nosums") > "$OUT" 2>&1;
  [ $? != 0 ] && [ ! -e "$work/vendor/nosums" ] && ok "vendor-http from an SDK without SHA256SUMS fails" || bad "vendor SDK no manifest"
cp "$S/SHA256SUMS" "$R/"; echo "/* tampered */" >> "$R/src/ok_web.c"
! sh "$R/bin/ok-sdk" vendor-http "$R" "$work/vendor/tamper" > "$OUT" 2>&1 && [ ! -e "$work/vendor/tamper" ] &&
  ok "vendor-http from an SDK refuses files its manifest does not vouch for" || bad "vendor SDK tampered"
rm -rf "$R"; mkdir -p "$work/notsrc/include/ok" "$work/notsrc/src"; cp "$P/include/ok/http.h" "$work/notsrc/include/ok/"
cp "$P/src/ok_web.c" "$P/src/ok_http_head.h" "$work/notsrc/src/"; cp "$P/LICENSE" "$work/notsrc/"
! sh "$P/tools/sdk.sh" vendor-http "$work/notsrc" "$work/vendor/notsrc" > "$OUT" 2>&1 && [ ! -e "$work/vendor/notsrc" ] &&
  ok "vendor-http rejects a SRC that is neither repo nor SDK" || bad "vendor unknown SRC"
rm -rf "$work/vendor"
mv "$P" "$work/moved"   # the original tree is gone: SDK must stand alone
(cd "$C" && $M --no-print-directory && build/hello) > "$OUT" 2>&1 && grep -q 'http://127.0.0.1' "$OUT" &&
  ok "copied SDK builds and runs hello with only SDK files" || bad "standalone SDK build"
(cd "$C" && $M --no-print-directory verify) > "$OUT" 2>&1 && ok "SDK verify passes with consumer build/ present" || bad "verify"
fresh() { [ -n "$(find "$C/build/$1" -newer "$work/ref")" ]; }
mark; (cd "$C" && $M --no-print-directory CFLAGS=-O1) > "$OUT" 2>&1 && fresh hello && ok "SDK rebuilds hello when CFLAGS change" || bad "SDK flags"
mark; edit_old "$C/web/ok.css" '/* old mtime */'; (cd "$C" && $M --no-print-directory CFLAGS=-O1) > "$OUT" 2>&1 &&
  fresh assets.h && ok "SDK rebuilds after an old-mtime asset edit" || bad "SDK content stamp"
echo "Other cpu" > "$C/HOST"
! (cd "$C" && $M --no-print-directory) > "$OUT" 2>&1 && grep -q 'built for Other cpu' "$OUT" &&
  (cd "$C" && $M --no-print-directory HOST_CHECK=0) > "$OUT" 2>&1 && ok "SDK refuses a foreign HOST unless HOST_CHECK=0" || bad "SDK host check"
mv "$work/moved" "$P"
echo "x" >> "$C/include/ok/ok.h"
! sh "$C/bin/ok-sdk" verify "$C" > "$OUT" 2>&1 && grep -q 'modified: include/ok/ok.h' "$OUT" &&
  ok "verify detects modified file" || bad "tampered file not detected"
cp "$C/HOST" "$work/host.before"
sh "$S/bin/ok-sdk" fetch "$S" "$C" > "$OUT" 2>&1 && bad "fetch overwrote existing dir" ||
  { cmp -s "$C/HOST" "$work/host.before" && ok "fetch refuses existing destination, leaves it untouched"; } || bad "fetch clobber"
echo stray > "$S/stray.txt"
! sh "$S/bin/ok-sdk" verify "$S" > "$OUT" 2>&1 && grep -q 'unlisted: stray.txt' "$OUT" &&
  ok "verify detects unlisted file" || bad "unlisted file not detected"
rm "$S/stray.txt"

mk clean; [ ! -d "$P/build" ] && ok "make clean removes build/" || bad "clean"
check_plan "after clean nothing is cached" "$ALL" ""
mk -j8 check; expect "parallel check from clean passes" 0 "http sdk selftest unit web"

echo "selftest: $npass passed, $nfail failed"
[ $nfail = 0 ]
