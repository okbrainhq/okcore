#!/bin/sh
# Black-box test of the hello demo over real loopback HTTP.
#
#   sh tests/test_hello.sh build/hello
#
# Needs POSIX sh + curl ($CURL, default curl). Expects the version from
# include/ok/ok.h (OK_VERSION) in API replies. Compares embedded assets with
# the source files of this checkout (examples/hello/{index.html,app.js,app.css},
# web/{ok.css,ok.js}), found relative to this script.
# Only talks to the hello instances it starts; kills them and removes its
# temp dir (next to the binary) on exit.
set -u

HELLO=${1:?usage: sh tests/test_hello.sh path/to/hello}
CURL=${CURL:-curl}
ROOT=$(cd "$(dirname "$0")/.." && pwd) || exit 2
[ -x "$HELLO" ] || { echo "not executable: $HELLO" >&2; exit 2; }
command -v "$CURL" >/dev/null 2>&1 || { echo "curl is required (CURL=$CURL)" >&2; exit 2; }

WORK=$(mktemp -d "$(dirname "$HELLO")/test_hello.XXXXXX") || exit 2
PIDS=
cleanup() {
    for p in $PIDS; do kill "$p" 2>/dev/null; done
    for p in $PIDS; do wait "$p" 2>/dev/null; done
    rm -rf "$WORK"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "ok - $1"; }
