# OkCore Platform Adapter and App for OkLang (Linux)

First-party, standalone, reusable Linux OkCore platform layer (`okcore.ok`,
`okcore_platform.h`, `okcore_platform.c`) and a real `.ok`-driven OkCore
application (`app.ok` + thin `main.c`) built on OkLang v0.7 (`use`, `host fn`,
`Host`, `while`) and the OkCore 0.6.0 C SDK (`ok/ok.h`, `ok/jobs.h`,
`libokcore.a`).

No OkCore vendor binaries are checked into this directory. Both the OkLang
v0.7 compiler (`OK`, default `../ok`) and the OkCore SDK (`OKCORE_SDK`, default
`../../build/sdk` from root `make sdk`) are pluggable via Make variables.

## Files

- `okcore.ok` — Reusable OkLang v0.7 platform declarations: records
  (`OkQueryInt`, `OkJobStatus`, `OkJobsSummary`), `host fn` declarations, and
  typed constant/helper functions.
- `okcore_platform.h` — Public C11 header for the reusable Linux OkCore adapter.
- `okcore_platform.c` — Reusable Linux C11 adapter bridging `ok_host_okcore_*`
  to OkCore (`ok_app`, `ok_jobs`) with strict scope, lifetime, and re-entry
  enforcement.
- `app.ok` — Real OkLang-driven application (`use okcore;`) implementing
  `app_main`, HTTP route registration and request/response handling, background
  jobs (finite `for` loop + interruptible `while` loop), progress reporting,
  cancellation, status inspection, and graceful shutdown.
- `main.c` — Thin CLI wrapper parsing `--port`, `--workers`, `--port-file`, and
  `--data-root`, `--quiet` and handing lifecycle control to `okcore_platform_run`.
