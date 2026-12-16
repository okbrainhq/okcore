import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

const TOOL = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "tools", "ok-compare.mjs");

async function listen(srv) {
  let conns = 0;
  srv.on("connection", () => { conns += 1; });
  await new Promise((res, rej) => srv.on("error", rej).listen(0, "127.0.0.1", res));
  return { port: srv.address().port, conns: () => conns, close: () => new Promise((r) => { srv.closeAllConnections?.(); srv.close(r); }) };
}

function send(res, ct, body) {
  const buf = Buffer.isBuffer(body) ? body : Buffer.from(body);
  res.writeHead(200, { "Content-Type": ct, "Content-Length": buf.length }).end(buf);
}

function runCli(args) {
  return new Promise((resolve, reject) => {
    const child = spawn(process.execPath, [TOOL, ...args], { stdio: ["ignore", "pipe", "pipe"] });
    let stdout = "", stderr = "";
    child.stdout.on("data", (d) => { stdout += d; });
    child.stderr.on("data", (d) => { stderr += d; });
    child.on("error", reject).on("close", (code) => resolve({ code, stdout, stderr }));
  });
}

async function withEnv(cDef, goDef, fn) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "ok-cmp-"));
  const write = (name, body) => { const f = path.join(dir, name); fs.writeFileSync(f, body); return f; };
  const cSrv = cDef ? await listen(cDef) : null;
  const goSrv = goDef ? await listen(goDef) : null;
  const run = (file, extra = []) => runCli(["--c", `${cSrv.port}`, "--go", `${goSrv.port}`, "--paths", file, ...extra]);
  try {
    return await fn({ write, cSrv, goSrv, run });
  } finally {
    await Promise.all([cSrv?.close(), goSrv?.close()]);
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

test("CLI validates ports, counts, flags, and literal absolute paths", () => withEnv(null, null, async ({ write }) => {
  const ok = write("ok.txt", "/api\n");
  const base = ["--c", "8081", "--go", "8082", "--paths", ok];
  const badArgs = [
    ["--go", "8082", "--paths", ok], ["--c", "0", "--go", "8082", "--paths", ok],
    ["--c", "65536", "--go", "8082", "--paths", ok], [...base, "--rounds", "0"],
    [...base, "--concurrency", "1,1"], [...base, "--rounds", "500", "--requests", "1000", "--concurrency", "1"],
    [...base, "--bogus", "1"],
  ];
  for (const args of badArgs) {
    const r = await runCli(args);
    assert.equal(r.code, 2, `expected exit 2 for ${args.join(" ")}`);
    assert.equal(r.stdout, "");
  }
  const badFiles = ["", "\n", "/a\n\n/b\n", "rel\n", "http://127.0.0.1/a\n", "//host/a\n", "/a b\n", "/a#b\n", `/${"a".repeat(2049)}\n`];
  for (let i = 0; i < badFiles.length; i++) {
    const r = await runCli(["--c", "8081", "--go", "8082", "--paths", write(`bad${i}.txt`, badFiles[i])]);
    assert.equal(r.code, 2, `expected exit 2 for bad path case ${i}`);
  }
}));

test("happy path: preflight, warmup, alternating rounds, new connections, and post-warmup totals", () => {
  const bin = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x00, 0xff]);
  const logs = { c: [], go: [] };
  let tick = 0;
  const makeHandler = (side) => (req, res) => {
    logs[side].push({ url: req.url, conn: req.headers.connection });
    if (req.url === "/api/disk?dir=%2Fmnt") {
      const n = ++tick;
      const obj = side === "c"
        ? { ok: true, used_bytes: 100 + n, vols: [{ id: "a", free_bytes: 500 - n, available_bytes: 490 - n, total: 600 }] }
        : { vols: [{ total: 600, available_bytes: 400 - n, free_bytes: 410 - n, id: "a" }], used_bytes: 190 + n, ok: true };
      return send(res, side === "c" ? "application/json" : "application/json; charset=utf-8", JSON.stringify(obj));
    }
    send(res, "application/octet-stream", bin);
  };
  return withEnv(http.createServer(makeHandler("c")), http.createServer(makeHandler("go")), async ({ write, cSrv, goSrv, run }) => {
    const r = await run(write("paths.txt", "/api/disk?dir=%2Fmnt\n/asset/thumb.bin\n"), ["--rounds", "4", "--requests", "6", "--concurrency", "1,2"]);
    assert.equal(r.code, 0, r.stderr);
    assert.equal(r.stderr, "");
    const j = JSON.parse(r.stdout);
    assert.deepEqual([j.ok, j.host, j.connection_mode, j.preflight.ok, j.warmup.ok], [true, "127.0.0.1", "new_connection_per_request", true, true]);
    assert.ok(j.limitations.some((l) => /new TCP\/HTTP connection/i.test(l)));
    assert.ok(j.limitations.some((l) => /general parity/i.test(l)));
    assert.deepEqual(j.results.map((x) => x.concurrency), [1, 2]);
    for (const lvl of j.results) {
      assert.deepEqual(lvl.rounds.map((x) => x.order), [["c", "go"], ["go", "c"], ["c", "go"], ["go", "c"]]);
      assert.deepEqual([lvl.c.requests, lvl.go.requests], [24, 24]);
      assert.ok(lvl.c.requests_per_sec > 0 && lvl.c.p50_ms <= lvl.c.p95_ms && lvl.c.p95_ms <= lvl.c.p99_ms);
      assert.ok(lvl.ratios.c_to_go_requests_per_sec > 0);
    }
    assert.deepEqual([j.totals.c.requests, j.totals.go.requests], [48, 48]);
    assert.ok(j.totals.c.requests_per_sec > 0 && j.totals.ratios.c_to_go_requests_per_sec > 0);
    assert.deepEqual([cSrv.conns(), goSrv.conns()], [54, 54]);
    assert.ok(logs.c.every((e) => e.conn === "close") && logs.c.some((e) => e.url === "/api/disk?dir=%2Fmnt"));
  });
});

