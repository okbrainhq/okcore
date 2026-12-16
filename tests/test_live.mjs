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

// Minimal DOM (compare nodes with ===: they are cyclic): real parent links, and (like browsers) detaching a node that
// holds focus blurs it, so tests can tell in-place updates from re-creation.
class MockEl {
  constructor(tag, doc = null) {
    this.tagName = tag.toUpperCase();
    this.ownerDocument = doc;
    this.parentNode = null;
    this.attrs = new Map();
    this.children = [];
    this.listeners = new Map();
    this.textContent = "";
    this.disabled = false;
    this.clicked = false;
    this.removed = false;
    this.detached = 0;
  }
  set innerHTML(_) { throw new Error("innerHTML forbidden"); }
  get firstChild() { return this.children[0] ?? null; }
  setAttribute(k, v) { this.attrs.set(k, String(v)); }
  getAttribute(k) { return this.attrs.get(k) ?? null; }
  removeAttribute(k) { this.attrs.delete(k); }
  contains(n) { for (; n; n = n.parentNode) if (n === this) return true; return false; }
  removeChild(n) {
    const i = this.children.indexOf(n);
    if (i >= 0) this.children.splice(i, 1);
    n.parentNode = null;
    n.detached += 1;
    const doc = this.ownerDocument;
    if (doc?.activeElement && n.contains(doc.activeElement)) doc.activeElement = doc.body;
    return n;
  }
  insertBefore(n, ref) {
    n.parentNode?.removeChild(n);
    const i = ref ? this.children.indexOf(ref) : -1;
    if (i < 0) this.children.push(n); else this.children.splice(i, 0, n);
    n.parentNode = this;
    return n;
  }
  append(...nodes) { for (const n of nodes) this.insertBefore(n, null); }
  replaceChildren(...nodes) { for (const c of [...this.children]) this.removeChild(c); this.append(...nodes); }
  addEventListener(type, fn) { this.listeners.set(type, fn); }
  click() { this.clicked = true; return this.listeners.get("click")?.(); }
  focus() { if (this.ownerDocument) this.ownerDocument.activeElement = this; }
  remove() { this.removed = true; this.parentNode?.removeChild(this); }
  findAll(pred, out = []) {
    if (pred(this)) out.push(this);
    for (const c of this.children) c.findAll?.(pred, out);
    return out;
  }
}

function makeDoc() {
  const doc = { created: [], activeElement: null };
  doc.createElement = (tag) => { const n = new MockEl(tag, doc); doc.created.push(n); return n; };
  doc.body = new MockEl("body", doc);
  doc.activeElement = doc.body;
  return doc;
}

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

test("downloadFile sanitizes filename, triggers save, defers URL revoke, and respects abort", async () => {
  const doc = makeDoc();
  const timers = makeTimers();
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
    setTimeout: timers.setTimeout,
  });
  assert.equal(result.filename, "report.txt");
  assert.equal(result.saved, true);
  const link = doc.created.find((n) => n.tagName === "A");
  assert.equal(link.clicked, true);
  assert.equal(link.removed, true);
  // Not revoked synchronously: the browser fetches the blob URL after click().
  assert.deepEqual(revoked, []);
  assert.equal(timers.tasks.size, 1);
  assert.ok(timers.runNext() > 0);
  assert.deepEqual(revoked, ["blob:mock-1"]);

  // A click that throws starts no download: revoke at once, nothing scheduled.
  const doc2 = makeDoc();
  const realCreate = doc2.createElement;
  doc2.createElement = (tag) => Object.assign(realCreate(tag), { click() { throw new Error("blocked"); } });
  const timers2 = makeTimers();
  await assert.rejects(() => live.downloadFile("./f", { fetch: mockFetch, document: doc2, URL: mockURL, setTimeout: timers2.setTimeout }), /blocked/);
  assert.equal(timers2.tasks.size, 0);
  assert.equal(revoked.length, 2);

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

