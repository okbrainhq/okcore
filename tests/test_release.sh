#!/bin/sh
# Isolated smoke tests for `make release` and `tools/release.sh`.
# Always uses temporary OKCORE_HOME overrides; never touches ~/.local/share/okcore.
# Usage: sh tests/test_release.sh   (KEEP=1 keeps the temporary directory)
set -u

repo=$(cd "$(dirname "$0")/.." && pwd)
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES OKCORE_HOME OKCORE_RELEASE RELEASE_ID
M=${MAKE:-make}
CC=${CC:-cc}

if command -v sha256sum >/dev/null 2>&1; then HASH=sha256sum; HASH_CHK="sha256sum -c"
elif command -v shasum >/dev/null 2>&1; then HASH="shasum -a 256"; HASH_CHK="shasum -a 256 -c"
elif command -v sha256 >/dev/null 2>&1; then HASH="sha256 -r"; HASH_CHK=""
else echo "test_release: need sha256sum, shasum or sha256" >&2; exit 2; fi

work=$(mktemp -d "${TMPDIR:-/tmp}/okreltest.XXXXXX") || exit 2
[ "${KEEP:-0}" = 1 ] && echo "fixture: $work" || trap 'rm -rf "$work"' EXIT
trap 'exit 130' INT TERM HUP

OUT=$work/out
npass=0 nfail=0

def_home="${HOME:-}/.local/share/okcore"
def_existed=0
[ -n "${HOME:-}" ] && { [ -e "$def_home" ] || [ -L "$def_home" ]; } && def_existed=1

ok()  { npass=$((npass + 1)); echo "ok   - $*"; }
bad() { nfail=$((nfail + 1)); echo "FAIL - $*"; sed 's/^/     | /' "$OUT" | tail -n 25; }

mk() { (cd "$repo" && $M --no-print-directory "$@") > "$OUT" 2>&1; rc=$?; }

no_stale() { # home
  h=$1
  top=$(ls -A "$h" | LC_ALL=C sort | tr '\n' ' ')
  [ "$top" = ".okcore-home current releases " ] || { echo "     unexpected top entries: [$top]" >> "$OUT"; return 1; }
  bad_rel=$(ls -A "$h/releases" | grep '^\.' || true)
  [ -z "$bad_rel" ] || { echo "     stale hidden entry in releases/: [$bad_rel]" >> "$OUT"; return 1; }
}

expect_version=$(sed -n 's/^#define OK_VERSION "\([^"]*\)".*/\1/p' "$repo/include/ok/ok.h")
expect_host=$(uname -sm)

