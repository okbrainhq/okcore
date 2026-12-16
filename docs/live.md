# OkCore Live Web Helpers

Minimal, dependency-free vanilla ES module (`web/live.js`) and opt-in scoped stylesheet (`web/live.css`) for live SSE streams, job status lists, and abortable file uploads/downloads.

No mutable module-level state is stored: callers own streams, job arrays, headers, and DOM containers. All rendered content uses `textContent` (no HTML injection).

## Backend Contract

| Endpoint | Contract |
| --- | --- |
| `GET /api/events` | SSE (`text/event-stream`) emitting `ready` and `job` events with SSE `id` and JSON `data` (a `job` event's data is the same job object, including `cancelling`). |
| `GET /api/jobs` | `{ "jobs": [{ "id", "kind", "state", "done", "total", "message", "cancelling" }] }` (the `ok_jobs_json` shape of OkCore 0.3.0, see [jobs.md](jobs.md)) with states `queued`, `running`, `done`, `failed`, `cancelled`; `cancelling` is `true` once cancellation of a still-`running` job was requested, else `false` (including every final state). A `running` job with `cancelling: true` shows a busy, disabled Cancel. |
| `POST /api/jobs/{id}/cancel` | Cancels an active job. Optional admin header is chosen and passed by the calling app via `options.headers`. |

## Exports (`web/live.js`)

- **`watchEvents(url, onEvent, options = {}) -> dispose`** — Subscribes via `EventSource` (`events` defaults to `["ready", "job"]`) with exponential-backoff reconnect (`reconnect`, `retryDelayMs`, `maxRetryDelayMs`, `maxRetries`), `withCredentials`, `signal`, `onState`, `onError`, and injectable `EventSource`/`setTimeout`/`clearTimeout`. Calls `onEvent({ type, id, data, raw })`. Returns an idempotent `dispose()`.
- **`showJobs(element, jobs, onCancel, options = {})`** — Renders an accessible plain-text job list (`aria-live="polite"`, empty `role="status"` fallback, `<progress>` bar, state badge, and cancel button for `queued`/`running` jobs when `onCancel` is provided). Options: `emptyText`, `cancelLabel`, `listLabel`, `document`.
- **`uploadFile(url, file, options = {})`** — Uploads a `File`/`Blob`/`FormData`/body via `fetch`. Accepts `method` (default `"POST"`), `headers`, `signal`, `fieldName`, `filename`, `fetch`. Resolves `{ status, data }` or throws an `Error` with `.status`/`.aborted`.
- **`downloadFile(url, options = {})`** — Downloads a file via `fetch` with abort support, filename sanitization (`options.filename`, `Content-Disposition`, or URL path), and optional browser save trigger (`save` default `true`). Accepts `method`, `headers`, `signal`, `filename`, `save`, `fetch`, `document`, `URL`. Resolves `{ status, filename, contentType, blob, saved }`.
- **`fetchJobs(url = "./api/jobs", options = {})`** — Fetches and returns `jobs` from `GET /api/jobs` (`headers`, `signal`, `fetch`).
- **`cancelJob(url, idOrOptions, options = {})`** — Sends `POST /api/jobs/{id}/cancel` (`cancelJob("./api/jobs", id, { headers, signal })`) or `POST url`.

## Styling (`web/live.css`)

Include after `web/ok.css` inside a `.ok-scope` container (supports both `ok` and `studio` themes; no global resets):

```html
<link rel="stylesheet" href="./ok/ok.css" />
<link rel="stylesheet" href="./ok/live.css" />
```

## Tests

```sh
node tests/test_live.mjs
```
