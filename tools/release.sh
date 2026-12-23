#!/bin/sh
# OkCore per-user offline release publisher and verifier.
#   sh tools/release.sh publish VERSION   stage fresh SDK + OkLang compiler + adapters,
#                                         validate manifest and native binaries, publish
#                                         immutably under OKCORE_HOME/releases/<id> and
#                                         atomically switch OKCORE_HOME/current
#   sh tools/release.sh verify [DIR]      verify a published release dir (or symlink)
#
# Portable to Linux and macOS (POSIX sh + BSD/GNU core utilities + C11 cc).
# Offline; no sudo, no PATH/shell edits, no removal of prior releases.
set -eu

if command -v sha256sum >/dev/null 2>&1; then HASH=sha256sum
elif command -v shasum >/dev/null 2>&1; then HASH="shasum -a 256"
elif command -v sha256 >/dev/null 2>&1; then HASH="sha256 -r"
else echo "ok-release: need sha256sum, shasum or sha256" >&2; exit 2; fi

die() { echo "ok-release: $*" >&2; exit 1; }

NL='
'

# Keep single-line space-separated lists: BSD awk rejects literal newlines in -v.
REQUIRED_FILES="HOST LICENSE RELEASE VERSION sdk.sha256 bin/ok bin/ok-opt \
oklang/GUIDE.md oklang/LICENSE oklang/src/ok.c \
oklang/platform/README.md oklang/platform/ok_plat.ok oklang/platform/ok_platform.c oklang/platform/ok_platform.h oklang/platform/ok_platform_host.c \
oklang/okcore/README.md oklang/okcore/okcore.ok oklang/okcore/okcore_platform.c oklang/okcore/okcore_platform.h \
sdk/SHA256SUMS sdk/VERSION sdk/HOST sdk/LICENSE sdk/lib/libokcore.a sdk/bin/ok-embed sdk/bin/ok-sdk"

REQUIRED_EXECS="bin/ok bin/ok-opt sdk/bin/ok-embed sdk/bin/ok-sdk"

PLATFORM_FILES="README.md ok_plat.ok ok_platform.c ok_platform.h ok_platform_host.c"
OKCORE_ADAPTER_FILES="README.md okcore.ok okcore_platform.c okcore_platform.h"

HOME_MARKER="okcore-home 1"

valid_id() {
  case "$1" in
    ""|.|..|.*|*/*|*"$NL"*) return 1 ;;
  esac
  [ -z "$(printf '%s' "$1" | LC_ALL=C tr -d 'A-Za-z0-9._-')" ]
}

slugify() {
  printf '%s' "$1" | LC_ALL=C tr 'A-Z' 'a-z' |
    LC_ALL=C sed 's/[^a-z0-9._-]/-/g; s/-\{2,\}/-/g; s/^-//; s/-$//'
}

strip_trailing_slashes() {
  p=$1
  while [ "$p" != "/" ]; do
    case "$p" in
      */) p=${p%/} ;;
      *) break ;;
    esac
  done
  printf '%s' "$p"
}

is_sha256_file() { # file -> 0 iff exactly 64 lowercase hex chars + single trailing newline (65 bytes)
  [ ! -L "$1" ] && [ -f "$1" ] || return 1
  [ "$(wc -c < "$1" | tr -d ' ')" = 65 ] || return 1
  LC_ALL=C awk '{ if (NR > 1 || length($0) != 64 || $0 !~ /^[0-9a-f]+$/) bad = 1 } END { exit (bad || NR != 1) }' "$1"
}

hash_file() { # src_file out_file -> writes "<64-hex>\n" to out_file
  [ ! -L "$1" ] && [ -f "$1" ] || return 1
  rm -f "$2" "$2.raw"
  $HASH "$1" > "$2.raw" || { rm -f "$2.raw"; return 1; }
  LC_ALL=C awk 'NR == 1 { print $1 }' "$2.raw" > "$2" || { rm -f "$2" "$2.raw"; return 1; }
  rm -f "$2.raw"
  is_sha256_file "$2"
}

