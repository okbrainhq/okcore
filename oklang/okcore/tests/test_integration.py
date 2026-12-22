#!/usr/bin/env python3
"""
Executable end-to-end integration tests for the OkLang-driven OkCore Linux app.

Spawns only its own child `okcore-app` processes bound to ephemeral loopback
(127.0.0.1:0) and cleans up only those exact PIDs on exit.
"""

import argparse
import concurrent.futures
import http.client
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time


def http_req(port, method, path, headers=None, timeout=5.0):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        conn.request(method, path, headers=headers or {})
        resp = conn.getresponse()
        body = resp.read()
        hdrs = {k.lower(): v for k, v in resp.getheaders()}
        return resp.status, hdrs, body
    finally:
        conn.close()


def http_json(port, method, path, headers=None):
    status, hdrs, body = http_req(port, method, path, headers=headers)
    data = json.loads(body.decode("utf-8")) if body else None
    return status, hdrs, data


def wait_port_file(port_file, proc, timeout=5.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"server exited prematurely with code {proc.returncode}")
        if os.path.exists(port_file):
            with open(port_file, "r", encoding="utf-8") as fp:
                txt = fp.read().strip()
            if txt.isdigit():
                port = int(txt)
                if 0 < port <= 65535:
                    return port
        time.sleep(0.01)
    raise RuntimeError("timed out waiting for ephemeral port file")


def poll_job_until(port, job_id, predicate, timeout=5.0):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        status, _, data = http_json(port, "GET", f"/api/jobs/status?id={job_id}")
        assert status == 200, f"expected 200 polling job {job_id}, got {status}: {data}"
        last = data
        if predicate(data):
            return data
        time.sleep(0.015)
    raise AssertionError(f"timed out waiting for job {job_id}; last status={last}")


def stop_owned_child(proc):
    if proc is None or proc.poll() is not None:
        return
    try:
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=3.0)
    except Exception:
        try:
            proc.kill()
            proc.wait(timeout=2.0)
        except Exception:
            pass