test("preflight rejects redirects, type/binary/JSON diffs, and invalid/missing volatile keys", () => {
  let mode = "redirect";
  const cSrv = http.createServer((req, res) =>
    req.url === "/bin" ? send(res, "application/octet-stream", "ABCD") : send(res, "application/json", '{"ok":true,"used_bytes":10}'));
  const goSrv = http.createServer((req, res) => {
    if (mode === "redirect") return res.writeHead(302, { Location: "/x", "Content-Length": 0 }).end();
    const map = {
      ctype: ["text/plain", '{"ok":true,"used_bytes":10}'],
      binary: ["application/octet-stream", "ABXD"],
      json: ["application/json", '{"ok":false,"used_bytes":99}'],
      badType: ["application/json", '{"ok":true,"used_bytes":"99"}'],
      missingKey: ["application/json", '{"ok":true}'],
      volatile: ["application/json", '{"ok":true,"used_bytes":99}'],
    };
    send(res, ...map[mode]);
  });
  return withEnv(cSrv, goSrv, async ({ write, run }) => {
    const jFile = write("j.txt", "/api\n"), bFile = write("b.txt", "/bin\n");
    const cases = [
      ["redirect", jFile, [], /HTTP 302/], ["ctype", jFile, [], /Content-Type mismatch/],
      ["binary", bFile, [], /binary mismatch at byte 2/], ["json", jFile, [], /\$\.ok/],
      ["badType", jFile, [], /\$\.used_bytes/], ["missingKey", jFile, [], /key set mismatch/],
      ["volatile", jFile, ["--ignore-keys", ""], /\$\.used_bytes/],
    ];
    for (const [m, file, extra, re] of cases) {
      mode = m;
      const r = await run(file, ["--rounds", "1", "--requests", "2", "--concurrency", "1", ...extra]);
      assert.equal(r.code, 1, `expected fail for ${m}`);
      const j = JSON.parse(r.stdout);
      assert.equal(j.ok, false);
      assert.match(j.errors[0].message, re);
    }
  });
});

