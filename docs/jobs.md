# OkCore jobs (`<ok/jobs.h>`)

A small, thread-safe background job manager with a bounded event fan-out for
Server-Sent Events. It needs only libc and POSIX threads and supports Linux and
macOS (Darwin); `src/jobs.c` does not depend on the rest of OkCore.

```
cc -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude -c src/jobs.c
```

## API

| Call | Returns |
|---|---|
| `ok_jobs_new(workers, capacity)` | manager, or `NULL` + errno (`EINVAL`, `ENOMEM`, `EAGAIN`) |
| `ok_jobs_free(m)` | stops, cancels, joins, frees (`NULL` is a no-op) |
| `ok_jobs_submit(m, kind, fn, arg, destroy)` | id `> 0`, or `-1` + errno (`EINVAL`, `EAGAIN` full, `ECANCELED` stopping, `ENOMEM`) |
| `ok_jobs_cancel(m, id)` | `0`, or `-1` + errno (`ENOENT` unknown/evicted, `EALREADY` finished) |
| `ok_job_cancelled(job)` | `1` once cancellation was requested or the manager is stopping |
| `ok_job_progress(job, done, total, msg)` | updates progress (`msg == NULL` keeps the old message) |
| `ok_job_id(job)` | the job's id |
| `ok_jobs_json(m, id, out, cap)` | `0`, or `-1` + errno (`EINVAL`, `ENOENT`, `ENOSPC`) |
| `ok_jobs_subscribe(m)` | read fd of a pipe, or `-1` + errno (`EAGAIN` full, `ECANCELED`, pipe errors) |
| `ok_jobs_publish(m, event, json)` | subscribers reached (`>= 0`), or `-1` + errno (`EINVAL`, `EMSGSIZE`) |

`kind` and `event` names are 1–63 bytes of `[A-Za-z0-9._:-]`.

## Lifetime and ownership

- **`arg`**: if submit fails, the caller still owns it and `destroy` is not
  called. If submit succeeds, `destroy(arg)` (when non-NULL) runs **exactly
  once**: after `fn` returns, or instead of `fn` if the job is cancelled while
  queued. It runs before the job shows a final state, so seeing
  `done`/`failed`/`cancelled` means `arg` has been released.
- **`ok_job *`** is valid only inside `fn`. Use the id everywhere else.
- **Subscriber fd**: the caller owns the read end and closes it. The host may
  `dup` it and serve it from its own thread or event loop; the manager never
  blocks on it.
- **`ok_jobs_free`** must not be called from a job, from `destroy`, or while
  another thread is still calling into the same manager. It blocks until running
  jobs return, so jobs must check `ok_job_cancelled`. Jobs may still call the API
  while `free` runs. Submitting a job then returns `ECANCELED`.

## States and cancellation

`queued → running → done | failed | cancelled`, or `queued → cancelled`.

Cancellation is cooperative. `ok_jobs_cancel` on a queued job removes it from
the queue and finishes it before returning, running `destroy` on the calling
thread. On a running job it sets a flag that `fn` reads with
`ok_job_cancelled`. When `fn` returns 0 the job is `done`, even if it was
cancelled. A nonzero return is `cancelled` if cancellation was requested and
`failed` otherwise. Cancelling the same job twice returns 0 both times while it is
unfinished.

Every job object carries `"cancelling"`: `true` once cancellation was requested
for a job that is still `running` (also set for running jobs by
`ok_jobs_free`), `false` otherwise, including in every final state. The cancel
call publishes the `"cancelling":true` event immediately, without waiting for
the progress throttle, so a UI can show the request was accepted while `fn`
winds down. A repeated cancel publishes nothing new.

## Bounds

- `workers` is 1–64 threads, plus one heartbeat thread.
- `capacity` (1–65536) caps **unfinished** jobs (queued + running). A submit
  over the cap fails with `EAGAIN`. Unfinished jobs are never dropped.
- The manager keeps up to `capacity` **finished** jobs for `ok_jobs_json` and
  evicts the oldest-finished first. An evicted id returns `ENOENT`. Memory is
  at most `2 × capacity` job records (about 450 B each).
- Progress messages are cut to 255 bytes on a UTF-8 boundary. Invalid
  UTF-8 bytes become `?`.
- There are at most 16 subscribers. When all 16 slots are taken,
  `ok_jobs_subscribe` first polls the write ends and frees slots whose reader
  has closed its end (`POLLERR`/`POLLHUP`), so disconnected clients never hold slots
  until the next write or heartbeat. Live readers, including slow ones, keep
  their slots and the call fails with `EAGAIN`. Each frame is at most 4096 bytes
  (`OK_JOBS_MAX_FRAME`), so each write is all-or-nothing and the stream never holds
  a torn frame: on Linux via kernel pipes (`PIPE_BUF == 4096`, 64 KiB default
  buffer); on macOS (where `PIPE_BUF` is 512) via `AF_UNIX` `SOCK_STREAM`
  socketpairs configured with 64 KiB buffers, `SO_SNDLOWAT = 4096` and
  `SO_NOSIGPIPE` (accepted identically by `read`, `poll`, `close` and `ok_res_sse`).

