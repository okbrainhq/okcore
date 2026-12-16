import assert from "node:assert/strict";
import test from "node:test";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const live = await import(pathToFileURL(path.resolve(__dirname, "..", "web", "live.js")).href);

class MockEventSource {
  static instances = [];
  constructor(url, init = {}) {
    this.url = url;
    this.withCredentials = Boolean(init.withCredentials);
    this.listeners = new Map();
    this.closed = false;
    MockEventSource.instances.push(this);
  }
  addEventListener(type, fn) { (this.listeners.get(type) ?? this.listeners.set(type, new Set()).get(type)).add(fn); }
  removeEventListener(type, fn) { this.listeners.get(type)?.delete(fn); }
  emit(type, ev = {}) { for (const fn of [...(this.listeners.get(type) ?? [])]) fn(ev); }
  close() { this.closed = true; }
}

class MockEl {
  constructor(tag) {
    this.tagName = tag.toUpperCase();
    this.attrs = new Map();
    this.children = [];
    this.listeners = new Map();
    this.textContent = "";
    this.disabled = false;
    this.clicked = false;
    this.removed = false;
  }
  set innerHTML(_) { throw new Error("innerHTML forbidden"); }
  setAttribute(k, v) { this.attrs.set(k, String(v)); }
  getAttribute(k) { return this.attrs.get(k) ?? null; }
  removeAttribute(k) { this.attrs.delete(k); }
  append(...nodes) { this.children.push(...nodes); }
  replaceChildren(...nodes) { this.children = [...nodes]; }
  addEventListener(type, fn) { this.listeners.set(type, fn); }
  click() { this.clicked = true; return this.listeners.get("click")?.(); }
  remove() { this.removed = true; }
  findAll(pred, out = []) {
    if (pred(this)) out.push(this);
    for (const c of this.children) c.findAll?.(pred, out);
    return out;
  }
}

const makeDoc = () => ({ body: new MockEl("body"), createElement: (tag) => new MockEl(tag) });

function makeTimers() {
  let id = 0;
  const tasks = new Map();
  return {
    tasks,
    setTimeout: (fn, ms) => (tasks.set(++id, { fn, ms }), id),
    clearTimeout: (t) => tasks.delete(t),
    runNext() {
      const [k, task] = tasks.entries().next().value;
      tasks.delete(k);
      task.fn();
      return task.ms;
    },
  };
}

test("watchEvents parses ready/job SSE events, reconnects with backoff, and tears down cleanly", () => {
  MockEventSource.instances = [];
  const timers = makeTimers();
  const received = [], states = [], errors = [];

  const stop = live.watchEvents("./api/events", (ev) => received.push(ev), {
    EventSource: MockEventSource,
    setTimeout: timers.setTimeout,
    clearTimeout: timers.clearTimeout,
    retryDelayMs: 100,
    maxRetryDelayMs: 250,
    onState: (s) => states.push(s),
    onError: (e) => errors.push(e),
  });

  const es1 = MockEventSource.instances[0];
  es1.emit("open");
  es1.emit("ready", { lastEventId: "1", data: JSON.stringify({ ok: true }) });
  es1.emit("job", { lastEventId: "2", data: JSON.stringify({ id: "j1", state: "running" }) });
  es1.emit("job", { lastEventId: "3", data: "{bad json" });

  assert.equal(received.length, 2);
  assert.deepEqual(received[0], { type: "ready", id: "1", data: { ok: true }, raw: '{"ok":true}' });
  assert.equal(received[1].data.id, "j1");
  assert.equal(errors.length, 1);

  es1.emit("error");
  assert.equal(es1.closed, true);
  assert.equal(timers.runNext(), 100);
  MockEventSource.instances[1].emit("error");
  assert.equal(timers.runNext(), 200);
  MockEventSource.instances[2].emit("error");
  assert.equal(timers.tasks.size, 1);

  stop();
  stop();
  assert.equal(timers.tasks.size, 0);
  assert.equal(states.at(-1), "closed");
});

test("watchEvents respects AbortSignal", () => {
  MockEventSource.instances = [];
  const ac = new AbortController();
  live.watchEvents("./api/events", () => {}, { EventSource: MockEventSource, signal: ac.signal });
  assert.equal(MockEventSource.instances[0].closed, false);
  ac.abort();
  assert.equal(MockEventSource.instances[0].closed, true);
});

