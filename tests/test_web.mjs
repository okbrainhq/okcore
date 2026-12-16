import assert from "node:assert/strict";
import fs from "node:fs";
import moduleApi from "node:module";
import path from "node:path";
import test from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, "..");
const WEB_DIR = path.join(REPO_ROOT, "web");
const HELLO_DIR = path.join(REPO_ROOT, "examples", "hello");

const okJsUrl = pathToFileURL(path.join(WEB_DIR, "ok.js")).href;
const helloAppUrl = pathToFileURL(path.join(HELLO_DIR, "app.js")).href;

// Map the browser HTTP contract import ("./ok/ok.js") in examples/hello/app.js
// to the repository's web/ok.js without needing a package.json or CLI flags.
if (typeof moduleApi.registerHooks === "function") {
  moduleApi.registerHooks({
    resolve(specifier, context, nextResolve) {
      if (specifier === "./ok/ok.js" && context.parentURL === helloAppUrl) {
        return { url: okJsUrl, shortCircuit: true };
      }
      return nextResolve(specifier, context);
    },
    load(url, context, nextLoad) {
      if (url === okJsUrl || url === helloAppUrl) {
        return {
          format: "module",
          source: fs.readFileSync(fileURLToPath(url), "utf8"),
          shortCircuit: true,
        };
      }
      return nextLoad(url, context);
    },
  });
} else if (typeof moduleApi.register === "function") {
  const hookCode = `
    import fs from "node:fs";
    import { fileURLToPath } from "node:url";
    const okJsUrl = ${JSON.stringify(okJsUrl)};
    const helloAppUrl = ${JSON.stringify(helloAppUrl)};
    export async function resolve(specifier, context, nextResolve) {
      if (specifier === "./ok/ok.js" && context.parentURL === helloAppUrl) {
        return { url: okJsUrl, shortCircuit: true };
      }
      return nextResolve(specifier, context);
    }
    export async function load(url, context, nextLoad) {
      if (url === okJsUrl || url === helloAppUrl) {
        return {
          format: "module",
          source: fs.readFileSync(fileURLToPath(url), "utf8"),
          shortCircuit: true,
        };
      }
      return nextLoad(url, context);
    }
  `;
  moduleApi.register(`data:text/javascript;base64,${Buffer.from(hookCode).toString("base64")}`);
}

const ok = await import(okJsUrl);
const hello = await import(helloAppUrl);

// ---------------------------------------------------------------------------
// Minimal DOM + Fetch mock helpers (no external dependencies)
// ---------------------------------------------------------------------------

class MockElement {
  constructor(tag, attrs = {}) {
    this.tagName = tag.toUpperCase();
    this.attributes = new Map();
    for (const [k, v] of Object.entries(attrs)) {
      this.attributes.set(k, String(v));
    }
    this.children = [];
    this.listeners = new Map();
    this.textContent = "";
    this.value = "";
    this.disabled = false;
    this.focused = false;
  }

  get id() {
    return this.attributes.get("id") ?? "";
  }

  set id(val) {
    this.attributes.set("id", String(val));
  }

  // Enforce plain-text safety: any attempt to write innerHTML fails immediately.
  set innerHTML(_val) {
    throw new Error("innerHTML must not be used; use textContent for plain text");
  }

  append(...nodes) {
    this.children.push(...nodes);
    return this;
  }

  setAttribute(name, value) {
    this.attributes.set(name, String(value));
  }

  getAttribute(name) {
    return this.attributes.has(name) ? this.attributes.get(name) : null;
  }

  removeAttribute(name) {
    this.attributes.delete(name);
  }

  matches(selector) {
    const attrEq = selector.match(/^\[([^=\]]+)="([^"]*)"\]$/);
    if (attrEq) {
      return this.attributes.get(attrEq[1]) === attrEq[2];
    }
    const attrOnly = selector.match(/^\[([^=\]]+)\]$/);
    if (attrOnly) {
      return this.attributes.has(attrOnly[1]);
    }
    return false;
  }

  querySelectorAll(selector) {
    const out = [];
    const visit = (node) => {
      if (node.matches(selector)) out.push(node);
      for (const child of node.children) visit(child);
    };
    visit(this);
    return out;
  }

  querySelector(selector) {
    return this.querySelectorAll(selector)[0] ?? null;
  }

  addEventListener(type, fn) {
    if (!this.listeners.has(type)) this.listeners.set(type, new Set());
    this.listeners.get(type).add(fn);
  }

  removeEventListener(type, fn) {
    this.listeners.get(type)?.delete(fn);
  }

  dispatchEvent(type, event = {}) {
    const ev = {
      type,
      defaultPrevented: false,
      preventDefault() {
        this.defaultPrevented = true;
      },
      ...event,
    };
    for (const fn of [...(this.listeners.get(type) ?? [])]) {
      fn(ev);
    }
    return ev;
  }

  focus() {
    this.focused = true;
  }
}

