/**
 * OkCore Live Helpers — minimal, dependency-free vanilla ES module.
 * Stateless: callers own streams, job arrays, headers, and DOM containers.
 * Plain-text DOM rendering only (no innerHTML).
 */

const ACTIVE_STATES = new Set(["queued", "running"]);
const STATE_TONES = { queued: "idle", running: "busy", done: "ok", failed: "error", cancelled: "warn" };

const fail = (message, props = {}) => Object.assign(new Error(message), props);
const isAbort = (err, signal) => Boolean(signal?.aborted || err?.name === "AbortError" || err?.aborted);
const abortErr = (cause) => fail("Request aborted", { name: "AbortError", aborted: true, cause });

function getHeader(headers, name) {
  if (!headers) return "";
  if (typeof headers.get === "function") return headers.get(name) ?? "";
  const key = Object.keys(headers).find((k) => k.toLowerCase() === name.toLowerCase());
  return key ? String(headers[key] ?? "") : "";
}

function resolveFilename(preferred, disposition, url) {
  let raw = preferred;
  if (!raw && disposition) {
    const star = /filename\*\s*=\s*UTF-8''([^;]+)/i.exec(disposition);
    const plain = /filename\s*=\s*(?:"([^"]+)"|([^;\s]+))/i.exec(disposition);
    raw = star ? star[1].trim().replace(/^"|"$/g, "") : (plain?.[1] ?? plain?.[2] ?? "");
    if (star) { try { raw = decodeURIComponent(raw); } catch {} }
  }
  if (!raw) {
    raw = String(url).split(/[?#]/)[0].split("/").filter(Boolean).pop() ?? "";
    try { raw = decodeURIComponent(raw); } catch {}
  }
  const clean = String(raw ?? "").replace(/^.*[/\\]/, "").replace(/[\x00-\x1f\x7f]/g, "").replace(/^\.+/, "").trim();
  return clean || "download";
}

async function request(url, { method = "GET", headers, body, signal, fetch: fetchImpl } = {}) {
  const fetchFn = fetchImpl ?? globalThis.fetch;
  if (typeof fetchFn !== "function") throw fail("Fetch API is unavailable");
  if (signal?.aborted) throw abortErr();

  const init = { method: String(method).toUpperCase(), headers: headers ? { ...headers } : {}, signal };
  if (body !== undefined) init.body = body;

  let res;
  try {
    res = await fetchFn(url, init);
  } catch (cause) {
    throw isAbort(cause, signal) ? abortErr(cause) : fail(cause?.message || "Network error", { cause });
  }
  if (signal?.aborted) throw abortErr();

  if (!res.ok) {
    const text = typeof res.text === "function" ? await res.text().catch(() => "") : "";
    let msg = `HTTP ${res.status}`;
    try {
      const parsed = text ? JSON.parse(text) : null;
      if (typeof parsed?.error === "string" && parsed.error.trim()) msg = parsed.error.trim();
    } catch {
      if (text.trim()) msg = `${msg}: ${text.trim().slice(0, 160)}`;
    }
    throw fail(msg, { status: res.status, body: text });
  }
  return res;
}

/**
 * Subscribe to an SSE endpoint via EventSource with reconnect and teardown.
 * Returns an idempotent dispose() function.
 */
export function watchEvents(url, onEvent, options = {}) {
  if (typeof url !== "string" || !url.trim()) throw fail("Event stream URL is required");
  if (typeof onEvent !== "function") throw fail("onEvent callback is required");

  const EventSourceCtor = options.EventSource ?? globalThis.EventSource;
  if (typeof EventSourceCtor !== "function") throw fail("EventSource is unavailable");

  const events = Array.isArray(options.events) && options.events.length ? options.events : ["ready", "job"];
  const reconnect = options.reconnect !== false;
  const retryDelayMs = options.retryDelayMs ?? 1000;
  const maxRetryDelayMs = options.maxRetryDelayMs ?? 30000;
  const maxRetries = options.maxRetries ?? Infinity;
  const setTimer = options.setTimeout ?? globalThis.setTimeout;
  const clearTimer = options.clearTimeout ?? globalThis.clearTimeout;
  const signal = options.signal ?? null;

  let disposed = false;
  let es = null;
  let listeners = [];
  let retryTimer = null;
  let retries = 0;

  const detach = () => {
    if (!es) return;
    for (const [type, fn] of listeners) es.removeEventListener?.(type, fn);
    try { es.close?.(); } catch {}
    es = null;
    listeners = [];
  };

  const dispose = () => {
    if (disposed) return;
    disposed = true;
    if (retryTimer !== null) { clearTimer(retryTimer); retryTimer = null; }
    signal?.removeEventListener?.("abort", dispose);
    detach();
    options.onState?.("closed");
  };

  if (signal?.aborted) {
    disposed = true;
    options.onState?.("closed");
    return () => {};
  }
  signal?.addEventListener?.("abort", dispose, { once: true });

  const connect = () => {
    if (disposed) return;
    options.onState?.(retries > 0 ? "reconnecting" : "connecting");

    const source = new EventSourceCtor(url, { withCredentials: Boolean(options.withCredentials) });
    es = source;
    const listen = (type, fn) => { source.addEventListener(type, fn); listeners.push([type, fn]); };

    listen("open", () => {
      if (disposed || es !== source) return;
      retries = 0;
      options.onState?.("open");
    });

    for (const type of events) {
      listen(type, (ev) => {
        if (disposed || es !== source) return;
        const raw = ev?.data == null ? "" : String(ev.data);
        let data = null;
        if (raw.trim() !== "") {
          try { data = JSON.parse(raw); } catch (cause) {
            options.onError?.(fail(`Invalid JSON in "${type}" event`, { cause, raw }));
            return;
          }
        }
        onEvent({ type, id: ev?.lastEventId ? String(ev.lastEventId) : "", data, raw });
      });
    }

    listen("error", () => {
      if (disposed || es !== source) return;
      options.onError?.(fail("Event stream connection error"));
      if (!reconnect || retries >= maxRetries) { dispose(); return; }
      detach();
      const delay = Math.min(retryDelayMs * 2 ** retries, maxRetryDelayMs);
      retries += 1;
      options.onState?.("reconnecting");
      retryTimer = setTimer(() => { retryTimer = null; connect(); }, delay);
    });
  };

  connect();
  return dispose;
}

/** Fetch `{ jobs: [...] }` from GET /api/jobs. */
export async function fetchJobs(url = "./api/jobs", options = {}) {
  const res = await request(url, { ...options, method: "GET" });
  const payload = JSON.parse(await res.text());
  if (!Array.isArray(payload?.jobs)) throw fail("Invalid jobs payload");
  return payload.jobs;
}

/** Cancel a job via POST /api/jobs/{id}/cancel (or an explicit cancel URL). */
export async function cancelJob(url, idOrOptions, options = {}) {
  const hasId = typeof idOrOptions === "string" || typeof idOrOptions === "number";
  const target = hasId
    ? `${String(url).replace(/\/+$/, "")}/${encodeURIComponent(String(idOrOptions))}/cancel`
    : url;
  const opts = hasId ? options : (idOrOptions ?? {});
  const res = await request(target, { ...opts, method: "POST" });
  const text = typeof res.text === "function" ? await res.text() : "";
  return text.trim() ? JSON.parse(text) : null;
}

/** Render an accessible, plain-text job list with progress and cancel controls. */
export function showJobs(element, jobs, onCancel, options = {}) {
  if (!element) throw fail("Target element is required");
  const doc = options.document ?? element.ownerDocument ?? globalThis.document;
  const el = (tag, cls, text) => {
    const node = doc.createElement(tag);
    if (cls) node.setAttribute("class", cls);
    if (text !== undefined) node.textContent = String(text);
    return node;
  };

  if (!element.getAttribute?.("aria-live")) element.setAttribute("aria-live", "polite");
  if (typeof element.replaceChildren === "function") element.replaceChildren();
  else while (element.firstChild) element.removeChild(element.firstChild);

  const list = Array.isArray(jobs) ? jobs : [];
  if (list.length === 0) {
    const empty = el("p", "ok-jobs-empty", options.emptyText ?? "No jobs.");
    empty.setAttribute("role", "status");
    element.append(empty);
    return element;
  }

  const ul = el("ul", "ok-jobs-list");
  ul.setAttribute("role", "list");
  ul.setAttribute("aria-label", options.listLabel ?? "Jobs");

  for (const raw of list) {
    const id = String(raw?.id ?? "");
    const state = String(raw?.state ?? "queued");
    const done = Math.max(0, Number(raw?.done) || 0);
    const total = Math.max(0, Number(raw?.total) || 0);
    const message = raw?.message == null ? "" : String(raw.message);
    const tone = STATE_TONES[state] ?? "idle";
    const label = String(raw?.kind ?? "") || id || "job";

    const li = el("li", "ok-job");
    li.setAttribute("data-ok-job-id", id);
    li.setAttribute("data-ok-job-state", state);
    li.setAttribute("data-ok-tone", tone);

    const head = el("div", "ok-job-head");
    const title = el("div", "ok-job-title");
    title.append(el("span", "ok-job-kind", label));

    const badge = el("span", "ok-badge ok-job-state");
    badge.setAttribute("data-ok-tone", tone);
    const dot = el("span", "ok-dot");
    dot.setAttribute("aria-hidden", "true");
    badge.append(dot, el("span", "", state));
    title.append(badge);
    head.append(title);

    if (typeof onCancel === "function" && ACTIVE_STATES.has(state)) {
      const btn = el("button", "ok-btn ok-job-cancel", options.cancelLabel ?? "Cancel");
      btn.setAttribute("type", "button");
      btn.setAttribute("aria-label", `Cancel ${label}`);
      btn.addEventListener("click", async () => {
        btn.disabled = true;
        btn.setAttribute("aria-busy", "true");
        try { await onCancel(raw); } catch {
          btn.disabled = false;
          btn.removeAttribute("aria-busy");
        }
      });
      head.append(btn);
    }

    const progRow = el("div", "ok-job-progress");
    const bar = el("progress", "ok-progress");
    bar.setAttribute("aria-label", `${label} progress`);
    if (total > 0) {
      bar.setAttribute("max", String(total));
      bar.setAttribute("value", String(Math.min(done, total)));
      bar.setAttribute("aria-valuetext", `${done} of ${total}`);
    } else if (state === "running") {
      bar.setAttribute("aria-valuetext", "Running");
    } else {
      bar.setAttribute("max", "1");
      bar.setAttribute("value", state === "done" ? "1" : "0");
      bar.setAttribute("aria-valuetext", state);
    }
    progRow.append(bar);
    if (total > 0) progRow.append(el("span", "ok-job-count", `${done}/${total}`));

    li.append(head, progRow);
    if (message) li.append(el("p", "ok-job-message", message));
    ul.append(li);
  }

  element.append(ul);
  return element;
}

/** Upload a file/Blob/FormData via fetch with caller-chosen method, headers, and signal. */
export async function uploadFile(url, file, options = {}) {
  if (file == null) throw fail("File is required");
  let body = file;
  if (options.fieldName) {
    const FormDataCtor = options.FormData ?? globalThis.FormData;
    body = new FormDataCtor();
    if (options.filename) body.append(options.fieldName, file, options.filename);
    else body.append(options.fieldName, file);
  }

  const res = await request(url, {
    method: options.method ?? "POST",
    headers: options.headers,
    body,
    signal: options.signal,
    fetch: options.fetch,
  });

  const text = typeof res.text === "function" ? await res.text() : "";
  const ct = getHeader(res.headers, "content-type");
  let data = text;
  if (ct.includes("json") && text.trim()) {
    try { data = JSON.parse(text); } catch (cause) {
      throw fail("Invalid JSON response", { status: res.status, cause });
    }
  }
  return { status: res.status, data };
}

/** Download a file via fetch with abort support and safe browser save trigger. */
export async function downloadFile(url, options = {}) {
  const res = await request(url, {
    method: options.method ?? "GET",
    headers: options.headers,
    signal: options.signal,
    fetch: options.fetch,
  });

  let blob;
  try {
    blob = await res.blob();
  } catch (cause) {
    throw isAbort(cause, options.signal) ? abortErr(cause) : fail(cause?.message || "Failed to read download", { cause });
  }
  if (options.signal?.aborted) throw abortErr();

  const filename = resolveFilename(options.filename, getHeader(res.headers, "content-disposition"), url);
  const contentType = getHeader(res.headers, "content-type") || blob?.type || "";

  let saved = false;
  const doc = options.document ?? globalThis.document;
  const urlApi = options.URL ?? globalThis.URL;
  if (options.save !== false && doc?.createElement && typeof urlApi?.createObjectURL === "function") {
    const objectUrl = urlApi.createObjectURL(blob);
    const link = doc.createElement("a");
    link.setAttribute("href", objectUrl);
    link.setAttribute("download", filename);
    link.setAttribute("hidden", "");
    doc.body?.append?.(link);
    try { link.click?.(); saved = true; } finally {
      link.remove?.();
      urlApi.revokeObjectURL?.(objectUrl);
    }
  }

  return { status: res.status, filename, contentType, blob, saved };
}