manifest_format_ok() { # file -> every line "<64-hex>  <relpath>", unique paths, non-empty
  [ ! -L "$1" ] && [ -f "$1" ] || return 1
  LC_ALL=C awk '{
    if (NF != 2 || length($1) != 64 || $1 !~ /^[0-9a-f]+$/ || $0 != $1 "  " $2) bad = 1
    if ($2 in seen) bad = 1
    seen[$2] = 1
  } END { exit (bad || NR == 0) }' "$1"
}

sums() { # dir out -> LC_ALL=C sort -k2 "<64-hex>  <relpath>" for every file except SHA256SUMS
  odd=$(cd "$1" && find . ! -type d ! -type f -print) || return 1
  [ -z "$odd" ] || { echo "ok-release: $1: not a regular file: $odd" >&2; return 1; }
  rm -f "$2" "$2.raw"
  (cd "$1" && find . -type f ! -path ./SHA256SUMS -exec $HASH {} +) > "$2.raw" || { rm -f "$2.raw"; return 1; }
  LC_ALL=C awk '{ h = $1; p = $0; sub(/^[^ ]+ [ *]?/, "", p); sub(/^\.\//, "", p); print h "  " p }' "$2.raw" |
    LC_ALL=C sort -k2 > "$2" || { rm -f "$2" "$2.raw"; return 1; }
  rm -f "$2.raw"
  manifest_format_ok "$2"
}

release_field() { # file key
  awk -F= -v k="$2" '$1 == k { print substr($0, index($0, "=") + 1); exit }' "$1"
}