function createMockHelloDom() {
  const root = new MockElement("html", { class: "ok-scope", "data-ok-theme": "ok" });
  const app = new MockElement("div", { "data-hello-app": "" });
  const statusBtn = new MockElement("button", { "data-hello-status-btn": "", "data-ok-tone": "busy" });
  const statusText = new MockElement("span", { "data-hello-status-text": "" });
  statusBtn.append(statusText);

  const themeOk = new MockElement("button", { "data-ok-theme-choice": "ok", "aria-pressed": "true" });
  const themeStudio = new MockElement("button", { "data-ok-theme-choice": "studio", "aria-pressed": "false" });

  const form = new MockElement("form", { "data-hello-form": "" });
  const bytesEl = new MockElement("span", { id: "hello-bytes", "data-hello-bytes": "" });
  const input = new MockElement("input", {
    id: "hello-name",
    "aria-describedby": "hello-bytes",
    "data-hello-input": "",
  });
  const submitBtn = new MockElement("button", { "data-hello-submit": "" });
  submitBtn.textContent = "Greet";
  const errorEl = new MockElement("p", { id: "hello-name-error", "data-hello-error": "" });
  form.append(bytesEl, input, submitBtn, errorEl);

  const resultBox = new MockElement("div", { "data-hello-result-box": "", "data-ok-tone": "idle" });
  const metaEl = new MockElement("span", { "data-hello-meta": "" });
  const outputEl = new MockElement("p", { "data-hello-output": "" });
  resultBox.append(metaEl, outputEl);

  const inspectSummary = new MockElement("span", { "data-hello-inspector-summary": "" });
  const inspectUrl = new MockElement("span", { "data-hello-inspect-url": "" });
  const inspectStatus = new MockElement("span", { "data-hello-inspect-status": "" });
  const inspectBody = new MockElement("code", { "data-hello-inspect-body": "" });
  const pingBtn = new MockElement("button", { "data-hello-ping": "" });

  app.append(
    statusBtn,
    themeOk,
    themeStudio,
    form,
    resultBox,
    inspectSummary,
    inspectUrl,
    inspectStatus,
    inspectBody,
    pingBtn,
  );
  root.append(app);

  return {
    root,
    statusBtn,
    statusText,
    themeOk,
    themeStudio,
    form,
    bytesEl,
    input,
    submitBtn,
    errorEl,
    resultBox,
    metaEl,
    outputEl,
    inspectSummary,
    inspectUrl,
    inspectStatus,
    inspectBody,
    pingBtn,
  };
}

function createMemoryStorage() {
  const map = new Map();
  return {
    getItem: (k) => (map.has(k) ? map.get(k) : null),
    setItem: (k, v) => map.set(k, String(v)),
    dump: () => Object.fromEntries(map),
  };
}

function jsonResponse(body, { status = 200, statusText = "OK" } = {}) {
  const text = typeof body === "string" ? body : JSON.stringify(body);
  return {
    ok: status >= 200 && status < 300,
    status,
    statusText,
    async text() {
      return text;
    },
  };
}

function createContractBackendMock({ version = "0.1.0", onRequest } = {}) {
  const requests = [];
  const fetchMock = async (url, init = {}) => {
    requests.push({ url, method: init.method ?? "GET", headers: init.headers ?? {}, signal: init.signal });
    if (onRequest) {
      const custom = await onRequest(url, init);
      if (custom !== undefined) return custom;
    }

    const parsed = new URL(url, "http://okcore.local/");
    if (parsed.pathname === "/api/status") {
      return jsonResponse({ ok: true, version });
    }
    if (parsed.pathname === "/api/hello") {
      const rawName = parsed.searchParams.get("name");
      const name = rawName && rawName.length > 0 ? rawName : "World";
      if (ok.utf8ByteLength(name) > 80) {
        return jsonResponse({ error: "name exceeds 80 UTF-8 bytes" }, { status: 400, statusText: "Bad Request" });
      }
      return jsonResponse({ message: `Hello, ${name}!`, version });
    }
    return jsonResponse({ error: "not found" }, { status: 404, statusText: "Not Found" });
  };
  return { fetchMock, requests };
}

// ---------------------------------------------------------------------------
// 1. Static HTTP Contract, Security, and CSS Scope Checks
// ---------------------------------------------------------------------------

