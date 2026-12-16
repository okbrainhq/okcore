#!/bin/sh
# OkCore SDK helper. In the repo it stages the SDK; inside the SDK it ships as
# bin/ok-sdk for integrity checks and offline copies.
#   sh tools/sdk.sh stage OUT VERSION  (repo root, via `make sdk`)
#   sh bin/ok-sdk verify [DIR]         DIR/SHA256SUMS must list exactly DIR's files
#   sh bin/ok-sdk fetch SRC DEST       copy a local SDK dir (offline) and verify it
set -eu

if command -v sha256sum >/dev/null 2>&1; then HASH=sha256sum
elif command -v shasum >/dev/null 2>&1; then HASH="shasum -a 256"
elif command -v sha256 >/dev/null 2>&1; then HASH="sha256 -r"
else echo "ok-sdk: need sha256sum, shasum or sha256" >&2; exit 2; fi

die() { echo "ok-sdk: $*" >&2; exit 1; }

sums() { # dir -> "hash  path" for every file except SHA256SUMS and build/
  (cd "$1" && find . -path ./build -prune -o -type f ! -path ./SHA256SUMS -exec $HASH {} +) |
    awk '{ h = $1; p = $0; sub(/^[^ ]+ [ *]?/, "", p); sub(/^\.\//, "", p); print h "  " p }' |
    LC_ALL=C sort -k2
}

verify() {
  d=${1:-.}
  [ -f "$d/SHA256SUMS" ] || die "$d: missing SHA256SUMS"
  [ -f "$d/VERSION" ] || die "$d: missing VERSION"
  vt=$(mktemp "${TMPDIR:-/tmp}/oksdk.XXXXXX")
  sums "$d" > "$vt" || { rm -f "$vt"; die "$d: cannot hash files"; }
  if cmp -s "$vt" "$d/SHA256SUMS"; then rm -f "$vt"; echo "ok-sdk: $d verified (version $(cat "$d/VERSION"))"; return 0; fi
  awk 'NR == FNR { want[$2] = $1; next } { have[$2] = $1 }
    END { for (p in want) if (!(p in have)) print "  missing: " p; else if (want[p] != have[p]) print "  modified: " p
          for (p in have) if (!(p in want)) print "  unlisted: " p }' "$d/SHA256SUMS" "$vt" >&2
  rm -f "$vt"; die "$d: does not match SHA256SUMS"
}

fetch() {
  [ $# -eq 2 ] || die "usage: ok-sdk fetch SRC DEST"
  src=$1 dest=$2
  [ -e "$dest" ] && die "$dest already exists"
  (verify "$src") >/dev/null || exit 1
  part="$dest.partial.$$"
  mkdir -p "$part"
  # Copy exactly the manifest (skips consumer build/ output and strays).
  { echo "x  SHA256SUMS"; cat "$src/SHA256SUMS"; } | while read -r _ p; do
    case $p in */*) mkdir -p "$part/${p%/*}";; esac
    cp "$src/$p" "$part/$p" || exit 1
  done || { rm -rf "$part"; die "copy failed"; }
  (verify "$part") >/dev/null || { rm -rf "$part"; die "copy did not verify"; }
  mv "$part" "$dest"
  echo "ok-sdk: fetched $src -> $dest (version $(cat "$dest/VERSION"))"
}

stage() {
  [ $# -eq 2 ] || die "usage: sdk.sh stage OUT VERSION"
  out=$1 version=$2 t="$1.tmp"
  rm -rf "$t"
  mkdir -p "$t/include/ok" "$t/lib" "$t/bin" "$t/web" "$t/examples/hello"
  cp include/ok/*.h "$t/include/ok/"
  cp build/libokcore.a "$t/lib/"
  cp build/ok-embed "$t/bin/"
  cp tools/sdk.sh "$t/bin/ok-sdk"
  for f in web/* examples/hello/*; do [ -f "$f" ] && cp "$f" "$t/$f"; done
  cp LICENSE "$t/"
  echo "$version" > "$t/VERSION"
  sdk_makefile > "$t/Makefile"
  sdk_readme "$version" > "$t/README.md"
  find "$t" -type f -exec chmod 644 {} +
  chmod 755 "$t/bin/ok-embed" "$t/bin/ok-sdk"
  sums "$t" > "$t/SHA256SUMS"
  verify "$t" >/dev/null
  rm -rf "$out"; mv "$t" "$out"
  echo "ok-sdk: staged $out (version $version, $(wc -l < "$out/SHA256SUMS" | tr -d ' ') files)"
}

sdk_makefile() { cat <<'EOF'
# OkCore SDK: builds and runs examples/hello using only files in this directory.
#   make | make run [PORT=N] | make verify | make fetch DEST=dir | make clean
CFLAGS   ?= -O2
OK_CFLAGS = -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude -Ibuild -Wall -Wextra -Wpedantic
EX        = examples/hello
ASSETS    = /index.html=$(EX)/index.html /app.js=$(EX)/app.js /app.css=$(EX)/app.css \
            /ok/ok.css=web/ok.css /ok/ok.js=web/ok.js

all: build/hello

build/assets.h: bin/ok-embed $(EX)/index.html $(EX)/app.js $(EX)/app.css web/ok.css web/ok.js
	@mkdir -p build
	bin/ok-embed $(ASSETS) > $@.tmp || { rm -f $@.tmp; exit 1; }
	@mv -f $@.tmp $@

build/hello: build/assets.h lib/libokcore.a $(wildcard $(EX)/*.c $(EX)/*.h include/ok/*.h)
	$(CC) $(OK_CFLAGS) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(wildcard $(EX)/*.c) lib/libokcore.a $(LDLIBS)

run: build/hello
	build/hello $(if $(PORT),--port $(PORT))

verify:
	@sh bin/ok-sdk verify .

fetch:
	@test -n "$(DEST)" || { echo "usage: make fetch DEST=dir" >&2; exit 2; }
	@sh bin/ok-sdk fetch . "$(DEST)"

clean:
	rm -rf build

.PHONY: all run verify fetch clean
.DELETE_ON_ERROR:
EOF
}

sdk_readme() { cat <<EOF
# OkCore SDK $1

Self-contained, offline. Built for one host (lib/ and bin/ are native binaries).

    make              # build build/hello from examples/hello using only this dir
    make run PORT=8080
    make verify       # check SHA256SUMS against every file (build/ excluded)
    make fetch DEST=/path/to/vendor/okcore-sdk   # verified offline copy

Your own app: compile with
\`-std=c11 -D_POSIX_C_SOURCE=200809L -I<sdk>/include\` and link \`<sdk>/lib/libokcore.a\`.
Embed web assets with \`<sdk>/bin/ok-embed /path=file ... > assets.h\`.

Layout: include/ok/*.h, lib/libokcore.a, bin/ok-embed, bin/ok-sdk, web/,
examples/hello/, Makefile, LICENSE, VERSION, SHA256SUMS.
EOF
}

cmd=${1:-}; [ $# -gt 0 ] && shift
case $cmd in
  stage) stage "$@" ;;
  verify) verify "${1:-.}" ;;
  fetch) fetch "$@" ;;
  *) echo "usage: ok-sdk verify [DIR] | ok-sdk fetch SRC DEST | sdk.sh stage OUT VERSION" >&2; exit 2 ;;
esac