test("timing fails fast on truncated bodies, unframed responses, 500s, bad JSON, max-bytes, and timeout", () => {
  let fault = "none", hits = 0;
  const raw = (st, hdrs, body) => `HTTP/1.1 ${st}\r\n${hdrs}\r\nConnection: close\r\n\r\n${body}`;
  const wire = {
    "trunc-cl": raw("200 OK", "Content-Type: application/octet-stream\r\nContent-Length: 10", "0123"),
    "trunc-chunked": raw("200 OK", "Content-Type: application/octet-stream\r\nTransfer-Encoding: chunked", "4\r\n0123\r\n"),
    unframed: raw("200 OK", "Content-Type: application/octet-stream", "0123456789"),
    "status-500": raw("500 Error", "Content-Type: text/plain\r\nContent-Length: 4", "fail"),
    "ctype-drift": raw("200 OK", "Content-Type: text/plain\r\nContent-Length: 10", "0123456789"),
    "bad-json": raw("200 OK", "Content-Type: application/json\r\nContent-Length: 6", '{"ok":'),
    "max-bytes": raw("200 OK", "Content-Type: application/octet-stream\r\nContent-Length: 64", "x".repeat(64)),
  };
  const cSrv = http.createServer((req, res) =>
    req.url === "/bin" ? send(res, "application/octet-stream", "0123456789") : send(res, "application/json", '{"ok":true}'));
  const goSrv = net.createServer((sock) => {
    sock.on("error", () => {}); // the tool aborts mid-fault; client RSTs must not crash the test process
    let buf = "";
    sock.on("data", (d) => {
      buf += d.toString("latin1");
      if (!buf.includes("\r\n\r\n")) return;
      if (++hits >= 6) {
        if (fault === "timeout") { setTimeout(() => sock.destroy(), 400).unref(); return; }
        if (wire[fault]) return sock.end(wire[fault]);
      }
      const [ct, body] = buf.startsWith("GET /bin ") ? ["application/octet-stream", "0123456789"] : ["application/json", '{"ok":true}'];
      sock.end(raw("200 OK", `Content-Type: ${ct}\r\nContent-Length: ${body.length}`, body));
    });
  });
  return withEnv(cSrv, goSrv, async ({ write, run }) => {
    const bFile = write("b.txt", "/bin\n"), jFile = write("j.txt", "/api\n");
    const cases = [
      ["trunc-cl", bFile, "1", [], /truncated|closed|aborted|reset|ECONNRESET/i],
      ["trunc-chunked", bFile, "4", [], /truncated|closed|aborted|reset|ECONNRESET/i],
      ["unframed", bFile, "1", [], /missing Content-Length/i], ["status-500", bFile, "1", [], /HTTP 500/],
      ["ctype-drift", bFile, "1", [], /Content-Type mismatch/], ["bad-json", jFile, "1", [], /invalid UTF-8 JSON/],
      ["max-bytes", bFile, "1", ["--max-bytes", "32"], /max-bytes/], ["timeout", bFile, "1", ["--timeout-ms", "100"], /timed out/],
    ];
    for (const [m, file, conc, extra, re] of cases) {
      fault = m; hits = 0;
      const r = await run(file, ["--rounds", "1", "--requests", "4", "--concurrency", conc, ...extra]);
      assert.equal(r.code, 1, `expected fail for ${m}`);
      const j = JSON.parse(r.stdout);
      assert.deepEqual([j.ok, j.preflight.ok, j.errors[0].phase], [false, true, "timing"]);
      assert.match(j.errors[0].message, re);
    }
  });
});

test("--disk-admin sends fixed X-OKDisk-Admin: 1 on every request to both servers; never by default", () => {
  const seen = { c: [], go: [] };
  const handler = (side) => (req, res) => {
    seen[side].push(req.headers["x-okdisk-admin"]);
    send(res, "application/json", '{"ok":true}');
  };
  return withEnv(http.createServer(handler("c")), http.createServer(handler("go")), async ({ write, run }) => {
    const file = write("p.txt", "/api/a\n/api/b\n");
    const args = ["--rounds", "2", "--requests", "3", "--concurrency", "1,2"];
    let r = await run(file, args);
    assert.equal(r.code, 0, r.stderr);
    assert.equal(JSON.parse(r.stdout).workload.disk_admin, false);
    assert.ok(seen.c.length > 0 && seen.go.length > 0);
    assert.ok([...seen.c, ...seen.go].every((h) => h === undefined), "header must not be sent by default");
    seen.c = []; seen.go = [];
    r = await run(file, [...args, "--disk-admin"]);
    assert.equal(r.code, 0, r.stderr);
    assert.equal(JSON.parse(r.stdout).workload.disk_admin, true);
    // preflight 2 + warmup 3 + timed 2 rounds * 3 requests * 2 levels = 17 per server
    assert.deepEqual([seen.c.length, seen.go.length], [17, 17]);
    assert.ok([...seen.c, ...seen.go].every((h) => h === "1"));
    for (const bad of [["--disk-admin=1"], ["--disk-admin=0"], ["--disk-admin", "--header", "X-A: 1"]]) {
      const b = await run(file, [...args, ...bad]);
      assert.equal(b.code, 2, `expected exit 2 for ${bad.join(" ")}`);
      assert.equal(b.stdout, "");
    }
  });
});