test("request helpers pass Headers instances and header lists through unchanged", async () => {
  const seen = [];
  const mockFetch = async (url, init) => {
    seen.push(init);
    if (init.method === "GET" && url.endsWith("/jobs")) return { ok: true, status: 200, text: async () => '{"jobs":[]}' };
    return { ok: true, status: 200, headers: new Headers({ "content-type": "text/plain" }), text: async () => "", blob: async () => new Blob(["x"]) };
  };
  const h = new Headers({ "X-OKDisk-Admin": "secret" });
  await live.fetchJobs("./api/jobs", { headers: h, fetch: mockFetch });
  await live.cancelJob("./api/jobs", 7, { headers: h, fetch: mockFetch });
  await live.uploadFile("./api/upload", "x", { headers: h, fetch: mockFetch });
  await live.downloadFile("./f.txt", { headers: h, fetch: mockFetch, save: false });
  assert.equal(seen.length, 4);
  for (const init of seen) {
    assert.equal(init.headers, h);
    assert.equal(new Headers(init.headers).get("x-okdisk-admin"), "secret");
  }
  const pairs = [["X-Token", "t"]];
  await live.fetchJobs("./api/jobs", { headers: pairs, fetch: mockFetch });
  assert.equal(new Headers(seen.at(-1).headers).get("x-token"), "t");
  await live.fetchJobs("./api/jobs", { fetch: mockFetch });
  assert.equal(seen.at(-1).headers, undefined);
});

test("showJobs updates keyed rows in place so live events keep Cancel focus and busy state", async () => {
  const doc = makeDoc();
  const root = doc.createElement("div");
  doc.body.append(root);
  let release;
  const calls = [];
  const onCancel = (job) => { calls.push(job); return new Promise((_, reject) => { release = reject; }); };
  const job = (over) => ({ id: 5, kind: "scan", state: "running", done: 1, total: 10, message: "a", ...over });

  live.showJobs(root, [job()], onCancel, { document: doc });
  const li = root.findAll((n) => n.tagName === "LI")[0];
  const btn = li.findAll((n) => n.tagName === "BUTTON")[0];
  assert.equal(li.getAttribute("data-ok-job-id"), "5");
  btn.focus();
  const clicking = btn.click(); // onCancel pending: button busy
  assert.equal(btn.disabled, true);
  assert.equal(btn.getAttribute("aria-busy"), "true");

  // Progress event plus a new job listed first: same nodes, nothing detached.
  live.showJobs(root, [job({ id: 4, kind: "new", state: "queued", done: 0, total: 0, message: "" }), job({ done: 2, message: "b" })], onCancel, { document: doc });
  const items = root.findAll((n) => n.tagName === "LI");
  assert.deepEqual(items.map((n) => n.getAttribute("data-ok-job-id")), ["4", "5"]);
  assert.ok(items[1] === li, "row reused, not re-created");
  assert.equal(li.detached, 0);
  assert.ok(li.findAll((n) => n.tagName === "BUTTON")[0] === btn, "Cancel button reused");
  assert.ok(doc.activeElement === btn, "focus survives the live update");
  assert.equal(btn.disabled, true);
  assert.equal(btn.getAttribute("aria-busy"), "true");
  assert.equal(li.findAll((n) => n.tagName === "PROGRESS")[0].getAttribute("value"), "2");
  assert.equal(li.findAll((n) => n.getAttribute("class") === "ok-job-message")[0].textContent, "b");
  await btn.click(); // a second click while busy is ignored
  assert.equal(calls.length, 1);

  // Server confirms cancelling: stays busy even if the request then fails.
  live.showJobs(root, [job({ done: 3, cancelling: true })], onCancel, { document: doc });
  assert.equal(li.getAttribute("data-ok-job-cancelling"), "true");
  assert.ok(li.findAll((n) => n.textContent === "cancelling").length === 1);
  release(new Error("network"));
  await clicking;
  assert.equal(btn.disabled, true);
  assert.equal(btn.getAttribute("aria-busy"), "true");
  assert.equal(calls[0].id, 5);

  // Failed request without server-side cancelling re-enables, focus intact.
  live.showJobs(root, [job({ done: 4 })], onCancel, { document: doc });
  assert.equal(btn.disabled, false);
  assert.equal(btn.getAttribute("aria-busy"), null);
  assert.ok(doc.activeElement === btn, "focus kept after re-enable");
  btn.click();
  assert.equal(calls.at(-1).done, 4, "onCancel receives the latest job object");

  // Finished: the focused Cancel goes away, focus moves to its row.
  live.showJobs(root, [job({ state: "cancelled", done: 4 })], onCancel, { document: doc });
  assert.equal(li.findAll((n) => n.tagName === "BUTTON").length, 0);
  assert.ok(doc.activeElement === li, "focus handed to the row");
  assert.equal(li.getAttribute("tabindex"), "-1");
  assert.equal(li.getAttribute("data-ok-job-cancelling"), null);

  live.showJobs(root, [], onCancel, { document: doc });
  assert.equal(root.children.length, 1);
  assert.equal(root.children[0].getAttribute("role"), "status");
});
