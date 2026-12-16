# `ok-compare.mjs` — Loopback C vs Go Benchmark Utility

Offline, dependency-free Linux comparison utility (`tools/ok-compare.mjs`,
staged in the SDK at `<SDK>/bin/ok-compare.mjs`) using Node built-ins only
(`node:http`, no `fetch`, no redirects, fixed host `127.0.0.1`).

## Invocation

```sh
node <SDK>/bin/ok-compare.mjs \
  --c PORT --go PORT --paths FILE \
  [--rounds 6] [--requests 100] [--concurrency 1,4] \
  [--ignore-keys used_bytes,free_bytes,available_bytes] [--disk-admin]
```

Optional bounds: `--timeout-ms 5000` (`50..60000`), `--max-bytes 16777216`
(`1..67108864`), `--max-total-ms 300000` (`500..3600000`).

`--disk-admin` (boolean, off by default; set by OkDisk's comparison script):
sends the fixed header `X-OKDisk-Admin: 1` on **every** request (preflight,
warmup, timed) to **both** loopback servers; reported as `workload.disk_admin`.
It takes no value (`--disk-admin=…` is rejected) and there is no option for
arbitrary headers.

### Validation

- `--c` / `--go`: TCP ports `1..65535` on `127.0.0.1`.
- `--rounds`: `1..1000`, `--requests`: `1..100000`, `--concurrency`: `1..16`
  unique integers in `1..256`; `rounds * requests * len(concurrency) <= 200000`.
- `--paths FILE`: Regular UTF-8 file (`<= 1 MiB`, `1..10000` lines), one
  literal absolute request path per line (starts with `/`, not `//`, visible
  ASCII `<= 2048` bytes, no whitespace/`#`/controls; one trailing newline OK).

## Methodology

1. **New connection per request**: Every request uses `node:http` with
   `agent: false` and `Connection: close` to `127.0.0.1`. Non-`200` responses
   (including `3xx` redirects) fail immediately.
2. **Preflight gate**: Every unique path is fetched from both servers.
   Requires `200`, valid framing (`Content-Length` or `Transfer-Encoding: chunked`),
   non-truncated body within `--max-bytes`, and matching `Content-Type`
   (`application/json` matches `application/json; charset=utf-8`).
   - **JSON** (`application/json`, `*+json`): recursive deep equality with exact
     key sets; only named `--ignore-keys` (default volatile integer space fields
     `used_bytes`, `free_bytes`, `available_bytes`) may differ, and only when
     both servers return non-negative safe integers for that key.
   - **Non-JSON**: exact byte-for-byte binary equality.
3. **Warmup & paired alternating rounds**: Both servers run a short warmup pass,
   then for each concurrency level run paired rounds with the identical path
   sequence (`paths[i % paths.length]`) alternating order (`c/go`, `go/c`, ...).
   Any HTTP/framing/truncation/Content-Type/JSON/limit error aborts immediately.
4. **Output**: Parseable JSON on `stdout` with per-concurrency and per-round
   `requests_per_sec`, `p50_ms`, `p95_ms`, `p99_ms`, `bytes`, `errors`, `ratios`,
   plus overall post-warmup interleaved round `totals`. Exit codes: `0` ok,
   `1` preflight/warmup/timing error (JSON on `stdout`), `2` bad CLI/paths.

## Limitations

- Measures **one new TCP/HTTP connection per request** for both servers (does
  not measure Go HTTP/1.1 keep-alive or connection pooling).
- Preflight proves equality only for the listed loopback GET paths at preflight
  time; it **never claims general API or behavioral parity**.

## Test Suite Selection

`tools/check.sh` runs `tests/test_compare.mjs` inside the `web` suite. Edits to
`tools/ok-compare.mjs` trigger `web` and `sdk` only (never native `unit` or
`http`); edits to `tests/test_compare.mjs` trigger `web` only.