test("HTTP contract: examples/hello/index.html uses only allowed relative assets and no inline script/style", () => {
  const html = fs.readFileSync(path.join(HELLO_DIR, "index.html"), "utf8");

  assert.doesNotMatch(html, /<style[\s>]/i, "must not contain inline <style>");
  assert.doesNotMatch(html, /\sstyle\s*=/i, "must not contain inline style attributes");
  assert.doesNotMatch(html, /\son[a-z]+\s*=/i, "must not contain inline event handlers");
  assert.doesNotMatch(html, /https?:\/\//i, "must not reference external URLs");

  // All script tags must have src and empty body
  const scripts = [...html.matchAll(/<script\b([^>]*)>([\s\S]*?)<\/script>/gi)];
  assert.equal(scripts.length, 1);
  assert.equal(scripts[0][2].trim(), "", "script tag must have no inline code");
  assert.match(scripts[0][1], /type="module"/);
  assert.match(scripts[0][1], /src="\.\/app\.js"/);

  // Only allowed stylesheets
  const links = [...html.matchAll(/<link\b[^>]*href="([^"]+)"[^>]*>/gi)].map((m) => m[1]);
  assert.deepEqual(links, ["./ok/ok.css", "./app.css"]);
});

test("HTTP contract & XSS safety: JS files use relative imports and no HTML injection sinks", () => {
  const okJs = fs.readFileSync(path.join(WEB_DIR, "ok.js"), "utf8");
  const appJs = fs.readFileSync(path.join(HELLO_DIR, "app.js"), "utf8");

  assert.match(appJs, /from\s+["']\.\/ok\/ok\.js["']/, "app.js must import ./ok/ok.js relatively");
  assert.doesNotMatch(okJs, /from\s+["']https?:/i, "web/ok.js must have no external imports");

  for (const [name, src] of [["web/ok.js", okJs], ["examples/hello/app.js", appJs]]) {
    assert.doesNotMatch(src, /\binnerHTML\b|\bouterHTML\b|\binsertAdjacentHTML\b|\bdocument\.write\b/, `${name} must not use HTML injection sinks`);
  }
});

test("web/ok.css: scoped opt-in layers, exact OKDisk/OKPhotos & BreadMix Studio tokens, no global resets", () => {
  const css = fs.readFileSync(path.join(WEB_DIR, "ok.css"), "utf8");

  assert.match(css, /@layer\s+ok\.tokens,\s*ok\.base,\s*ok\.components,\s*ok\.utilities;/);

  // Must not contain unscoped global element or wildcard resets
  const stripped = css.replace(/\/\*[\s\S]*?\*\//g, "");
  assert.doesNotMatch(stripped, /(^|[\n}])\s*\*\s*\{/m, "must not reset global *");
  assert.doesNotMatch(stripped, /(^|[\n}])\s*(html|body|button|input|a|p|h1)\s*[,{]/m, "must not apply global element resets");

  // Shared OKDisk / OKPhotos palette tokens
  for (const token of ["#191919", "#111", "#222", "#3a3a3a", "#a3a3a3", "#d4d4d4", "#f2f2f2", "#e8c76c", "#75efa0", "#e07a6c", "0px"]) {
    assert.ok(css.includes(token), `expected OK palette token ${token}`);
  }

  // Alternate BreadMix Studio palette tokens
  for (const token of ['[data-ok-theme="studio"]', "#121211", "#232321", "#34342f", "#f0efec", "#e3a443", "5px", "system-ui"]) {
    assert.ok(css.includes(token), `expected Studio palette token ${token}`);
  }
});

// ---------------------------------------------------------------------------
// 2. web/ok.js Kit Unit Tests
// ---------------------------------------------------------------------------

test("web/ok.js: buildUrl and utf8ByteLength handle relative paths, query encoding, and multibyte UTF-8", () => {
  assert.equal(ok.buildUrl("", "./api/hello"), "./api/hello");
  assert.equal(ok.buildUrl("", "./api/hello", { name: "Ada Lovelace", skip: undefined, nil: null }), "./api/hello?name=Ada+Lovelace");
  assert.equal(ok.buildUrl("http://127.0.0.1:8080/", "./api/status"), "http://127.0.0.1:8080/api/status");
  assert.equal(ok.buildUrl("", "./api/hello?x=1", { name: "Ok" }), "./api/hello?x=1&name=Ok");

  assert.equal(ok.utf8ByteLength("World"), 5);
  assert.equal(ok.utf8ByteLength("é"), 2);
  assert.equal(ok.utf8ByteLength("日"), 3);
  assert.equal(ok.utf8ByteLength("🚀"), 4);
  assert.equal(ok.utf8ByteLength("🚀".repeat(20)), 80);
  assert.equal(ok.utf8ByteLength("🚀".repeat(21)), 84);
});

test("web/ok.js: createClient handles GET/POST JSON, safe HTTP errors, parse errors, network errors, and onExchange", async () => {
  const log = [];
  let mode = "ok";

  const client = ok.createClient({
    onExchange: (rec) => log.push(rec),
    fetch: async (url, init) => {
      if (mode === "ok") {
        return jsonResponse({ echo: url, method: init.method, body: init.body ?? null, headers: init.headers });
      }
      if (mode === "http-json") {
        return jsonResponse({ error: "Name exceeds limit" }, { status: 400, statusText: "Bad Request" });
      }
      if (mode === "http-html") {
        return jsonResponse("<html><body><h1>502 Bad Gateway</h1></body></html>", { status: 502, statusText: "Bad Gateway" });
      }
      if (mode === "bad-json") {
        return jsonResponse("not-valid-json", { status: 200, statusText: "OK" });
      }
      if (mode === "network") {
        throw new TypeError("fetch failed");
      }
      throw new Error("unexpected mode");
    },
  });

  // GET
  const getRes = await client.get("./api/hello", { query: { name: "Grace" } });
  assert.equal(getRes.echo, "./api/hello?name=Grace");
  assert.equal(getRes.method, "GET");
  assert.equal(getRes.headers.Accept, "application/json");

  // POST
  const postRes = await client.post("./api/echo", { count: 2 });
  assert.equal(postRes.method, "POST");
  assert.equal(postRes.headers["Content-Type"], "application/json");
  assert.equal(postRes.body, JSON.stringify({ count: 2 }));

  // HTTP JSON error
  mode = "http-json";
  await assert.rejects(
    () => client.get("./api/hello"),
    (err) => {
      assert.ok(err instanceof ok.OkHttpError);
      assert.equal(err.kind, "http");
      assert.equal(err.status, 400);
      assert.equal(err.message, "Name exceeds limit");
      assert.deepEqual(err.body, { error: "Name exceeds limit" });
      return true;
    },
  );

  // HTTP HTML error does not leak raw HTML
  mode = "http-html";
  await assert.rejects(
    () => client.get("./api/hello"),
    (err) => {
      assert.ok(err instanceof ok.OkHttpError);
      assert.equal(err.kind, "http");
      assert.equal(err.status, 502);
      assert.equal(err.message, "HTTP 502 Bad Gateway");
      assert.doesNotMatch(err.message, /<html>/i);
      return true;
    },
  );

  // Invalid JSON on 200 OK
  mode = "bad-json";
  await assert.rejects(
    () => client.get("./api/hello"),
    (err) => err instanceof ok.OkHttpError && err.kind === "parse" && err.status === 200,
  );

  // Network failure
  mode = "network";
  await assert.rejects(
    () => client.get("./api/hello"),
    (err) => err instanceof ok.OkHttpError && err.kind === "network" && err.status === null,
  );

  assert.equal(log.length, 6);
  assert.equal(log[0].ok, true);
  assert.equal(log[2].status, 400);
  assert.equal(log[5].kind, "network");
});

test("web/ok.js: createClient supports AbortSignal cancellation and timeoutMs", async () => {
  const hangingFetch = (_url, { signal }) =>
    new Promise((_resolve, reject) => {
      const onAbort = () => {
        const err = new Error("Aborted");
        err.name = "AbortError";
        reject(err);
      };
      if (signal.aborted) {
        onAbort();
      } else {
        signal.addEventListener("abort", onAbort, { once: true });
      }
    });

  const client = ok.createClient({ fetch: hangingFetch });

  // Caller abort
  const ac = new AbortController();
  const pending = client.get("./api/hello", { signal: ac.signal });
  ac.abort();
  await assert.rejects(
    () => pending,
    (err) => err instanceof ok.OkHttpError && err.isAbort() && err.kind === "abort",
  );

  // Timeout
  await assert.rejects(
    () => client.get("./api/hello", { timeoutMs: 25 }),
    (err) => err instanceof ok.OkHttpError && err.isTimeout() && err.kind === "timeout",
  );
});

test("web/ok.js: createClient treats late fetch or body completion after abort as abort without emitting ok exchange", async () => {
  const exchanges = [];
  let resolveFetch;
  const lateFetch = () =>
    new Promise((resolve) => {
      resolveFetch = resolve;
    });

  const client1 = ok.createClient({
    fetch: lateFetch,
    onExchange: (rec) => exchanges.push(rec),
  });

  const ac1 = new AbortController();
  const req1 = client1.get("./api/hello", { signal: ac1.signal });
  ac1.abort();
  resolveFetch(jsonResponse({ message: "stale" }));

  await assert.rejects(
    () => req1,
    (err) => err instanceof ok.OkHttpError && err.isAbort() && err.kind === "abort",
  );
  assert.equal(exchanges.length, 1);
  assert.equal(exchanges[0].kind, "abort");
  assert.equal(exchanges[0].ok, false);
  assert.equal(exchanges[0].data, null);

  // Also guard late response.text() completion after abort
  let resolveText;
  const lateBodyFetch = async () => ({
    ok: true,
    status: 200,
    statusText: "OK",
    text: () =>
      new Promise((resolve) => {
        resolveText = resolve;
      }),
  });

  const client2 = ok.createClient({
    fetch: lateBodyFetch,
    onExchange: (rec) => exchanges.push(rec),
  });

  const ac2 = new AbortController();
  const req2 = client2.get("./api/hello", { signal: ac2.signal });
  await new Promise((r) => setTimeout(r, 0));
  ac2.abort();
  resolveText(JSON.stringify({ message: "stale-body" }));

  await assert.rejects(
    () => req2,
    (err) => err instanceof ok.OkHttpError && err.isAbort() && err.kind === "abort",
  );
  assert.equal(exchanges.length, 2);
  assert.equal(exchanges[1].kind, "abort");
  assert.equal(exchanges[1].ok, false);
  assert.equal(exchanges[1].data, null);
});

test("web/ok.js: bindForm.destroy resets busy state during pending submit, ignores late completion, and allows clean remount", async () => {
  const form = new MockElement("form");
  const submitBtn = new MockElement("button");
  submitBtn.textContent = "Greet";

  const busyHistory = [];
  let submitCount = 0;
  let capturedSignal = null;
  let capturedIsCurrent = null;
  let resolveSubmit = null;

  const binding1 = ok.bindForm(form, {
    onBusyChange(busy) {
      busyHistory.push(busy);
      ok.setButtonState(submitBtn, { loading: busy, label: "Greet", loadingLabel: "Sending…" });
    },
    onSubmit({ signal, isCurrent }) {
      submitCount += 1;
      capturedSignal = signal;
      capturedIsCurrent = isCurrent;
      return new Promise((resolve) => {
        resolveSubmit = resolve;
      });
    },
  });

  const submitEv = form.dispatchEvent("submit");
  assert.equal(submitEv.defaultPrevented, true);
  assert.equal(submitCount, 1);
  assert.deepEqual(busyHistory, [true]);
  assert.equal(submitBtn.disabled, true);
  assert.equal(submitBtn.getAttribute("aria-disabled"), "true");
  assert.equal(submitBtn.getAttribute("aria-busy"), "true");
  assert.equal(submitBtn.getAttribute("data-ok-state"), "loading");
  assert.equal(submitBtn.textContent, "Sending…");

  // Destroy during pending submit must abort, detach listener, and reset busy/button state immediately
  binding1.destroy();
  assert.equal(capturedSignal.aborted, true);
  assert.equal(capturedIsCurrent(), false);
  assert.deepEqual(busyHistory, [true, false]);
  assert.equal(submitBtn.disabled, false);
  assert.equal(submitBtn.getAttribute("aria-disabled"), null);
  assert.equal(submitBtn.getAttribute("aria-busy"), null);
  assert.equal(submitBtn.getAttribute("data-ok-state"), null);
  assert.equal(submitBtn.textContent, "Greet");

  // Repeated destroy and post-destroy submit/dispatch must be no-ops
  binding1.destroy();
  await binding1.submit();
  form.dispatchEvent("submit");
  assert.equal(submitCount, 1);
  assert.deepEqual(busyHistory, [true, false]);

  // Late completion of the destroyed submit must not re-fire onBusyChange
  resolveSubmit("late-result");
  await new Promise((r) => setTimeout(r, 0));
  assert.deepEqual(busyHistory, [true, false]);
  assert.equal(capturedIsCurrent(), false);

  // Remounting a new binding on the same form works cleanly
  const remountBusy = [];
  let remountCount = 0;
  const binding2 = ok.bindForm(form, {
    onBusyChange(busy) {
      remountBusy.push(busy);
      ok.setButtonState(submitBtn, { loading: busy, label: "Greet", loadingLabel: "Sending…" });
    },
    async onSubmit() {
      remountCount += 1;
      return "ok";
    },
  });

  form.dispatchEvent("submit");
  await new Promise((r) => setTimeout(r, 0));
  assert.equal(submitCount, 1);
  assert.equal(remountCount, 1);
  assert.deepEqual(remountBusy, [true, false]);
  assert.equal(submitBtn.disabled, false);
  assert.equal(submitBtn.textContent, "Greet");

  binding2.destroy();
});

test("web/ok.js: accessible status, button, field error, theme, and form helpers", async () => {
  // Status helper
  const statusEl = new MockElement("p");
  ok.setStatus(statusEl, { tone: "ok", text: "Hello, World!" });
  assert.equal(statusEl.getAttribute("data-ok-tone"), "ok");
  assert.equal(statusEl.getAttribute("role"), "status");
  assert.equal(statusEl.getAttribute("aria-live"), "polite");
  assert.equal(statusEl.getAttribute("aria-busy"), null);
  assert.equal(statusEl.textContent, "Hello, World!");

  ok.setStatus(statusEl, { tone: "error", text: "Bad request" });
  assert.equal(statusEl.getAttribute("role"), "alert");
  assert.equal(statusEl.getAttribute("aria-live"), "assertive");

  ok.setStatus(statusEl, { tone: "busy", text: "Working…", busy: true });
  assert.equal(statusEl.getAttribute("aria-busy"), "true");

  // Button helper
  const btn = new MockElement("button");
  btn.textContent = "Greet";
  ok.setButtonState(btn, { loading: true, loadingLabel: "Sending…" });
  assert.equal(btn.disabled, true);
  assert.equal(btn.getAttribute("aria-busy"), "true");
  assert.equal(btn.getAttribute("data-ok-state"), "loading");
  assert.equal(btn.textContent, "Sending…");

  ok.setButtonState(btn, { loading: false });
  assert.equal(btn.disabled, false);
  assert.equal(btn.getAttribute("aria-busy"), null);
  assert.equal(btn.getAttribute("data-ok-state"), null);
  assert.equal(btn.textContent, "Greet");

  // Field error helper preserves existing aria-describedby
  const input = new MockElement("input", { "aria-describedby": "hint-id" });
  const errEl = new MockElement("p", { id: "err-id" });
  ok.setFieldError(input, errEl, "Too long");
  assert.equal(input.getAttribute("aria-invalid"), "true");
  assert.equal(input.getAttribute("aria-describedby"), "hint-id err-id");
  assert.equal(errEl.textContent, "Too long");

  ok.setFieldError(input, errEl, "");
  assert.equal(input.getAttribute("aria-invalid"), null);
  assert.equal(input.getAttribute("aria-describedby"), "hint-id");
  assert.equal(errEl.textContent, "");

  // Theme controller (extensible + resilient storage)
  const root = new MockElement("html");
  const throwingStorage = {
    getItem() {
      throw new Error("blocked");
    },
    setItem() {
      throw new Error("blocked");
    },
  };
  const tc = ok.createThemeController({
    root,
    themes: ["ok", "studio", "custom"],
    defaultTheme: "ok",
    storage: throwingStorage,
  });
  assert.equal(tc.get(), "ok");
  assert.equal(root.getAttribute("data-ok-theme"), "ok");
  tc.toggle();
  assert.equal(tc.get(), "studio");
  tc.apply("custom");
  assert.equal(tc.get(), "custom");
  assert.equal(root.getAttribute("data-ok-theme"), "custom");
});

// ---------------------------------------------------------------------------
// 3. examples/hello/app.js Integration Tests (Mocked C Backend)
// ---------------------------------------------------------------------------

test("Hello demo: boots with /api/status and /api/hello default World, and populates inspector", async () => {
  const dom = createMockHelloDom();
  const storage = createMemoryStorage();
  const { fetchMock, requests } = createContractBackendMock();

  const app = hello.mountHelloApp({ root: dom.root, fetch: fetchMock, storage, autoLoad: true });
  await app.ready;

  assert.equal(dom.statusBtn.getAttribute("data-ok-tone"), "ok");
  assert.equal(dom.statusText.textContent, "online · v0.1.0");
  assert.equal(dom.resultBox.getAttribute("data-ok-tone"), "ok");
  assert.equal(dom.outputEl.textContent, "Hello, World!");
  assert.match(dom.metaEl.textContent, /^v0\.1\.0 · \d+ ms$/);

  assert.equal(requests.length, 2);
  assert.ok(requests.some((r) => r.url === "./api/status"));
  assert.ok(requests.some((r) => r.url === "./api/hello"));

  // Inspector displays actual request/response JSON
  assert.match(dom.inspectUrl.textContent, /^GET \.\/api\/(hello|status)$/);
  assert.doesNotThrow(() => JSON.parse(dom.inspectBody.textContent));

  app.destroy();
});

test("Hello demo: submits custom name, displays HTML-like input as plain text, and updates inspector", async () => {
  const dom = createMockHelloDom();
  const { fetchMock } = createContractBackendMock();
  const app = hello.mountHelloApp({ root: dom.root, fetch: fetchMock, storage: createMemoryStorage(), autoLoad: false });

  const xssAttempt = `<script>alert("x")</script>`;
  dom.input.value = xssAttempt;
  dom.input.dispatchEvent("input");

  assert.equal(dom.bytesEl.textContent, `${ok.utf8ByteLength(xssAttempt)} / 80 B`);
  assert.equal(dom.input.getAttribute("aria-invalid"), null);

  await app.greet();

  // Plain text rendered via textContent (MockElement throws on any innerHTML write)
  assert.equal(dom.outputEl.textContent, `Hello, ${xssAttempt}!`);
  assert.equal(dom.resultBox.getAttribute("data-ok-tone"), "ok");
  assert.equal(dom.inspectUrl.textContent, `GET ./api/hello?${new URLSearchParams({ name: xssAttempt }).toString()}`);
  assert.deepEqual(JSON.parse(dom.inspectBody.textContent), {
    message: `Hello, ${xssAttempt}!`,
    version: "0.1.0",
  });

  app.destroy();
});

test("Hello demo: enforces 80 UTF-8 byte boundary (including multibyte emoji)", async () => {
  const dom = createMockHelloDom();
  const { fetchMock, requests } = createContractBackendMock();
  const app = hello.mountHelloApp({ root: dom.root, fetch: fetchMock, storage: createMemoryStorage(), autoLoad: false });

  // 21 4-byte emoji = 84 UTF-8 bytes (even though JS string length is 42)
  dom.input.value = "🚀".repeat(21);
  dom.input.dispatchEvent("input");
  assert.equal(dom.bytesEl.textContent, "84 / 80 B");
  assert.equal(dom.bytesEl.getAttribute("data-ok-tone"), "error");
  assert.equal(dom.input.getAttribute("aria-invalid"), "true");
  assert.match(dom.errorEl.textContent, /80 UTF-8 bytes/);

  await app.greet();
  assert.equal(requests.length, 0, "invalid >80 byte input should not hit backend");
  assert.equal(dom.input.focused, true);

  // 20 4-byte emoji = exactly 80 UTF-8 bytes -> allowed
  dom.input.value = "🚀".repeat(20);
  dom.input.dispatchEvent("input");
  assert.equal(dom.bytesEl.textContent, "80 / 80 B");
  assert.equal(dom.input.getAttribute("aria-invalid"), null);

  await app.greet();
  assert.equal(requests.length, 1);
  assert.equal(dom.outputEl.textContent, `Hello, ${"🚀".repeat(20)}!`);

  app.destroy();
});

test("Hello demo: surfaces server JSON errors and offline network failures cleanly", async () => {
  const dom = createMockHelloDom();
  let failMode = "server-400";

  const { fetchMock } = createContractBackendMock({
    onRequest: async (url) => {
      if (failMode === "server-400" && url.startsWith("./api/hello")) {
        return jsonResponse({ error: "invalid control characters in name" }, { status: 400, statusText: "Bad Request" });
      }
      if (failMode === "offline") {
        throw new TypeError("connection refused");
      }
      return undefined;
    },
  });

  const app = hello.mountHelloApp({ root: dom.root, fetch: fetchMock, storage: createMemoryStorage(), autoLoad: false });

  dom.input.value = "Ada";
  await app.greet();
  assert.equal(dom.resultBox.getAttribute("data-ok-tone"), "error");
  assert.equal(dom.outputEl.textContent, "invalid control characters in name");
  assert.equal(dom.outputEl.getAttribute("role"), "alert");
  assert.equal(dom.inspectStatus.getAttribute("data-ok-tone"), "error");
  assert.deepEqual(JSON.parse(dom.inspectBody.textContent), { error: "invalid control characters in name" });

  failMode = "offline";
  await app.checkStatus();
  assert.equal(dom.statusBtn.getAttribute("data-ok-tone"), "error");
  assert.equal(dom.statusText.textContent, "offline");

  await app.greet();
  assert.equal(dom.resultBox.getAttribute("data-ok-tone"), "error");
  assert.equal(dom.outputEl.textContent, "Unable to reach server");

  app.destroy();
});

test("Hello demo: cancels superseded in-flight greeting requests so latest input wins", async () => {
  const dom = createMockHelloDom();
  const resolvers = [];
  let abortedCount = 0;

  const fetchMock = (url, { signal }) =>
    new Promise((resolve, reject) => {
      signal.addEventListener("abort", () => {
        abortedCount += 1;
        const err = new Error("Aborted");
        err.name = "AbortError";
        reject(err);
      });
      resolvers.push({ url, resolve });
    });

  const app = hello.mountHelloApp({ root: dom.root, fetch: fetchMock, storage: createMemoryStorage(), autoLoad: false });

  dom.input.value = "First";
  const firstRun = app.greet();
  assert.equal(dom.submitBtn.disabled, true);
  assert.equal(dom.submitBtn.getAttribute("data-ok-state"), "loading");
  assert.equal(dom.submitBtn.textContent, "Sending…");

  dom.input.value = "Second";
  const secondRun = app.greet();
  assert.equal(abortedCount, 1, "starting second submit must abort first in-flight request");

  resolvers[1].resolve(jsonResponse({ message: "Hello, Second!", version: "0.1.0" }));
  await Promise.all([firstRun, secondRun]);

  assert.equal(dom.outputEl.textContent, "Hello, Second!");
  assert.equal(dom.submitBtn.disabled, false);
  assert.equal(dom.submitBtn.textContent, "Greet");

  app.destroy();
});

test("Hello demo: visible theme switch toggles between OK and Studio themes and persists selection", async () => {
  const dom = createMockHelloDom();
  const storage = createMemoryStorage();
  const { fetchMock } = createContractBackendMock();

  const app = hello.mountHelloApp({ root: dom.root, fetch: fetchMock, storage, autoLoad: false });

  assert.equal(app.getTheme(), "ok");
  assert.equal(dom.root.getAttribute("data-ok-theme"), "ok");
  assert.equal(dom.themeOk.getAttribute("aria-pressed"), "true");
  assert.equal(dom.themeStudio.getAttribute("aria-pressed"), "false");

  // Click Studio
  dom.themeStudio.dispatchEvent("click");
  assert.equal(app.getTheme(), "studio");
  assert.equal(dom.root.getAttribute("data-ok-theme"), "studio");
  assert.equal(dom.themeOk.getAttribute("aria-pressed"), "false");
  assert.equal(dom.themeStudio.getAttribute("aria-pressed"), "true");
  assert.equal(storage.dump()["okcore.hello.theme"], "studio");

  // Re-mounting restores persisted Studio theme
  app.destroy();
  const dom2 = createMockHelloDom();
  const app2 = hello.mountHelloApp({ root: dom2.root, fetch: fetchMock, storage, autoLoad: false });
  assert.equal(app2.getTheme(), "studio");
  assert.equal(dom2.root.getAttribute("data-ok-theme"), "studio");
  assert.equal(dom2.themeStudio.getAttribute("aria-pressed"), "true");

  // Click status refresh button inside inspector
  dom2.pingBtn.dispatchEvent("click");
  await new Promise((r) => setTimeout(r, 0));
  assert.equal(dom2.inspectUrl.textContent, "GET ./api/status");
  assert.deepEqual(JSON.parse(dom2.inspectBody.textContent), { ok: true, version: "0.1.0" });

  app2.destroy();
});

test("Hello demo: destroy during pending submit restores button state and remount ignores late completion including inspector", async () => {
  const dom = createMockHelloDom();
  const storage = createMemoryStorage();

  const firstRequests = [];
  let resolveFirstFetch = null;
  // Intentionally ignores AbortSignal to test late completion after destroy + remount
  const firstFetch = (url, init = {}) =>
    new Promise((resolve) => {
      firstRequests.push({ url, signal: init.signal });
      resolveFirstFetch = resolve;
    });

  const app1 = hello.mountHelloApp({ root: dom.root, fetch: firstFetch, storage, autoLoad: false });

  dom.input.value = "First";
  const firstRun = app1.greet();
  assert.equal(firstRequests.length, 1);
  assert.equal(dom.submitBtn.disabled, true);
  assert.equal(dom.submitBtn.getAttribute("aria-disabled"), "true");
  assert.equal(dom.submitBtn.getAttribute("aria-busy"), "true");
  assert.equal(dom.submitBtn.getAttribute("data-ok-state"), "loading");
  assert.equal(dom.submitBtn.textContent, "Sending…");

  // Teardown while submit is still pending must restore button state immediately
  app1.destroy();
  assert.equal(firstRequests[0].signal.aborted, true);
  assert.equal(dom.submitBtn.disabled, false);
  assert.equal(dom.submitBtn.getAttribute("aria-disabled"), null);
  assert.equal(dom.submitBtn.getAttribute("aria-busy"), null);
  assert.equal(dom.submitBtn.getAttribute("data-ok-state"), null);
  assert.equal(dom.submitBtn.textContent, "Greet");

  // Unmounted form submit must not invoke destroyed handler
  dom.form.dispatchEvent("submit");
  assert.equal(firstRequests.length, 1);

  // Remount onto the same DOM and complete a new submit via form submission
  const { fetchMock: secondFetch, requests: secondRequests } = createContractBackendMock();
  const app2 = hello.mountHelloApp({ root: dom.root, fetch: secondFetch, storage, autoLoad: false });

  dom.input.value = "Second";
  dom.form.dispatchEvent("submit");
  await new Promise((r) => setTimeout(r, 0));

  assert.equal(firstRequests.length, 1);
  assert.equal(secondRequests.length, 1);
  assert.equal(dom.outputEl.textContent, "Hello, Second!");
  assert.equal(dom.resultBox.getAttribute("data-ok-tone"), "ok");
  assert.equal(dom.submitBtn.disabled, false);
  assert.equal(dom.submitBtn.textContent, "Greet");
  assert.equal(dom.inspectUrl.textContent, "GET ./api/hello?name=Second");
  assert.equal(dom.inspectStatus.getAttribute("data-ok-tone"), "ok");
  assert.deepEqual(JSON.parse(dom.inspectBody.textContent), {
    message: "Hello, Second!",
    version: "0.1.0",
  });

  // Late completion of destroyed app1's fetch must not overwrite output, button, or inspector
  resolveFirstFetch(jsonResponse({ message: "Hello, First!", version: "0.1.0" }));
  await firstRun;

  assert.equal(dom.outputEl.textContent, "Hello, Second!");
  assert.equal(dom.resultBox.getAttribute("data-ok-tone"), "ok");
  assert.equal(dom.submitBtn.disabled, false);
  assert.equal(dom.submitBtn.getAttribute("aria-busy"), null);
  assert.equal(dom.submitBtn.getAttribute("data-ok-state"), null);
  assert.equal(dom.submitBtn.textContent, "Greet");
  assert.equal(dom.inspectUrl.textContent, "GET ./api/hello?name=Second");
  assert.match(dom.inspectSummary.textContent, /^GET \.\/api\/hello\?name=Second/);
  assert.equal(dom.inspectStatus.getAttribute("data-ok-tone"), "ok");
  assert.deepEqual(JSON.parse(dom.inspectBody.textContent), {
    message: "Hello, Second!",
    version: "0.1.0",
  });

  app2.destroy();
});
