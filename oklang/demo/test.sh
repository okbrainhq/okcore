#!/bin/sh
set -eu

if [ ! -x ./ok ]; then
    echo "error: run 'sh demo/test.sh' from the oklang/ directory (missing ./ok)" >&2
    exit 1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT INT TERM

./ok check demo/fits.ok
./ok emit demo/fits.ok > "$tmp/fits.c"

cc -std=c11 -Wall -Wextra -Werror -DOK_NO_MAIN -c "$tmp/fits.c" -o "$tmp/fits.o"
cc -std=c11 -Wall -Wextra -Werror -c demo/host.c -o "$tmp/host.o"
cc "$tmp/fits.o" "$tmp/host.o" -o "$tmp/host"

"$tmp/host"