## JSON

```
{"id":3,"kind":"export","state":"running","done":4,"total":10,"message":"page 4","cancelling":false}
{"jobs":[ ...objects in id order... ]}            // ok_jobs_json(m, 0, ...)
```

Strings are escaped and HTML-safe: `<`, `>`, `&`, controls, U+2028 and U+2029
become `\uXXXX`.

## Event stream

`ok_jobs_subscribe` returns a pipe that already holds a `ready` frame. Each
later frame uses SSE framing and can be copied straight to an
`text/event-stream` response:

```
id: 7
event: ready
data: {"jobs":2}

id: 8
event: job
data: {"id":2,"kind":"export","state":"done",...}

: heartbeat
```

- Event ids increase monotonically across the whole manager, and `ready` uses
  the same counter. One subscriber always sees ids in increasing order.
- `job` events are published automatically on submit, start, progress and
  finish, and they carry the full object. A client can apply them
  idempotently: on `ready`, fetch `ok_jobs_json(m, 0)` once, then apply events.
  Progress events are throttled to at most one every 100 ms per job, except
  when `done == total`. An update inside that gap is not lost: the job is
  marked dirty and the heartbeat thread, which doubles as the flush timer,
  publishes its latest values once the gap has elapsed (any other event for
  the job delivers them sooner). Bursts are coalesced, so the rate bound holds,
  and the dirty list only ever holds running jobs (at most `workers`). The
  final state event always carries the last values. Cancel events are not
  throttled.
- `: heartbeat` comments are sent every 15 s. They keep proxies open and detect
  readers that have gone away.
- Writes are non-blocking. A subscriber whose reader closed its end (`EPIPE`)
  or whose buffer is full (`EAGAIN`, a slow consumer) is dropped. The manager
  closes the write end, so the reader drains what was buffered, then reads EOF.
  The host should end that HTTP response, and the browser reconnects. On Linux,
  writes block `SIGPIPE` on the writing thread and consume any `SIGPIPE` they
  cause; on macOS, `SO_NOSIGPIPE` prevents `SIGPIPE` from being raised at all.
  In both cases the process signal disposition is never changed. On macOS, the
  heartbeat/flush timer uses `pthread_cond_timedwait_relative_np` (monotonic
  relative waits) instead of `pthread_condattr_setclock(CLOCK_MONOTONIC)`.
- `ok_jobs_free` closes every subscriber, and readers see EOF.

## Concurrency

All calls are thread-safe. Two internal locks are always taken in the order
jobs → subscribers. User callbacks (`fn`, `destroy`) never run under a lock,
so they may call any API except `ok_jobs_free`. Each write to a subscriber
happens under the lock, and it is bounded because the pipe is non-blocking and
there are at most 16 subscribers.

## Tests

`tests/test_jobs.c` includes `src/jobs.c` directly. This lets it set the
heartbeat and progress throttle per test (both are runtime variables there)
and inject failures into allocation, thread creation and `pipe`. It builds on its own:

```
cc -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude -g tests/test_jobs.c -o /tmp/test_jobs
cc ... -fsanitize=address,undefined ...   # leaks / UB
cc ... -fsanitize=thread ...              # races
```

It covers:

- **Arguments**: argument checks, a full queue (`EAGAIN`, `arg` stays with the
  caller), JSON format, escaping and `ENOSPC`.
- **States and stop**: the `done`/`failed` states and cancelling queued and
  running jobs, including a job that ignores cancellation. It checks history
  eviction and that unfinished jobs are kept. On stop with running and queued
  jobs, it checks that `destroy` runs once per job, that queued jobs never run,
  and that subscribers get EOF. It also covers submitting while stopping.
- **Events**: `ready` first, event order, monotonic ids and heartbeat. It checks
  the subscriber cap, readers that closed their end (no `SIGPIPE` death or
  pending signal, including disposal by heartbeat alone), slow consumers (whole
  frames, then EOF) and pipe failure. With the heartbeat parked, `subscribe`
  reclaims closed readers' slots on its own while live readers keep theirs.
- **Throttle and cancelling**: with a 100 ms throttle and no heartbeat, a burst
  followed by silence still delivers its trailing values (not before the gap),
  coalesced updates are skipped, a 40-update run stays within the rate bound,
  and nothing is sent twice. Cancelling a running job publishes
  `"cancelling":true` at once even with a throttle that would never fire, the
  JSON shows it, and the final state resets it.
- **Stress and rollback**: a run with 4 submitters, a canceller, a JSON and
  publish poller and a streaming reader. It also checks rollback when
  allocation or thread creation fails.

## Limitations

- There is no job priority or timeout, and running jobs cannot be forcibly
  stopped.
- Throttled progress is delayed by up to 100 ms (plus scheduling), and
  intermediate values inside one gap are coalesced into the latest one.
- `publish` does not validate the JSON and rejects CR/LF instead of splitting
  data across lines.
- The manager does not replay events by `Last-Event-ID`. A client that
  reconnects should fetch the snapshot again.