verify_release() { # dir
  d=$1
  [ -n "$d" ] || die "empty release directory"
  [ -d "$d" ] || die "$d: not a directory"
  for f in SHA256SUMS VERSION HOST LICENSE RELEASE sdk.sha256; do
    [ ! -L "$d/$f" ] && [ -f "$d/$f" ] || die "$d: missing or non-regular $f"
  done
  manifest_format_ok "$d/SHA256SUMS" || die "$d: malformed SHA256SUMS"

  lost=$(LC_ALL=C awk -v req="$REQUIRED_FILES" 'BEGIN { n = split(req, r, / +/) } { have[$2] = 1 }
    END { for (i = 1; i <= n; i++) if (r[i] != "" && !(r[i] in have)) print "  required: " r[i] }' "$d/SHA256SUMS")
  [ -z "$lost" ] || { printf '%s\n' "$lost" >&2; die "$d: SHA256SUMS lacks required release files"; }

  for e in $REQUIRED_EXECS; do
    [ ! -L "$d/$e" ] && [ -f "$d/$e" ] && [ -x "$d/$e" ] || die "$d: missing or non-executable $e"
  done

  sh "$d/sdk/bin/ok-sdk" verify "$d/sdk" >/dev/null || die "$d: embedded sdk/ failed verification"

  is_sha256_file "$d/sdk.sha256" || die "$d: invalid sdk.sha256 (must be 64 lowercase hex + newline)"
  vtmp=$(mktemp -d "${TMPDIR:-/tmp}/okrelv.XXXXXX") || die "cannot create temp dir"
  if ! hash_file "$d/sdk/SHA256SUMS" "$vtmp/sdk.sha256"; then
    rm -rf "$vtmp"; die "$d: cannot hash sdk/SHA256SUMS"
  fi
  if ! cmp -s "$d/sdk.sha256" "$vtmp/sdk.sha256"; then
    rm -rf "$vtmp"; die "$d: sdk.sha256 does not match sdk/SHA256SUMS"
  fi

  cmp -s "$d/VERSION" "$d/sdk/VERSION" || { rm -rf "$vtmp"; die "$d: VERSION differs from sdk/VERSION"; }
  cmp -s "$d/HOST" "$d/sdk/HOST" || { rm -rf "$vtmp"; die "$d: HOST differs from sdk/HOST"; }
  cmp -s "$d/LICENSE" "$d/sdk/LICENSE" || { rm -rf "$vtmp"; die "$d: LICENSE differs from sdk/LICENSE"; }

  rel_id=$(release_field "$d/RELEASE" release_id)
  rel_ver=$(release_field "$d/RELEASE" okcore_version)
  rel_lang=$(release_field "$d/RELEASE" oklang_version)
  rel_os=$(release_field "$d/RELEASE" os)
  rel_arch=$(release_field "$d/RELEASE" arch)
  rel_host=$(release_field "$d/RELEASE" host)
  rel_sdk=$(release_field "$d/RELEASE" sdk_sha256)
  if ! valid_id "$rel_id" || [ -z "$rel_lang" ] || [ -z "$rel_os" ] || [ -z "$rel_arch" ] ||
     [ "$rel_ver" != "$(cat "$d/VERSION")" ] || [ "$rel_host" != "$(cat "$d/HOST")" ] ||
     [ "$rel_host" != "$rel_os $rel_arch" ] || [ "$rel_sdk" != "$(cat "$d/sdk.sha256")" ]; then
    rm -rf "$vtmp"; die "$d: RELEASE metadata is incomplete or inconsistent"
  fi

  if ! sums "$d" "$vtmp/sums"; then
    rm -rf "$vtmp"; die "$d: cannot hash release files"
  fi
  if ! cmp -s "$vtmp/sums" "$d/SHA256SUMS"; then
    awk 'NR == FNR { want[$2] = $1; next } { have[$2] = $1 }
      END {
        for (p in want) if (!(p in have)) print "  missing: " p; else if (want[p] != have[p]) print "  modified: " p
        for (p in have) if (!(p in want)) print "  unlisted: " p
      }' "$d/SHA256SUMS" "$vtmp/sums" >&2
    rm -rf "$vtmp"; die "$d: does not match SHA256SUMS"
  fi
  nfiles=$(wc -l < "$d/SHA256SUMS" | tr -d ' ')
  rm -rf "$vtmp"
  echo "ok-release: $d verified (release $rel_id, version $rel_ver, host $rel_host, $nfiles files)"
}

validate_home_path() { # raw_home -> echoes normalized path
  raw=$1
  [ -n "$raw" ] || die "OKCORE_HOME is empty (set HOME or OKCORE_HOME=/abs/path)"
  case "$raw" in
    *"$NL"*) die "OKCORE_HOME must not contain newlines" ;;
    //*)     die "OKCORE_HOME must not start with //: $raw" ;;
    /*)      ;;
    *)       die "OKCORE_HOME must be an absolute path: $raw" ;;
  esac
  norm=$(strip_trailing_slashes "$raw")
  [ "$norm" != "/" ] && [ -n "$norm" ] || die "refusing filesystem root as OKCORE_HOME"
  case "$norm/" in
    */./*|*/../*) die "OKCORE_HOME must not contain . or .. components: $raw" ;;
  esac
  if [ -n "${HOME:-}" ]; then
    norm_user_home=$(strip_trailing_slashes "$HOME")
    [ "$norm" != "$norm_user_home" ] || die "refusing HOME itself as OKCORE_HOME (use a dedicated subdir such as $norm_user_home/.local/share/okcore)"
  fi
  printf '%s' "$norm"
}

validate_home_state() { # home allow_lock (0|1)
  h=$1 allow_lock=${2:-0}
  [ ! -L "$h" ] || die "refusing symlink OKCORE_HOME: $h"
  if [ ! -e "$h" ]; then
    return 0
  fi
  [ -d "$h" ] || die "OKCORE_HOME exists and is not a directory: $h"
  entries=$(ls -A "$h") || die "cannot inspect OKCORE_HOME: $h"
  [ -n "$entries" ] || return 0
  if [ "$allow_lock" = 1 ] && [ "$entries" = ".release.lock" ]; then
    [ ! -L "$h/.release.lock" ] && [ -d "$h/.release.lock" ] || die "refusing invalid lock entry $h/.release.lock"
    return 0
  fi

  # Non-empty directory must be an OkCore-managed home with no foreign entries.
  [ ! -L "$h/.okcore-home" ] && [ -f "$h/.okcore-home" ] && [ "$(cat "$h/.okcore-home" 2>/dev/null)" = "$HOME_MARKER" ] ||
    die "refusing foreign destination $h (non-empty directory without valid .okcore-home marker)"

  set -f
  old_ifs=$IFS
  IFS=$NL
  for entry in $entries; do
    case "$entry" in
      .okcore-home|releases|current) ;;
      .release.lock)
        [ ! -L "$h/.release.lock" ] && [ -d "$h/.release.lock" ] ||
          { IFS=$old_ifs; set +f; die "refusing invalid lock entry $h/.release.lock"; }
        if [ "$allow_lock" != 1 ]; then
          lpid=$(cat "$h/.release.lock/pid" 2>/dev/null || true)
          if [ -z "$lpid" ] || kill -0 "$lpid" 2>/dev/null; then
            IFS=$old_ifs; set +f
            die "another release publish is running in $h (pid ${lpid:-?})"
          fi
        fi
        ;;
      *)
        IFS=$old_ifs; set +f
        die "refusing foreign destination $h (unexpected entry: $entry)"
        ;;
    esac
  done
  IFS=$old_ifs
  set +f

  if [ -e "$h/releases" ] || [ -L "$h/releases" ]; then
    [ ! -L "$h/releases" ] && [ -d "$h/releases" ] || die "refusing invalid $h/releases (must be a real directory)"
  fi

  if [ -e "$h/current" ] || [ -L "$h/current" ]; then
    [ -L "$h/current" ] || die "refusing to replace non-symlink $h/current"
    cur=$(readlink "$h/current") || die "cannot read symlink $h/current"
    case "$cur" in
      releases/*)
        cur_id=${cur#releases/}
        valid_id "$cur_id" || die "refusing untrusted symlink $h/current -> $cur"
        ;;
      *)
        die "refusing untrusted symlink $h/current -> $cur"
        ;;
    esac
    [ ! -L "$h/$cur" ] || die "refusing untrusted symlink target $h/$cur"
    if [ -e "$h/$cur" ]; then
      [ -d "$h/$cur" ] || die "refusing non-directory target $h/$cur"
    fi
  fi
}

validate_staged_binaries() { # stage smoke_dir version
  st=$1 sm=$2 ver=$3
  mkdir -p "$sm" || die "cannot create smoke dir"

  # 1. Validate staged sdk/bin/ok-embed.
  printf 'ok-release-probe\n' > "$sm/hi.txt"
  "$st/sdk/bin/ok-embed" "/hi.txt=$sm/hi.txt" > "$sm/assets.h" || die "staged sdk/bin/ok-embed failed"
  grep -q '"/hi.txt"' "$sm/assets.h" || die "staged sdk/bin/ok-embed produced unexpected output"

  # 2. Validate staged sdk/include/ok/*.h + sdk/lib/libokcore.a natively.
  cat > "$sm/sdk_probe.c" <<'EOF'
#include <stdio.h>
#include <string.h>
#include "ok/ok.h"
#include "ok/jobs.h"
#include "ok/http.h"
#include "ok/front.h"
int main(void) {
    const char *v = ok_version();
    if (!v || strcmp(v, OK_VERSION) != 0) return 1;
    puts(v);
    return 0;
}
EOF
  $CC -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Wall -Wextra -Wpedantic \
    -I"$st/sdk/include" "$sm/sdk_probe.c" "$st/sdk/lib/libokcore.a" $LDFLAGS -o "$sm/sdk_probe" $LDLIBS ||
    die "failed to compile/link native smoke test against staged sdk/"
  got_ver=$("$sm/sdk_probe") || die "native sdk_probe binary failed to run"
  [ "$got_ver" = "$ver" ] || die "sdk_probe reported '$got_ver', expected '$ver'"

  # 3. Validate staged bin/ok and bin/ok-opt (check, header, emit, compile, run)
  #    and verify reusable .ok declaration modules parse and generate headers.
  cat > "$sm/probe.ok" <<'EOF'
record Pair { a: Int, b: Bool }

fn add_one(x: Int) -> Int {
    return x + 1;
}

fn probe(x: Int, flag: Bool) -> Int {
    let p = Pair { a: add_one(x), b: flag };
    if p.b { return p.a * 2; }
    return p.a;
}
EOF
  for tool in ok ok-opt; do
    "$st/bin/$tool" check "$sm/probe.ok" >/dev/null || die "staged bin/$tool check failed"
    "$st/bin/$tool" header "$sm/probe.ok" > "$sm/${tool}.h" || die "staged bin/$tool header failed"
    grep -q 'ok_fn_probe' "$sm/${tool}.h" || die "staged bin/$tool header missing ok_fn_probe"
    "$st/bin/$tool" emit "$sm/probe.ok" > "$sm/${tool}.c" || die "staged bin/$tool emit failed"
    $CC -std=c11 -O2 -Wall -Wextra -Wpedantic $LDFLAGS "$sm/${tool}.c" -o "$sm/run_${tool}" $LDLIBS ||
      die "C compilation of staged bin/$tool output failed"
    [ "$("$sm/run_${tool}" 20 true)" = "42" ] || die "staged bin/$tool runtime check (true) failed"
    [ "$("$sm/run_${tool}" 20 false)" = "21" ] || die "staged bin/$tool runtime check (false) failed"

    "$st/bin/$tool" check "$st/oklang/platform/ok_plat.ok" >/dev/null ||
      die "staged bin/$tool failed to check oklang/platform/ok_plat.ok"
    "$st/bin/$tool" header "$st/oklang/platform/ok_plat.ok" > "$sm/${tool}_plat.h" ||
      die "staged bin/$tool failed to emit header for oklang/platform/ok_plat.ok"
    "$st/bin/$tool" check "$st/oklang/okcore/okcore.ok" >/dev/null ||
      die "staged bin/$tool failed to check oklang/okcore/okcore.ok"
    "$st/bin/$tool" header "$st/oklang/okcore/okcore.ok" > "$sm/${tool}_okcore.h" ||
      die "staged bin/$tool failed to emit header for oklang/okcore/okcore.ok"
  done
}

atomic_switch_link() { # scratch_dir rel_target link_path
  scratch=$1 target=$2 link=$3
  dir=$(dirname "$link")
  tmp_link="$dir/.current.tmp.$$"
  rm -f "$tmp_link"
  ln -s "$target" "$tmp_link" || die "cannot create temporary symlink $tmp_link"

  # Probe non-dereferencing atomic rename flag in scratch: GNU mv -T vs BSD/macOS mv -h.
  p="$scratch/mvprobe"
  mv_flag=""
  rm -rf "$p"
  if mkdir -p "$p/d1" "$p/d2" && ln -s d1 "$p/cur" && ln -s d2 "$p/new" &&
     mv -Tf "$p/new" "$p/cur" 2>/dev/null &&
     [ -L "$p/cur" ] && [ "$(readlink "$p/cur")" = "d2" ] &&
     [ ! -e "$p/d1/new" ] && [ ! -L "$p/d1/new" ]; then
    mv_flag="-Tf"
  else
    rm -rf "$p"
    if mkdir -p "$p/d1" "$p/d2" && ln -s d1 "$p/cur" && ln -s d2 "$p/new" &&
       mv -hf "$p/new" "$p/cur" 2>/dev/null &&
       [ -L "$p/cur" ] && [ "$(readlink "$p/cur")" = "d2" ] &&
       [ ! -e "$p/d1/new" ] && [ ! -L "$p/d1/new" ]; then
      mv_flag="-hf"
    fi
  fi
  rm -rf "$p"

  if [ -n "$mv_flag" ]; then
    mv "$mv_flag" "$tmp_link" "$link" || { rm -f "$tmp_link"; die "cannot atomically switch $link -> $target"; }
  else
    cat > "$scratch/ok_rename.c" <<'EOF'
#include <stdio.h>
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    if (rename(argv[1], argv[2]) != 0) { perror("rename"); return 1; }
    return 0;
}
EOF
    $CC -std=c11 "$scratch/ok_rename.c" -o "$scratch/ok_rename" ||
      { rm -f "$tmp_link"; die "cannot build atomic rename helper"; }
    "$scratch/ok_rename" "$tmp_link" "$link" ||
      { rm -f "$tmp_link"; die "cannot atomically switch $link -> $target"; }
  fi

  [ -L "$link" ] && [ "$(readlink "$link")" = "$target" ] || die "symlink switch check failed for $link"
}

publish() {
  [ $# -eq 1 ] || die "usage: release.sh publish VERSION"
  version=$1
  CC=${CC:-cc}
  OKLANG_CFLAGS=${OKLANG_CFLAGS:--std=c11 -O2 -Wall -Wextra -Wpedantic}
  LDFLAGS=${LDFLAGS:-}
  LDLIBS=${LDLIBS:-}

  hv=$(sed -n 's/^#define OK_VERSION "\([^"]*\)".*/\1/p' include/ok/ok.h 2>/dev/null || true)
  [ -n "$hv" ] || die "no #define OK_VERSION in include/ok/ok.h"
  [ "$version" = "$hv" ] || die "VERSION=$version does not match OK_VERSION $hv in include/ok/ok.h"

  if [ "${OKCORE_HOME+x}" = x ]; then
    raw_home=$OKCORE_HOME
  elif [ -n "${HOME:-}" ]; then
    raw_home="$HOME/.local/share/okcore"
  else
    raw_home=""
  fi
  home=$(validate_home_path "$raw_home")

  custom_id=${RELEASE_ID:-}
  if [ -n "$custom_id" ]; then
    valid_id "$custom_id" || die "invalid RELEASE_ID: $custom_id"
  fi

  # Validate destination safety read-only before doing any staging work.
  validate_home_state "$home" 0

  # Verify required repository inputs exist before staging.
  for f in tools/sdk.sh LICENSE build/libokcore.a build/ok-embed \
           oklang/LICENSE oklang/GUIDE.md oklang/src/ok.c; do
    [ -f "$f" ] || die "missing repository input: $f"
  done
  for f in $PLATFORM_FILES; do
    [ -f "oklang/platform/$f" ] || die "missing repository input: oklang/platform/$f"
  done
  for f in $OKCORE_ADAPTER_FILES; do
    [ -f "oklang/okcore/$f" ] || die "missing repository input: oklang/okcore/$f"
  done

  tmp=$(mktemp -d "${TMPDIR:-/tmp}/okrelease.XXXXXX") || die "cannot create temp dir"
  lock="" locked=0 pub_stage="" marker_tmp="" link_tmp=""
  cleanup() {
    rm -rf "$tmp"
    [ -n "$pub_stage" ] && rm -rf "$pub_stage"
    [ -n "$marker_tmp" ] && rm -f "$marker_tmp"
    [ -n "$link_tmp" ] && rm -f "$link_tmp"
    if [ "$locked" = 1 ] && [ -n "$lock" ]; then rm -rf "$lock"; fi
  }
  trap cleanup EXIT
  trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM

  stage="$tmp/stage"
  mkdir -p "$stage/bin" "$stage/oklang/src" "$stage/oklang/platform" "$stage/oklang/okcore"

  # 1. Stage fresh native SDK (exact `make sdk` layout, unchanged).
  sh tools/sdk.sh stage "$stage/sdk" "$version" >/dev/null || die "failed to stage sdk/"
  hash_file "$stage/sdk/SHA256SUMS" "$stage/sdk.sha256" || die "failed to compute sdk.sha256"
  sdk_sha=$(cat "$stage/sdk.sha256")

  # 2. Build fresh native OkLang compilers (ok and ok-opt) directly from source.
  $CC $OKLANG_CFLAGS $LDFLAGS -o "$stage/bin/ok" oklang/src/ok.c $LDLIBS ||
    die "failed to build native bin/ok"
  $CC $OKLANG_CFLAGS -DOKLANG_OPTIMIZE $LDFLAGS -o "$stage/bin/ok-opt" oklang/src/ok.c $LDLIBS ||
    die "failed to build native bin/ok-opt"

  # 3. Copy reusable OkLang sources, guide, adapters, and licenses.
  cp oklang/src/ok.c "$stage/oklang/src/ok.c"
  cp oklang/GUIDE.md "$stage/oklang/GUIDE.md"
  cp oklang/LICENSE "$stage/oklang/LICENSE"
  for f in $PLATFORM_FILES; do
    cp "oklang/platform/$f" "$stage/oklang/platform/$f"
  done
  for f in $OKCORE_ADAPTER_FILES; do
    cp "oklang/okcore/$f" "$stage/oklang/okcore/$f"
  done
  cp LICENSE "$stage/LICENSE"

  os_name=$(uname -s)
  arch_name=$(uname -m)
  host_name=$(uname -sm)
  oklang_ver=$(sed -n '1s/^# OkLang guide (v\([^)]*\)).*/\1/p' oklang/GUIDE.md 2>/dev/null || true)
  [ -n "$oklang_ver" ] || oklang_ver="unknown"

  printf '%s\n' "$version" > "$stage/VERSION"
  printf '%s\n' "$host_name" > "$stage/HOST"

  find "$stage" -type f -exec chmod 644 {} +
  chmod 755 "$stage/bin/ok" "$stage/bin/ok-opt" "$stage/sdk/bin/ok-embed" "$stage/sdk/bin/ok-sdk"

  # 4. Derive content-addressed versioned release ID (unless RELEASE_ID pinned).
  if [ -n "$custom_id" ]; then
    id=$custom_id
  else
    sums "$stage" "$tmp/payload.sums" || die "failed to hash staged payload"
    hash_file "$tmp/payload.sums" "$tmp/payload.sha256" || die "failed to derive release content hash"
    short12=$(cut -c1-12 "$tmp/payload.sha256")
    os_slug=$(slugify "$os_name")
    arch_slug=$(slugify "$arch_name")
    id="${version}-${os_slug}-${arch_slug}-${short12}"
    valid_id "$id" || die "derived invalid release id: $id"
  fi

  cat > "$stage/RELEASE" <<EOF
release_id=$id
okcore_version=$version
oklang_version=$oklang_ver
os=$os_name
arch=$arch_name
host=$host_name
sdk_sha256=$sdk_sha
EOF
  chmod 644 "$stage/RELEASE"

  # 5. Write release-wide SHA256SUMS and verify manifest + native binaries before touching OKCORE_HOME.
  sums "$stage" "$tmp/release.sums" || die "failed to compute release SHA256SUMS"
  mv "$tmp/release.sums" "$stage/SHA256SUMS"
  chmod 644 "$stage/SHA256SUMS"

  verify_release "$stage" >/dev/null
  validate_staged_binaries "$stage" "$tmp/smoke" "$version"

  # 6. Initialize/lock OKCORE_HOME, publish immutable releases/<id>, and atomically switch current.
  if [ ! -e "$home" ]; then
    [ ! -L "$home" ] || die "refusing symlink OKCORE_HOME: $home"
    mkdir -p "$home" || die "cannot create OKCORE_HOME: $home"
    [ ! -L "$home" ] && [ -d "$home" ] || die "OKCORE_HOME is not a real directory: $home"
  fi
  validate_home_state "$home" 1

  lock="$home/.release.lock"
  for try in 1 2; do
    if mkdir "$lock" 2>/dev/null; then
      locked=1
      printf '%s\n' "$$" > "$lock/pid"
      break
    fi
    pid=$(cat "$lock/pid" 2>/dev/null || true)
    if [ "$try" = 1 ] && [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then
      echo "ok-release: removing stale lock of dead pid $pid" >&2
      rm -rf "$lock"
      continue
    fi
    die "another release publish is running in $home (pid ${pid:-?})"
  done

  validate_home_state "$home" 1

  if [ ! -f "$home/.okcore-home" ]; then
    marker_tmp="$home/.okcore-home.tmp.$$"
    printf '%s\n' "$HOME_MARKER" > "$marker_tmp"
    chmod 644 "$marker_tmp"
    mv -f "$marker_tmp" "$home/.okcore-home"
    marker_tmp=""
  fi

  [ ! -L "$home/releases" ] || die "refusing symlink $home/releases"
  mkdir -p "$home/releases" || die "cannot create $home/releases"

  dest="$home/releases/$id"
  [ ! -L "$dest" ] || die "refusing symlink at $dest"

  reused=0
  if [ -e "$dest" ]; then
    [ -d "$dest" ] || die "refusing non-directory at $dest"
    if (verify_release "$dest") >/dev/null 2>&1 && cmp -s "$stage/SHA256SUMS" "$dest/SHA256SUMS"; then
      reused=1
    else
      die "release $dest already exists with different or invalid contents; refusing to overwrite immutable release"
    fi
  else
    pub_stage="$home/releases/.staging.$$"
    rm -rf "$pub_stage"
    cp -pR "$stage" "$pub_stage" || die "failed to copy staged release into $home/releases"
    verify_release "$pub_stage" >/dev/null || die "copied staging release failed verification"
    cmp -s "$stage/SHA256SUMS" "$pub_stage/SHA256SUMS" || die "copied staging manifest mismatch"
    [ ! -e "$dest" ] && [ ! -L "$dest" ] || die "$dest appeared during staging; refusing to overwrite"
    mv "$pub_stage" "$dest" || die "cannot move $pub_stage to $dest"
    pub_stage=""
  fi

  link_tmp="$home/.current.tmp.$$"
  atomic_switch_link "$tmp" "releases/$id" "$home/current"
  link_tmp=""

  verify_release "$home/current" >/dev/null
  nfiles=$(wc -l < "$dest/SHA256SUMS" | tr -d ' ')
  if [ "$reused" = 1 ]; then
    echo "ok-release: verified existing $id -> $home/current (version $version, host $host_name, $nfiles files)"
  else
    echo "ok-release: published $id -> $home/current (version $version, host $host_name, $nfiles files)"
  fi
}

cmd=${1:-}; [ $# -gt 0 ] && shift
case "$cmd" in
  publish) publish "$@" ;;
  verify)
    target=${1:-}
    if [ -z "$target" ]; then
      if [ -n "${OKCORE_RELEASE:-}" ]; then target=$OKCORE_RELEASE
      elif [ -n "${OKCORE_HOME:-}" ]; then target="$OKCORE_HOME/current"
      elif [ -n "${HOME:-}" ]; then target="$HOME/.local/share/okcore/current"
      fi
    fi
    verify_release "$target"
    ;;
  *)
    echo "usage: release.sh publish VERSION | release.sh verify [DIR]" >&2
    exit 2
    ;;
esac