- `inventory.ok` — Example that uses okcore and [`platform/`](../platform/README.md)
  together; see [Memory, lists and files in callbacks](#memory-lists-and-files-in-callbacks).
- `Makefile` — Standalone build and test rules with pluggable `OK`,
  `OKCORE_SDK`, and `BUILD_DIR`.
- `tests/test_scopes.ok`, `tests/test_adapter.c` — Executable C + OkLang
  contract tests covering invalid route/job registration, cross-scope traps
  from `REQ` and `JOB` scopes, re-entry guards, and 404/405/Allow behavior.
- `tests/test_app_trap.ok`, `tests/test_app_trap.c` — Executable test verifying
  that a live `APP -> REQ` scope trap propagates trap 8 and cleanly joins and
  frees initialized background job workers with zero leaks.
- `tests/test_integration.py` — Executable end-to-end Linux loopback test suite
  exercising ephemeral loopback (`127.0.0.1:0`), HTTP routes, invalid routes
  and methods, job lifecycle/progress/failure/cancellation/queue cancellation,
  concurrent requests, inline HTTP mode (`--workers 0`), HTTP graceful
  shutdown, and `SIGTERM` graceful shutdown with active background jobs.

- `tests/test_compose.ok`, `tests/test_compose.py` — End-to-end test of
  `inventory.ok`, and of callbacks that return an error, trap or are cancelled
  while they hold memory, a list, a directory and a file.

## Memory, lists and files in callbacks

`inventory.ok` has `use okcore;` and `use ok_plat;`. Its HTTP route and its
background job run the same scan of the directory `inbox` in the data root:
names in growing memory, their lengths in a dynamic list, each file read and its
lines counted.

```sh
make -C okcore test-compose     # builds and tests against ../../build/sdk (override with OKCORE_SDK=...)

mkdir -p build/data/inbox && printf 'one\ntwo\n' > build/data/inbox/a.txt
build/okcore/inventory-app --port 8080 --data-root build/data  # Ctrl-C stops it
```

```sh
curl http://127.0.0.1:8080/inventory                           # {"files":1,"bytes":8,"lines":2}
curl -X POST 'http://127.0.0.1:8080/inventory/job?delay_ms=0'  # {"job_id":1}
curl 'http://127.0.0.1:8080/inventory/job?id=1'                # state, done, total
curl -X POST 'http://127.0.0.1:8080/inventory/job/cancel?id=1' # 409 if it already ended
```

How the two modules share one `Host`:

- **One context, two checks.** Every okcore context starts with platform's
  `ok_plat_bridge`. `okcore_*` functions accept it only with okcore's domain tag
  and the right scope kind, `plat_*` functions only with a live platform host.
  Any other `Host` traps (8).
- **One platform host per callback.** `--data-root` (`data_root` in
  `okcore_platform_config`) turns `plat_*` on; without it they trap. Each
  callback gets its own `ok_plat_host` with its own handles and quotas, so
  callbacks on different threads share only the root directory, which the adapter
  opens once. `.ok` code names files relative to it and cannot leave it.
- **Cleanup is not the callback's task.** After a return, an error, a trap or a
  cancel the adapter frees the memory and lists and closes the files and
  directories. A token kept for a later callback is refused (`-1`).
- **A cancelled job stops.** `plat_is_cancelled` is true and other `plat_*`
  operations return `-11` as soon as the job is cancelled or the app shuts down.
  Requests are not cancelled; they finish before the server stops.

## Fixed Named Typed Callbacks

Every OkLang application built on this platform links statically against three
fixed entry points (no dynamic name lookup, no function values, no raw pointers
exposed to `.ok`):

```
fn app_main(ctx: Host) -> Int
fn okcore_on_route(ctx: Host, route_tag: Int, method: Int) -> Int
fn okcore_on_job(ctx: Host, job_tag: Int, job_id: Int, arg1: Int, arg2: Int) -> Int
```

- Routes and job kinds are registered in `app_main` using positive `Int` tags
  (`okcore_route_register`, `okcore_job_register`).
- Incoming HTTP requests dispatch to `okcore_on_route(ctx, route_tag, method)`.
- Background jobs dispatch on OkCore worker threads to
  `okcore_on_job(ctx, job_tag, job_id, arg1, arg2)`.

## Scope, Lifetime, and Re-entry Safety

- `struct ok_host` is kept strictly incomplete (never defined in any TU).
- Every callback receives a fresh stack-allocated typed context
  (`okcore_app_ctx`, `okcore_req_ctx`, `okcore_job_ctx`) that starts with an
  `ok_plat_bridge`, and is invalidated as soon as the callback returns.
- Every `ok_host_okcore_*` adapter function validates `ctx != NULL`, bridge
  magic, domain tag, `active`, re-entry depth (`<= 1`), and scope kind:
  - `APP` scope: `okcore_jobs_init`, `okcore_job_register`,
    `okcore_route_register`, `okcore_app_serve`, `okcore_app_shutdown`.
  - `APP` or `REQ` scope: `okcore_app_port`, `okcore_app_request_shutdown`,
    `okcore_app_is_stopping`, `okcore_app_request_count`, `okcore_job_start`,
    `okcore_job_cancel`, `okcore_job_status`, `okcore_jobs_summary`.
  - `REQ` scope: `okcore_req_*`, `okcore_res_*`.
  - `JOB` scope: `okcore_job_is_cancelled`, `okcore_job_report_progress`,
    `okcore_job_wait_ms`.
- Scope/lifetime/re-entry violations return nonzero adapter status so OkLang
  propagates trap `8` without crashing the host or leaking resources.
- Ordinary operational errors (invalid route path, duplicate route/job tag,
  missing/invalid query parameter, unknown job id, already-finished job cancel,
  full job queue, stopping state) return negative `OKCORE_ERR_*` `Int` codes or
  typed records with adapter status `0` (no trap).
- Request JSON fields are built inside a bounded stack buffer owned by
  `okcore_req_ctx`; no borrowed `ok_request *`, `ok_response *`, or `ok_job *`
  pointers ever escape their callback stack frame.

## Sample App Endpoints (`app.ok`)

- `GET /health` (`HEAD` supported automatically) — JSON health summary (bound
  port, request count, stopping flag, job counters) + `X-OkLang-App` header.
- `GET /api/info?name=...&count=...&verbose=true` — Query/header inspection and
  validated JSON response + `X-OkLang-Route` header.
- `GET /api/jobs` — Canonical OkCore jobs list JSON (`ok_jobs_json(jobs, 0)`).
- `GET /api/jobs/status?id=N` — Structured `.ok` status JSON including computed
  completion `percent`.
- `GET /api/jobs/raw?id=N` — Canonical OkCore single-job JSON.
- `POST /api/jobs/start?kind=compute|wait|fail&steps=N&delay_ms=M` — Starts a
  registered background job (`202` with `job_id`).
- `POST /api/jobs/cancel?id=N` — Cooperatively cancels a queued or running job
  (`200`, `404` unknown, `409` already finished).
- `POST /api/shutdown` — Triggers graceful server drain and job shutdown (`202`).

## Build and Test

From the repository root, run `make oklang` or `make oklang-check` to stage
`build/sdk` and build/test automatically. From `oklang/` (after `make -C .. sdk`),
`OK` defaults to `../ok` and `OKCORE_SDK` defaults to `../../build/sdk` (both
remain overridable):

```sh
make -C okcore app
make -C okcore test
# or with explicit overrides:
make -C okcore OK=/path/to/ok OKCORE_SDK=/path/to/okcore-sdk test
```

Running the app manually on an ephemeral loopback port:

```sh
build/okcore/okcore-app --port 0
```

## Notes and Limitations

- Sibling module import: `use okcore;` resolves `okcore.ok` in the same
  directory as the root `.ok` file (per OkLang v0.7 rules). External apps
  should place or stage `okcore.ok` alongside their root `.ok` module and
  compile only their root `.ok` file (plus `okcore.ok` for `okcore_gen.h`).
  The same holds for `ok_plat.ok`; the Makefile stages both for `inventory.ok`.
- `okcore_platform.c` needs `../platform/ok_platform.c` linked in, and programs
  that call `plat_*` also `../platform/ok_platform_host.c`.
- `okcore.ok` includes typed constant helper `fn`s, so link a single root `.ok`
  compilation unit per application binary when using `okcore.ok`.
- Scope of this standalone package is Linux (`_POSIX_C_SOURCE=200809L`,
  `CLOCK_MONOTONIC`, pthreads) loopback HTTP (`127.0.0.1`) and background jobs
  via `libokcore.a`; SSE streaming, static asset embedding, and TLS/proxy front
  configuration are intentionally outside this adapter's minimal surface.