def run_http_lifecycle_suite(binary, tmpdir):
    port_file = os.path.join(tmpdir, "app1.port")
    proc = subprocess.Popen(
        [binary, "--port", "0", "--workers", "4", "--port-file", port_file],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        port = wait_port_file(port_file, proc)
        url_line = proc.stdout.readline().strip()
        m = re.match(r"^http://127\.0\.0\.1:(\d+)/$", url_line)
        assert m and int(m.group(1)) == port, f"bad stdout URL: {url_line!r} vs port {port}"

        # 1. GET /health and HEAD /health
        st, hdrs, data = http_json(port, "GET", "/health")
        assert st == 200, f"/health status={st}"
        assert data["ok"] is True
        assert data["service"] == "okcore-oklang-app"
        assert data["port"] == port
        assert data["jobs_ready"] is True
        assert data["stopping"] is False
        assert hdrs.get("x-oklang-app") == "okcore-oklang-app"

        st, hdrs, body = http_req(port, "HEAD", "/health")
        assert st == 200 and body == b"" and int(hdrs.get("content-length", "0")) > 0

        # 2. GET /api/info with query parameters, headers, defaults and validation
        st, hdrs, data = http_json(
            port,
            "GET",
            "/api/info?name=OkCore&count=7&verbose=true",
            headers={"X-Client": "oklang-test"},
        )
        assert st == 200
        assert data == {
            "name": "OkCore",
            "count": 7,
            "doubled": 14,
            "verbose": True,
            "client_tagged": True,
        }, f"unexpected /api/info: {data}"
        assert hdrs.get("x-oklang-route") == "info"

        st, _, data = http_json(port, "GET", "/api/info")
        assert st == 200 and data["name"] == "world" and data["count"] == 1 and data["doubled"] == 2

        for bad_q in ("count=abc", "count=0", "count=9999", "name=%ZZ"):
            st, _, data = http_json(port, "GET", f"/api/info?{bad_q}")
            assert st == 400, f"expected 400 for {bad_q}, got {st}: {data}"

        # 3. Invalid routes and wrong methods
        st, _, _ = http_json(port, "GET", "/does-not-exist")
        assert st == 404
        st, _, _ = http_json(port, "POST", "/does-not-exist")
        assert st == 404

        st, hdrs, _ = http_json(port, "GET", "/api/jobs/start")
        assert st == 405 and "POST" in hdrs.get("allow", "")

        st, hdrs, _ = http_json(port, "POST", "/health")
        assert st == 405 and "GET" in hdrs.get("allow", "")

        st, hdrs, _ = http_json(port, "DELETE", "/health")
        assert st == 405 and "GET" in hdrs.get("allow", "")

        st, _, _ = http_json(port, "GET", "/api/jobs/status")
        assert st == 400
        st, _, _ = http_json(port, "GET", "/api/jobs/status?id=99999")
        assert st == 404
        st, _, _ = http_json(port, "POST", "/api/jobs/start?kind=nonexistent")
        assert st == 400
        st, _, _ = http_json(port, "POST", "/api/jobs/cancel?id=99999")
        assert st == 404

        # 4. Compute job (`for` loop): start -> progress -> done -> cancel returns 409
        st, _, started = http_json(port, "POST", "/api/jobs/start?kind=compute&steps=6&delay_ms=15")
        assert st == 202 and started["job_id"] > 0 and started["status"] == "queued"
        compute_id = started["job_id"]

        final_compute = poll_job_until(port, compute_id, lambda d: d["state"] == "done")
        assert final_compute["done"] == 6
        assert final_compute["total"] == 6
        assert final_compute["percent"] == 100
        assert final_compute["cancelling"] is False

        st, _, raw = http_json(port, "GET", f"/api/jobs/raw?id={compute_id}")
        assert st == 200 and raw["kind"] == "compute" and raw["state"] == "done" and raw["message"] == "completed"

        st, _, _ = http_json(port, "POST", f"/api/jobs/cancel?id={compute_id}")
        assert st == 409, f"cancelling finished job should return 409, got {st}"

        # 5. Failing job: start -> failed
        st, _, started = http_json(port, "POST", "/api/jobs/start?kind=fail&steps=3&delay_ms=10")
        assert st == 202
        fail_id = started["job_id"]
        final_fail = poll_job_until(port, fail_id, lambda d: d["state"] == "failed")
        assert final_fail["done"] == 1 and final_fail["total"] == 3
        st, _, raw_fail = http_json(port, "GET", f"/api/jobs/raw?id={fail_id}")
        assert st == 200 and raw_fail["state"] == "failed" and raw_fail["message"] == "intentional failure"

        # 6. Running wait job (`while` loop): start -> running -> cooperative cancel -> cancelled
        st, _, started = http_json(port, "POST", "/api/jobs/start?kind=wait&steps=200&delay_ms=50")
        assert st == 202
        wait_id = started["job_id"]
        poll_job_until(port, wait_id, lambda d: d["state"] == "running")

        t0 = time.monotonic()
        st, _, cancel_res = http_json(port, "POST", f"/api/jobs/cancel?id={wait_id}")
        assert st == 200 and cancel_res["cancelled"] is True
        final_wait = poll_job_until(port, wait_id, lambda d: d["state"] == "cancelled")
        cancel_elapsed = time.monotonic() - t0
        assert final_wait["cancelling"] is False
        assert cancel_elapsed < 1.5, f"cancellation took too long: {cancel_elapsed:.3f}s"

        # 7. Queued job cancellation (occupy both workers, queue a 3rd, cancel queued 3rd)
        st, _, s1 = http_json(port, "POST", "/api/jobs/start?kind=wait&steps=200&delay_ms=50")
        st2, _, s2 = http_json(port, "POST", "/api/jobs/start?kind=wait&steps=200&delay_ms=50")
        assert st == 202 and st2 == 202
        w1, w2 = s1["job_id"], s2["job_id"]
        poll_job_until(port, w1, lambda d: d["state"] == "running")
        poll_job_until(port, w2, lambda d: d["state"] == "running")

        st3, _, s3 = http_json(port, "POST", "/api/jobs/start?kind=compute&steps=20&delay_ms=20")
        assert st3 == 202
        q3 = s3["job_id"]
        st_c, _, _ = http_json(port, "POST", f"/api/jobs/cancel?id={q3}")
        assert st_c == 200
        q3_final = poll_job_until(port, q3, lambda d: d["state"] == "cancelled")
        assert q3_final["done"] == 0, f"queued cancelled job should have done=0, got {q3_final}"

        for wid in (w1, w2):
            st_w, _, _ = http_json(port, "POST", f"/api/jobs/cancel?id={wid}")
            assert st_w == 200
            poll_job_until(port, wid, lambda d: d["state"] == "cancelled")

        # 8. Concurrent HTTP requests
        def fetch_info(i):
            c_st, _, c_data = http_json(port, "GET", f"/api/info?name=u{i}&count={i + 1}")
            assert c_st == 200 and c_data["name"] == f"u{i}" and c_data["doubled"] == 2 * (i + 1)

        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            futs = [pool.submit(fetch_info, i) for i in range(16)]
            for fut in futs:
                fut.result()

        # 9. Verify jobs list and health summary counts
        st, _, jobs_list = http_json(port, "GET", "/api/jobs")
        assert st == 200 and "jobs" in jobs_list and len(jobs_list["jobs"]) == 6

        st, _, health = http_json(port, "GET", "/health")
        assert st == 200
        assert health["jobs_submitted"] == 6
        assert health["jobs_done"] == 1
        assert health["jobs_failed"] == 1
        assert health["jobs_cancelled"] == 4
        assert health["jobs_running"] == 0

        # 10. Graceful HTTP shutdown while an active background job is running
        st, _, active = http_json(port, "POST", "/api/jobs/start?kind=wait&steps=200&delay_ms=50")
        assert st == 202
        active_id = active["job_id"]
        poll_job_until(port, active_id, lambda d: d["state"] == "running")

        st, _, shut = http_json(port, "POST", "/api/shutdown")
        assert st == 202 and shut["stopping"] is True and shut["port"] == port

        rc = proc.wait(timeout=5.0)
        stderr_out = proc.stderr.read()
        assert rc == 0, f"HTTP shutdown exited with {rc}, stderr={stderr_out!r}"
    finally:
        stop_owned_child(proc)


def run_sigterm_shutdown_suite(binary, tmpdir):
    port_file = os.path.join(tmpdir, "app2.port")
    proc = subprocess.Popen(
        [binary, "--port", "0", "--workers", "2", "--quiet", "--port-file", port_file],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        port = wait_port_file(port_file, proc)
        st, _, data = http_json(port, "GET", "/health")
        assert st == 200 and data["ok"] is True

        # Start an active background wait job before sending SIGTERM
        st, _, started = http_json(port, "POST", "/api/jobs/start?kind=wait&steps=200&delay_ms=50")
        assert st == 202
        poll_job_until(port, started["job_id"], lambda d: d["state"] == "running")

        t0 = time.monotonic()
        proc.send_signal(signal.SIGTERM)
        rc = proc.wait(timeout=5.0)
        elapsed = time.monotonic() - t0
        stderr_out = proc.stderr.read()
        assert rc == 0, f"SIGTERM graceful shutdown exited with {rc}, stderr={stderr_out!r}"
        assert elapsed < 2.0, f"SIGTERM shutdown took too long: {elapsed:.3f}s"
    finally:
        stop_owned_child(proc)


def run_inline_http_suite(binary, tmpdir):
    port_file = os.path.join(tmpdir, "app3.port")
    proc = subprocess.Popen(
        [binary, "--port", "0", "--workers", "0", "--quiet", "--port-file", port_file],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        port = wait_port_file(port_file, proc)
        st, _, data = http_json(port, "GET", "/health")
        assert st == 200 and data["ok"] is True

        st, _, started = http_json(port, "POST", "/api/jobs/start?kind=compute&steps=4&delay_ms=10")
        assert st == 202
        final = poll_job_until(port, started["job_id"], lambda d: d["state"] == "done")
        assert final["percent"] == 100

        st, _, shut = http_json(port, "POST", "/api/shutdown")
        assert st == 202 and shut["stopping"] is True
        rc = proc.wait(timeout=5.0)
        stderr_out = proc.stderr.read()
        assert rc == 0, f"inline HTTP shutdown exited with {rc}, stderr={stderr_out!r}"
    finally:
        stop_owned_child(proc)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True, help="Path to compiled okcore-app binary")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="okcore-itest-") as tmpdir:
        run_http_lifecycle_suite(args.binary, tmpdir)
        run_sigterm_shutdown_suite(args.binary, tmpdir)
        run_inline_http_suite(args.binary, tmpdir)

    print("test_integration: PASS (ephemeral loopback HTTP, invalid routes/methods, jobs progress/fail/cancel/queue-cancel, concurrency, inline mode, HTTP shutdown and SIGTERM graceful shutdown)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