# --- 1. Fresh install into temporary OKCORE_HOME -----------------------------
H=$work/home
mk release OKCORE_HOME="$H"
if [ $rc = 0 ] && [ -L "$H/current" ]; then
  cur1=$(readlink "$H/current")
  case "$cur1" in
    releases/*)
      id1=${cur1#releases/}
      [ ! -L "$H/$cur1" ] && [ -d "$H/$cur1" ] && no_stale "$H" &&
        ok "fresh install publishes relative symlink current -> $cur1 with no stale artifacts" ||
        bad "fresh install layout/stale check"
      ;;
    *) bad "current is not a relative releases/<id> symlink: $cur1" ;;
  esac
else
  bad "fresh install into temporary OKCORE_HOME"
fi

# Verify layout, licenses, metadata, sdk.sha256, release-wide SHA256SUMS, and verifier.
R1=$H/current
has_files() { for f in "$@"; do [ ! -L "$R1/$f" ] && [ -f "$R1/$f" ] || { echo "     missing: $f" >> "$OUT"; return 1; }; done; }
if has_files HOST LICENSE RELEASE VERSION SHA256SUMS sdk.sha256 bin/ok bin/ok-opt \
     oklang/GUIDE.md oklang/LICENSE oklang/src/ok.c \
     oklang/platform/README.md oklang/platform/ok_plat.ok oklang/platform/ok_platform.h \
     oklang/platform/ok_platform.c oklang/platform/ok_platform_host.c \
     oklang/okcore/README.md oklang/okcore/okcore.ok oklang/okcore/okcore_platform.h \
     oklang/okcore/okcore_platform.c \
     sdk/VERSION sdk/HOST sdk/LICENSE sdk/Makefile sdk/README.md sdk/SHA256SUMS \
     sdk/lib/libokcore.a sdk/bin/ok-embed sdk/bin/ok-sdk sdk/bin/ok-compare.mjs \
     sdk/include/ok/ok.h sdk/include/ok/jobs.h sdk/include/ok/http.h sdk/include/ok/front.h \
     sdk/src/ok_web.c sdk/src/ok_http_head.h \
     sdk/web/ok.css sdk/web/ok.js sdk/web/live.css sdk/web/live.js &&
   [ -x "$R1/bin/ok" ] && [ -x "$R1/bin/ok-opt" ] && [ -x "$R1/sdk/bin/ok-embed" ] && [ -x "$R1/sdk/bin/ok-sdk" ]; then
  ok "release contains complete SDK, native compilers, reusable oklang adapters, metadata and licenses"
else
  bad "release required files"
fi

if cmp -s "$repo/LICENSE" "$R1/LICENSE" &&
   cmp -s "$repo/LICENSE" "$R1/sdk/LICENSE" &&
   cmp -s "$repo/oklang/LICENSE" "$R1/oklang/LICENSE"; then
  ok "OkCore, SDK, and OkLang LICENSE files are preserved byte-identical"
else
  bad "LICENSE preservation"
fi

sdk_sum_actual=$($HASH "$R1/sdk/SHA256SUMS" | awk '{ print $1 }')
if [ "$(wc -c < "$R1/sdk.sha256" | tr -d ' ')" = 65 ] &&
   [ "$(cat "$R1/sdk.sha256")" = "$sdk_sum_actual" ] &&
   [ "$(cat "$R1/VERSION")" = "$expect_version" ] &&
   [ "$(cat "$R1/HOST")" = "$expect_host" ] &&
   grep -qx "release_id=$id1" "$R1/RELEASE" &&
   grep -qx "okcore_version=$expect_version" "$R1/RELEASE" &&
   grep -qx "host=$expect_host" "$R1/RELEASE" &&
   grep -qx "sdk_sha256=$sdk_sum_actual" "$R1/RELEASE"; then
  ok "sdk.sha256 (64-hex + newline) and VERSION/HOST/RELEASE metadata match"
else
  bad "sdk.sha256 or metadata mismatch"
fi

mk release-verify OKCORE_HOME="$H"
[ $rc = 0 ] && sh "$R1/sdk/bin/ok-sdk" verify "$R1/sdk" >> "$OUT" 2>&1 &&
  ok "make release-verify and embedded sdk/bin/ok-sdk verify pass" || bad "release/sdk verify"

if [ -n "$HASH_CHK" ]; then
  (cd "$R1" && $HASH_CHK SHA256SUMS) > "$OUT" 2>&1 &&
    ok "release-wide SHA256SUMS passes $HASH_CHK directly" || bad "external SHA256SUMS check"
fi

# Standalone consumer smoke using only $H/current (no repo paths).
cat > "$work/consumer.ok" <<'EOF'
fn triple(x: Int) -> Int { return x * 3; }
EOF
cat > "$work/consumer.c" <<'EOF'
#include <stdio.h>
#include "ok/ok.h"
int main(void) { puts(ok_version()); return 0; }
EOF
if "$R1/bin/ok" emit "$work/consumer.ok" > "$work/c_ok.c" &&
   "$R1/bin/ok-opt" emit "$work/consumer.ok" > "$work/c_opt.c" &&
   $CC -std=c11 -O2 "$work/c_ok.c" -o "$work/c_ok" &&
   $CC -std=c11 -O2 "$work/c_opt.c" -o "$work/c_opt" &&
   [ "$("$work/c_ok" 7)" = 21 ] && [ "$("$work/c_opt" 7)" = 21 ] &&
   $CC -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -I"$R1/sdk/include" \
     "$work/consumer.c" "$R1/sdk/lib/libokcore.a" -o "$work/c_sdk" &&
   [ "$("$work/c_sdk")" = "$expect_version" ]; then
  ok "standalone consumer builds and runs using only OKCORE_RELEASE/{bin,sdk}"
else
  bad "standalone consumer smoke"
fi

# Snapshot release 1 manifest before reinstall/updates.
cp "$H/releases/$id1/SHA256SUMS" "$work/r1.sums"

# --- 2. Idempotent reinstall -------------------------------------------------
mk release OKCORE_HOME="$H"
cur_re=$(readlink "$H/current" 2>/dev/null || true)
if [ $rc = 0 ] && [ "$cur_re" = "releases/$id1" ] &&
   no_stale "$H" &&
   cmp -s "$work/r1.sums" "$H/releases/$id1/SHA256SUMS" &&
   sh "$repo/tools/release.sh" verify "$H/releases/$id1" >> "$OUT" 2>&1; then
  ok "reinstall with unchanged inputs reuses immutable $id1 cleanly"
else
  # On platforms whose linker produces non-deterministic binary bytes, a new ID is still valid if prior release is preserved.
  if [ $rc = 0 ] && [ -L "$H/current" ] && no_stale "$H" &&
     cmp -s "$work/r1.sums" "$H/releases/$id1/SHA256SUMS" &&
     sh "$repo/tools/release.sh" verify "$H/releases/$id1" >> "$OUT" 2>&1 &&
     sh "$repo/tools/release.sh" verify "$H/current" >> "$OUT" 2>&1; then
    ok "reinstall succeeded and preserved immutable $id1 (new id: $cur_re)"
  else
    bad "idempotent reinstall"
  fi
fi

# --- 3. Update & previous release preservation -------------------------------
mk release OKCORE_HOME="$H" CFLAGS="-O1"
cur2=$(readlink "$H/current" 2>/dev/null || true)
id2=${cur2#releases/}
if [ $rc = 0 ] && [ "$cur2" != "releases/$id1" ] && [ -d "$H/releases/$id2" ] &&
   [ -d "$H/releases/$id1" ] &&
   no_stale "$H" &&
   [ -z "$(ls -A "$H/releases/$id1" | grep '^\.' || true)" ] &&
   cmp -s "$work/r1.sums" "$H/releases/$id1/SHA256SUMS" &&
   sh "$repo/tools/release.sh" verify "$H/releases/$id1" >> "$OUT" 2>&1 &&
   sh "$repo/tools/release.sh" verify "$H/releases/$id2" >> "$OUT" 2>&1; then
  ok "update switches current -> releases/$id2 atomically and preserves previous releases/$id1 untouched"
else
  bad "update and previous release preservation"
fi

# Rollback / republish default -O2 switches back while preserving id2.
mk release OKCORE_HOME="$H"
cur3=$(readlink "$H/current" 2>/dev/null || true)
if [ $rc = 0 ] && [ "$cur3" != "releases/$id2" ] &&
   no_stale "$H" &&
   sh "$repo/tools/release.sh" verify "$H/releases/$id2" >> "$OUT" 2>&1 &&
   sh "$repo/tools/release.sh" verify "$H/current" >> "$OUT" 2>&1; then
  ok "republishing default build atomically switches back ($cur3) while preserving $id2"
else
  bad "republish / rollback switch"
fi

# --- 4. Explicit RELEASE_ID and immutable collision refusal ------------------
mk release OKCORE_HOME="$H" RELEASE_ID=pin-r1
if [ $rc = 0 ] && [ "$(readlink "$H/current")" = "releases/pin-r1" ] &&
   sh "$repo/tools/release.sh" verify "$H/releases/pin-r1" >> "$OUT" 2>&1; then
  ok "explicit RELEASE_ID=pin-r1 publishes and verifies"
else
  bad "explicit RELEASE_ID publish"
fi

mk release OKCORE_HOME="$H" RELEASE_ID=pin-r1
[ $rc = 0 ] && [ "$(readlink "$H/current")" = "releases/pin-r1" ] && no_stale "$H" &&
  ok "repeating identical RELEASE_ID=pin-r1 succeeds idempotently" || bad "repeat RELEASE_ID"

cp "$H/releases/pin-r1/SHA256SUMS" "$work/pin.sums"
mk release OKCORE_HOME="$H" RELEASE_ID=pin-r1 CFLAGS="-O1"
if [ $rc != 0 ] && grep -q 'refusing to overwrite immutable release' "$OUT" &&
   cmp -s "$work/pin.sums" "$H/releases/pin-r1/SHA256SUMS" &&
   [ "$(readlink "$H/current")" = "releases/pin-r1" ] && no_stale "$H"; then
  ok "colliding RELEASE_ID with different content is refused without modifying pin-r1"
else
  bad "immutable RELEASE_ID collision protection"
fi

# Restore default -O2 objects in repo build/.
mk release OKCORE_HOME="$H" >/dev/null 2>&1 || true

# --- 5. Invalid paths, flags and arguments -----------------------------------
mk release OKCORE_HOME=""
[ $rc != 0 ] && ok "empty OKCORE_HOME is refused" || bad "empty OKCORE_HOME"

(cd "$repo" && env -u HOME $M --no-print-directory release) > "$OUT" 2>&1; rc=$?
[ $rc != 0 ] && ok "unset HOME without OKCORE_HOME is refused" || bad "unset HOME"

mk release OKCORE_HOME=relative/okcore
[ $rc != 0 ] && [ ! -e "$repo/relative" ] && ok "relative OKCORE_HOME is refused" || bad "relative OKCORE_HOME"

mk release OKCORE_HOME="$work/a/../b"
[ $rc != 0 ] && [ ! -e "$work/b" ] && ok "dot-dot traversal in OKCORE_HOME is refused" || bad "traversal OKCORE_HOME"

mk release OKCORE_HOME=/
[ $rc != 0 ] && ok "filesystem root / as OKCORE_HOME is refused" || bad "root OKCORE_HOME"

mkdir -p "$work/fakehome"
(cd "$repo" && HOME="$work/fakehome" $M --no-print-directory release OKCORE_HOME="$work/fakehome") > "$OUT" 2>&1; rc=$?
[ $rc != 0 ] && [ -z "$(ls -A "$work/fakehome")" ] &&
  ok "HOME itself as OKCORE_HOME is refused" || bad "HOME as OKCORE_HOME"

mk release OKCORE_HOME="$H" VERSION=9.9.9
[ $rc != 0 ] && grep -q 'does not match OK_VERSION' "$OUT" &&
  ok "mismatching VERSION override is refused" || bad "VERSION mismatch"

bad_id_ok=1
for bid in "../bad" ".hidden" "a/b" "has space"; do
  mk release OKCORE_HOME="$H" RELEASE_ID="$bid"
  [ $rc != 0 ] || bad_id_ok=0
done
[ $bad_id_ok = 1 ] && ok "invalid RELEASE_ID values (../bad, .hidden, a/b, space) are refused" || bad "invalid RELEASE_ID"

flag_ok=1
for fl in -i -n -t; do
  mk $fl release OKCORE_HOME="$H"
  [ $rc != 0 ] && grep -q refusing "$OUT" || flag_ok=0
done
[ $flag_ok = 1 ] && ok "make -i/-n/-t release is refused" || bad "make -i/-n/-t release"

# --- 6. Foreign destination & untrusted links --------------------------------
printf 'keep-me\n' > "$work/as_file"
mk release OKCORE_HOME="$work/as_file"
[ $rc != 0 ] && [ "$(cat "$work/as_file")" = "keep-me" ] &&
  ok "regular file at OKCORE_HOME is refused and untouched" || bad "regular file OKCORE_HOME"

mkdir -p "$work/sym_target"
ln -s "$work/sym_target" "$work/live_sym"
mk release OKCORE_HOME="$work/live_sym"
[ $rc != 0 ] && [ -L "$work/live_sym" ] && [ -z "$(ls -A "$work/sym_target")" ] &&
  ok "live symlink at OKCORE_HOME is refused without following" || bad "live symlink OKCORE_HOME"

ln -s "$work/nonexistent_target" "$work/dangling_sym"
mk release OKCORE_HOME="$work/dangling_sym"
[ $rc != 0 ] && [ -L "$work/dangling_sym" ] && [ ! -e "$work/nonexistent_target" ] &&
  ok "dangling symlink at OKCORE_HOME is refused" || bad "dangling symlink OKCORE_HOME"

F=$work/foreign
mkdir -p "$F" && printf 'user data\n' > "$F/notes.txt"
mk release OKCORE_HOME="$F"
[ $rc != 0 ] && grep -q 'foreign destination' "$OUT" &&
  [ "$(cat "$F/notes.txt")" = "user data" ] && [ ! -e "$F/.okcore-home" ] && [ ! -e "$F/releases" ] &&
  ok "foreign non-empty directory is refused and untouched" || bad "foreign dir"

# Managed home polluted with an unrelated entry.
P1=$work/polluted
mkdir -p "$P1/releases" && printf 'okcore-home 1\n' > "$P1/.okcore-home" && printf 'mine\n' > "$P1/unrelated.txt"
mk release OKCORE_HOME="$P1"
[ $rc != 0 ] && grep -q 'unexpected entry' "$OUT" && [ "$(cat "$P1/unrelated.txt")" = "mine" ] &&
  ok "managed home with unrelated file is refused and untouched" || bad "polluted home"

# Managed home where releases is a symlink.
P2=$work/rel_sym
mkdir -p "$P2" "$work/real_rel" && printf 'okcore-home 1\n' > "$P2/.okcore-home" && ln -s "$work/real_rel" "$P2/releases"
mk release OKCORE_HOME="$P2"
[ $rc != 0 ] && [ -L "$P2/releases" ] && [ -z "$(ls -A "$work/real_rel")" ] &&
  ok "symlinked releases/ directory is refused" || bad "symlinked releases/"

# Managed home where current is a regular file or real directory.
P3=$work/cur_file
mkdir -p "$P3/releases" && printf 'okcore-home 1\n' > "$P3/.okcore-home" && printf 'hold\n' > "$P3/current"
mk release OKCORE_HOME="$P3"
[ $rc != 0 ] && [ -f "$P3/current" ] && [ ! -L "$P3/current" ] && [ "$(cat "$P3/current")" = "hold" ] &&
  ok "non-symlink file at current is refused and untouched" || bad "file current"

P4=$work/cur_dir
mkdir -p "$P4/releases" "$P4/current" && printf 'okcore-home 1\n' > "$P4/.okcore-home" && printf 'd\n' > "$P4/current/x"
mk release OKCORE_HOME="$P4"
[ $rc != 0 ] && [ -d "$P4/current" ] && [ ! -L "$P4/current" ] && [ "$(cat "$P4/current/x")" = "d" ] &&
  ok "non-symlink directory at current is refused and untouched" || bad "dir current"

# Managed home with untrusted current symlink targets.
untrusted_ok=1
for bad_target in "/tmp" "../outside" "releases/../outside" "releases/a/b" "other/dir"; do
  PU=$work/cur_untrusted
  rm -rf "$PU"
  mkdir -p "$PU/releases" && printf 'okcore-home 1\n' > "$PU/.okcore-home"
  ln -s "$bad_target" "$PU/current"
  mk release OKCORE_HOME="$PU"
  if [ $rc = 0 ] || [ "$(readlink "$PU/current")" != "$bad_target" ]; then untrusted_ok=0; fi
done
[ $untrusted_ok = 1 ] &&
  ok "untrusted current symlinks (absolute, .., nested, foreign) are refused and untouched" ||
  bad "untrusted current symlinks"

P5=$work/cur_evil_rel
mkdir -p "$P5/releases" "$work/outside_dir" && printf 'okcore-home 1\n' > "$P5/.okcore-home"
ln -s "$work/outside_dir" "$P5/releases/evil"
ln -s "releases/evil" "$P5/current"
mk release OKCORE_HOME="$P5"
[ $rc != 0 ] && [ "$(readlink "$P5/current")" = "releases/evil" ] && [ -z "$(ls -A "$work/outside_dir")" ] &&
  ok "current pointing to symlinked releases/evil is refused" || bad "symlinked releases/evil"

# Existing empty directory is accepted.
E=$work/empty_home
mkdir -p "$E"
mk release OKCORE_HOME="$E"
[ $rc = 0 ] && [ -L "$E/current" ] && no_stale "$E" &&
  sh "$repo/tools/release.sh" verify "$E/current" >> "$OUT" 2>&1 &&
  ok "existing empty directory at OKCORE_HOME is accepted and published" || bad "empty dir OKCORE_HOME"

# --- 7. Path with spaces -----------------------------------------------------
SP="$work/my okcore home"
mk release OKCORE_HOME="$SP"
[ $rc = 0 ] && [ -L "$SP/current" ] && no_stale "$SP" &&
  sh "$repo/tools/release.sh" verify "$SP/current" >> "$OUT" 2>&1 &&
  ok "OKCORE_HOME containing spaces works cleanly" || bad "OKCORE_HOME with spaces"

# --- 8. Manifest & binary tamper detection (verify) --------------------------
T=$work/tamper
cp -pR "$H/releases/$id1" "$T"
sh "$repo/tools/release.sh" verify "$T" > "$OUT" 2>&1 || bad "baseline tamper copy verify"

cp -p "$T/bin/ok-opt" "$work/ok-opt.orig"
printf 'x' >> "$T/bin/ok-opt"
! sh "$repo/tools/release.sh" verify "$T" > "$OUT" 2>&1 && grep -q 'modified: bin/ok-opt' "$OUT" &&
  ok "verify rejects tampered bin/ok-opt" || bad "tampered bin/ok-opt"
cp -p "$work/ok-opt.orig" "$T/bin/ok-opt"

cp -p "$T/sdk.sha256" "$work/sdk.sha256.orig"
sed 's/^./f/' "$work/sdk.sha256.orig" > "$T/sdk.sha256"
if cmp -s "$T/sdk.sha256" "$work/sdk.sha256.orig"; then sed 's/^./0/' "$work/sdk.sha256.orig" > "$T/sdk.sha256"; fi
! sh "$repo/tools/release.sh" verify "$T" > "$OUT" 2>&1 &&
  ok "verify rejects tampered sdk.sha256" || bad "tampered sdk.sha256"
cp -p "$work/sdk.sha256.orig" "$T/sdk.sha256"

chmod 644 "$T/bin/ok"
! sh "$repo/tools/release.sh" verify "$T" > "$OUT" 2>&1 && grep -q 'non-executable bin/ok' "$OUT" &&
  ok "verify rejects non-executable bin/ok" || bad "non-executable bin/ok"
chmod 755 "$T/bin/ok"

printf 'stray\n' > "$T/stray.txt"
! sh "$repo/tools/release.sh" verify "$T" > "$OUT" 2>&1 && grep -q 'unlisted: stray.txt' "$OUT" &&
  ok "verify rejects unlisted stray file" || bad "unlisted file"
rm -f "$T/stray.txt"

ln -s VERSION "$T/link.txt"
! sh "$repo/tools/release.sh" verify "$T" > "$OUT" 2>&1 && grep -q 'not a regular file' "$OUT" &&
  ok "verify rejects symlink inside release" || bad "symlink inside release"
rm -f "$T/link.txt"

sh "$repo/tools/release.sh" verify "$T" > "$OUT" 2>&1 &&
  ok "restored tamper copy passes verify again" || bad "restored tamper copy"

# --- 9. Lock protection and stale lock recovery ------------------------------
L=$work/lock_home
mk release OKCORE_HOME="$L"
mkdir "$L/.release.lock" && printf '%s\n' "$$" > "$L/.release.lock/pid"
mk release OKCORE_HOME="$L"
[ $rc != 0 ] && grep -q 'another release publish is running' "$OUT" && [ -d "$L/.release.lock" ] &&
  ok "live release lock refuses concurrent publish safely" || bad "live lock"

sh -c 'exit 0' & dead=$!; wait "$dead"
printf '%s\n' "$dead" > "$L/.release.lock/pid"
mk release OKCORE_HOME="$L"
[ $rc = 0 ] && [ ! -e "$L/.release.lock" ] && no_stale "$L" &&
  ok "stale release lock of dead pid is recovered cleanly" || bad "stale lock recovery"

# --- 10. Default ~/.local/share/okcore was never touched ---------------------
if [ "$def_existed" = 0 ] && { [ -e "$def_home" ] || [ -L "$def_home" ]; }; then
  bad "default $def_home was created during isolated smoke tests"
else
  ok "default per-user release directory ($def_home) was untouched"
fi

echo "release-check: $npass passed, $nfail failed"
[ "$nfail" = 0 ]