test("fetchJobs and cancelJob honor /api/jobs contract and caller headers", async () => {
  const calls = [];
  const mockFetch = async (url, init) => {
    calls.push({ url, init });
    return init.method === "GET"
      ? { ok: true, status: 200, text: async () => JSON.stringify({ jobs: [{ id: "j1", kind: "scan", state: "running", done: 1, total: 2, message: "" }] }) }
      : { ok: true, status: 200, text: async () => JSON.stringify({ ok: true }) };
  };

  const headers = { "X-OKDisk-Admin": "secret" };
  const jobs = await live.fetchJobs("./api/jobs", { headers, fetch: mockFetch });
  assert.equal(jobs.length, 1);
  assert.equal(calls[0].init.headers["X-OKDisk-Admin"], "secret");

  await live.cancelJob("./api/jobs", "j1", { headers, fetch: mockFetch });
  assert.equal(calls[1].url, "./api/jobs/j1/cancel");
  assert.equal(calls[1].init.method, "POST");
  assert.equal(calls[1].init.headers["X-OKDisk-Admin"], "secret");
});

test("showJobs renders accessible plain-text job list, progress, empty state, and cancel button", async () => {
  const doc = makeDoc();
  const root = doc.createElement("div");

  live.showJobs(root, [], null, { document: doc });
  assert.equal(root.getAttribute("aria-live"), "polite");
  assert.equal(root.children[0].getAttribute("role"), "status");

  const cancelled = [];
  const jobs = [
    { id: "1", kind: "<img onerror=1>", state: "running", done: 3, total: 10, message: "<b>working</b>" },
    { id: "2", kind: "index", state: "done", done: 5, total: 5, message: "ok" },
  ];
  live.showJobs(root, jobs, async (j) => { cancelled.push(j.id); }, { document: doc });

  const items = root.findAll((n) => n.tagName === "LI");
  assert.equal(items.length, 2);
  assert.equal(items[0].getAttribute("data-ok-tone"), "busy");
  assert.equal(items[1].getAttribute("data-ok-tone"), "ok");
  assert.equal(items[0].findAll((n) => n.getAttribute("class") === "ok-job-kind")[0].textContent, "<img onerror=1>");

  const bars = root.findAll((n) => n.tagName === "PROGRESS");
  assert.equal(bars[0].getAttribute("value"), "3");
  assert.equal(bars[0].getAttribute("max"), "10");

  const buttons = root.findAll((n) => n.tagName === "BUTTON");
  assert.equal(buttons.length, 1);
  await buttons[0].click();
  assert.deepEqual(cancelled, ["1"]);
  assert.equal(buttons[0].disabled, true);
});

test("uploadFile sends method, headers, body, and surfaces HTTP/abort errors", async () => {
  let seen;
  const okFetch = async (url, init) => {
    seen = { url, init };
    return { ok: true, status: 201, headers: { "content-type": "application/json" }, text: async () => '{"saved":true}' };
  };

  const res = await live.uploadFile("./api/upload", new Blob(["hi"]), {
    method: "PUT",
    headers: { "X-Custom": "1" },
    fetch: okFetch,
  });
  assert.equal(res.status, 201);
  assert.deepEqual(res.data, { saved: true });
  assert.equal(seen.init.method, "PUT");
  assert.equal(seen.init.headers["X-Custom"], "1");

  const ac = new AbortController();
  ac.abort();
  await assert.rejects(() => live.uploadFile("./api/upload", "x", { signal: ac.signal, fetch: okFetch }), (e) => e.aborted === true);

  const errFetch = async () => ({ ok: false, status: 413, text: async () => '{"error":"Too large"}' });
  await assert.rejects(() => live.uploadFile("./api/upload", "x", { fetch: errFetch }), (e) => e.status === 413 && e.message === "Too large");
});

test("downloadFile sanitizes filename, triggers save, revokes URL, and respects abort", async () => {
  const doc = makeDoc();
  const revoked = [];
  const mockURL = { createObjectURL: () => "blob:mock-1", revokeObjectURL: (u) => revoked.push(u) };
  const mockFetch = async () => ({
    ok: true,
    status: 200,
    headers: { "content-type": "text/plain", "content-disposition": 'attachment; filename="../../report.txt"' },
    blob: async () => new Blob(["hello"], { type: "text/plain" }),
  });

  const result = await live.downloadFile("./api/files/raw", {
    headers: { "X-Admin": "1" },
    fetch: mockFetch,
    document: doc,
    URL: mockURL,
  });
  assert.equal(result.filename, "report.txt");
  assert.equal(result.saved, true);
  assert.deepEqual(revoked, ["blob:mock-1"]);
  assert.equal(doc.body.children[0].clicked, true);
  assert.equal(doc.body.children[0].removed, true);

  const ac = new AbortController();
  const slowFetch = async () => ({
    ok: true,
    status: 200,
    headers: {},
    blob: async () => { ac.abort(); return new Blob(["x"]); },
  });
  await assert.rejects(
    () => live.downloadFile("./api/files/raw", { signal: ac.signal, fetch: slowFetch, document: doc, URL: mockURL }),
    (e) => e.aborted === true,
  );
});