no() { FAIL=$((FAIL + 1)); echo "not ok - $1"; [ $# -lt 2 ] || echo "#   $2"; }

c() { "$CURL" -q -sS --noproxy '*' --max-time 5 "$@"; }

# req URL-PATH [curl args...]: sets CODE, $WORK/body, $WORK/hdr
req() {
    p=$1
    shift
    CODE=$(c -o "$WORK/body" -D "$WORK/hdr" -w '%{http_code}' "$@" "$BASE$p" 2>"$WORK/cerr") || :
    [ -n "$CODE" ] || CODE=000
}

# expect NAME CODE BODY URL-PATH [curl args...]
expect() {
    name=$1 code=$2 body=$3
    shift 3
    req "$@"
    got=$(cat "$WORK/body" 2>/dev/null)
    if [ "$CODE" = "$code" ] && [ "$got" = "$body" ]; then ok "$name"; else no "$name" "got $CODE $got"; fi
}

has_header() { tr -d '\r' <"$WORK/hdr" | grep -qi "^$1\$"; }

wait_exit() { # PID SECONDS*10 -> 0 if exited in time
    n=0
    while kill -0 "$1" 2>/dev/null; do
        n=$((n + 1))
        [ "$n" -le "$2" ] || return 1
        sleep 0.1
    done
    return 0
}

# start [args...]: sets PID, LINE, BASE, PORT
start() {
    : >"$WORK/out"
    "$HELLO" "$@" >"$WORK/out" 2>"$WORK/err" &
    PID=$!
    PIDS="$PIDS $PID"
    n=0
    while [ "$(($(wc -l <"$WORK/out")))" -lt 1 ] && kill -0 "$PID" 2>/dev/null && [ "$n" -lt 50 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    LINE=$(head -n 1 "$WORK/out")
    PORT=${LINE#http://127.0.0.1:}
    PORT=${PORT%/}
    BASE=${LINE%/}
}

# ---------------------------------------------------------------- startup
start
if printf '%s\n' "$LINE" | grep -Eq '^http://127\.0\.0\.1:[1-9][0-9]{0,4}/$' &&
    [ "$(($(wc -l <"$WORK/out")))" -eq 1 ] && [ "$(cat "$WORK/out")" = "$LINE" ]; then
    ok "first stdout line is exactly the URL"
else
    no "first stdout line is exactly the URL" "got: $(cat "$WORK/out")"
    exit 1
fi

# ---------------------------------------------------------------- API
# Expected version: the single literal in include/ok/ok.h (0.3.0 at the time of writing).
VER=$(sed -n 's/^#define OK_VERSION "\([^"]*\)".*/\1/p' "$ROOT/include/ok/ok.h")
[ -n "$VER" ] || { echo "no OK_VERSION in $ROOT/include/ok/ok.h" >&2; exit 2; }
V="\"version\":\"$VER\""
expect "status" 200 "{\"ok\":true,$V}" /api/status
has_header 'Content-Type: application/json' && ok "status content-type" || no "status content-type"
has_header 'Connection: close' && ok "connection: close" || no "connection: close"
expect "hello default" 200 "{\"message\":\"Hello, World!\",$V}" /api/hello
expect "hello empty -> World" 200 "{\"message\":\"Hello, World!\",$V}" "/api/hello?name="
expect "hello name" 200 "{\"message\":\"Hello, Ada!\",$V}" "/api/hello?name=Ada"
expect "hello plus is space" 200 "{\"message\":\"Hello, Ada Lovelace!\",$V}" "/api/hello?name=Ada+Lovelace"
expect "hello %20" 200 "{\"message\":\"Hello, Ada Lovelace!\",$V}" "/api/hello?x=1&name=Ada%20Lovelace"
expect "hello UTF-8" 200 "{\"message\":\"Hello, $(printf 'J\303\274rgen')!\",$V}" "/api/hello?name=J%C3%BCrgen"
expect "hello escaping" 200 "{\"message\":\"Hello, \\\"\\u003cb\\u003e\\\\\\n!\",$V}" \
    "/api/hello?name=%22%3Cb%3E%5C%0A"

A80=$(printf '%080d' 0 | tr 0 a)
U40=$(printf '%040d' 0 | sed 's/0/%C3%BC/g')
expect "80 ASCII bytes ok" 200 "{\"message\":\"Hello, $A80!\",$V}" "/api/hello?name=$A80"
expect "81 bytes too long" 400 '{"error":"name too long"}' "/api/hello?name=${A80}a"
req "/api/hello?name=$U40"
[ "$CODE" = 200 ] && ok "80 UTF-8 bytes (40 chars) ok" || no "80 UTF-8 bytes ok" "$CODE"
expect "82 UTF-8 bytes too long" 400 '{"error":"name too long"}' "/api/hello?name=${U40}%C3%BC"
for q in %ZZ %FF %C0%AF %ED%A0%80 a%00b a% %C3 "x&name=y"; do
    expect "invalid name $q" 400 '{"error":"invalid name"}' "/api/hello?name=$q"
done

req /api/status -I # curl -I writes the headers as "body"; anything more is a body
[ "$CODE" = 200 ] && cmp -s "$WORK/body" "$WORK/hdr" && has_header 'Content-Length: 29' &&
    ok "HEAD: headers only" || no "HEAD: headers only" "$CODE"

# ---------------------------------------------------------------- assets
asset() { # URL-PATH FILE MIME-PREFIX
    req "$1"
    if [ "$CODE" = 200 ] && cmp -s "$WORK/body" "$2" &&
        tr -d '\r' <"$WORK/hdr" | grep -qi "^content-type: $3"; then
        ok "asset $1"
    else
        no "asset $1" "code $CODE, file $2"
    fi
}
asset / "$ROOT/examples/hello/index.html" text/html
asset /index.html "$ROOT/examples/hello/index.html" text/html
asset /app.js "$ROOT/examples/hello/app.js" text/javascript
asset /app.css "$ROOT/examples/hello/app.css" text/css
asset /ok/ok.css "$ROOT/web/ok.css" text/css
asset /ok/ok.js "$ROOT/web/ok.js" text/javascript

# ---------------------------------------------------------------- errors
expect "unknown path 404" 404 '{"error":"not found"}' /missing
expect "traversal-ish path 404" 404 '{"error":"not found"}' /ok/../index.html --path-as-is
expect "POST 405" 405 '{"error":"method not allowed"}' /api/status -X POST
has_header 'Allow: GET, HEAD' && ok "405 Allow header" || no "405 Allow header"
expect "foreign Host 403" 403 '{"error":"forbidden"}' /api/status -H 'Host: evil.example'
expect "Host other port 403" 403 '{"error":"forbidden"}' /api/status -H 'Host: 127.0.0.1:1'
expect "foreign Origin 403" 403 '{"error":"forbidden"}' /api/status -H 'Origin: http://evil.example'
expect "same Origin ok" 200 "{\"ok\":true,$V}" /api/status -H "Origin: $BASE"
expect "localhost Host ok" 200 "{\"ok\":true,$V}" /api/status -H "Host: localhost:$PORT"
expect "HTTP/1.0 505" 505 '{"error":"http version not supported"}' /api/status --http1.0
expect "request body 400" 400 '{"error":"bad request"}' /api/status -X GET --data-binary x

# ---------------------------------------------------------------- concurrency
i=0
CP=
while [ $i -lt 20 ]; do
    c -o "$WORK/par.$i" "$BASE/api/hello?name=p$i" &
    CP="$CP $!"
    i=$((i + 1))
done
for p in $CP; do wait "$p"; done
i=0
bad=0
while [ $i -lt 20 ]; do
    [ "$(cat "$WORK/par.$i" 2>/dev/null)" = "{\"message\":\"Hello, p$i!\",$V}" ] || bad=1
    i=$((i + 1))
done
[ $bad = 0 ] && ok "20 parallel requests" || no "20 parallel requests"

# ---------------------------------------------------------------- shutdown
IDLE=
if "$CURL" -q -V 2>/dev/null | grep -qi 'protocols:.*telnet'; then
    printf 'GET / HT' >"$WORK/partial"
    "$CURL" -q -s --noproxy '*' --max-time 10 "telnet://127.0.0.1:$PORT" <"$WORK/partial" >/dev/null 2>&1 &
    IDLE=$!
    PIDS="$PIDS $IDLE"
    sleep 0.3
fi
kill -TERM "$PID"
if wait_exit "$PID" 20; then
    wait "$PID"
    st=$?
    [ $st -eq 0 ] && ok "SIGTERM exits 0${IDLE:+ with a stalled client}" || no "SIGTERM exits 0" "status $st"
else
    no "SIGTERM exits within 2s"
fi
if [ -n "$IDLE" ]; then
    wait_exit "$IDLE" 20 && ok "stalled client disconnected" || no "stalled client disconnected"
else
    echo "# skip stalled-client check (curl lacks telnet)"
fi
[ "$(cat "$WORK/out")" = "$LINE" ] && ok "no other stdout output" || no "no other stdout output"
[ ! -s "$WORK/err" ] && ok "no stderr output" || no "no stderr output" "$(cat "$WORK/err")"
c "$BASE/api/status" >/dev/null 2>&1 && no "port closed after exit" || ok "port closed after exit"

# ---------------------------------------------------------------- --port
OLD=$LINE
start --port "$PORT"
if [ "$LINE" = "$OLD" ]; then ok "--port N binds N"; else no "--port N binds N" "got '$LINE'"; fi
FIRST=$PID
"$HELLO" --port "$PORT" >"$WORK/out2" 2>/dev/null
st=$?
[ $st -ne 0 ] && [ ! -s "$WORK/out2" ] && ok "port in use fails without URL" || no "port in use fails" "status $st"
expect "--port server works" 200 "{\"ok\":true,$V}" /api/status
kill -INT "$FIRST"
if wait_exit "$FIRST" 20; then
    wait "$FIRST"
    st=$?
    [ $st -eq 0 ] && ok "SIGINT exits 0" || no "SIGINT exits 0" "status $st"
else
    no "SIGINT exits within 2s"
fi

for args in "--port" "--port abc" "--port 65536" "--port -1" "--port 1x" "--bogus" "extra"; do
    # shellcheck disable=SC2086
    "$HELLO" $args >"$WORK/out3" 2>/dev/null
    st=$?
    [ $st -eq 2 ] && [ ! -s "$WORK/out3" ] && ok "bad args '$args' -> exit 2" || no "bad args '$args'" "status $st"
done

echo "# $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
