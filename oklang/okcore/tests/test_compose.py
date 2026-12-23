#!/usr/bin/env python3
"""okcore and platform/ in one program, over loopback HTTP on private directories.

usage: test_compose.py INVENTORY_APP TEST_COMPOSE_APP

The first program is the example (inventory.ok). The second (test_compose.ok)
ends callbacks badly while they hold handles; its open files are read from /proc.
"""
import contextlib
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

DONE, FAILED, CANCELLED = 3, 4, 5
INVENTORY, COMPOSE = sys.argv[1:]
HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))  # loopback only


def wait_for(what, get, timeout=10.0):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        value = get()
        if value:
            return value
        time.sleep(0.01)
    raise AssertionError(f"timed out: {what}")


class Server:
    def __init__(self, proc, port, root):
        self.proc, self.port, self.root = proc, port, root

    def call(self, method, path):
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}", method=method)
        try:
            with HTTP.open(req, timeout=10) as res:
                return res.status, json.load(res)
        except urllib.error.HTTPError as err:
            with err:
                return err.code, json.loads(err.read())

    def value(self, path):
        status, body = self.call("GET", path)
        assert status == 200, (path, status, body)
        return body["value"]

    def open_paths(self):
        """What the process has open in the data root, the root itself included."""
        found = []
        if sys.platform == "darwin":
            out = subprocess.check_output(
                ["lsof", "-n", "-P", "-Ffn", "-p", str(self.proc.pid)],
                text=True,
                stderr=subprocess.DEVNULL,
            )
            numeric_fd = False
            for line in out.splitlines():
                if line.startswith("f"):
                    numeric_fd = line[1:].isdigit()
                elif numeric_fd and line.startswith("n"):
                    target = line[1:]
                    if target == self.root or target.startswith(self.root + "/"):
                        found.append(target)
        else:
            fds = f"/proc/{self.proc.pid}/fd"
            for fd in os.listdir(fds):
                with contextlib.suppress(FileNotFoundError):
                    target = os.readlink(f"{fds}/{fd}")
                    if target == self.root or target.startswith(self.root + "/"):
                        found.append(target)
        return sorted(found)


@contextlib.contextmanager
def serve(binary, root, *options, exit_code=0):
    with tempfile.TemporaryDirectory() as tmp:
        port_file = os.path.join(tmp, "port")
        args = [binary, "--quiet", "--port-file", port_file, *options]
        proc = subprocess.Popen(args + (["--data-root", root] if root else []))
        try:
            wait_for("port file", lambda: os.path.exists(port_file) or proc.poll() is not None)
            assert proc.poll() is None, "server ended early"
            with open(port_file) as fp:
                yield Server(proc, int(fp.read()), root)
            proc.terminate()
            assert proc.wait(timeout=10) == exit_code, proc.returncode
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()


def write(root, name, data):
    with open(os.path.join(root, "inbox", name), "wb") as fp:
        fp.write(data)


def test_inventory(root):
    write(root, "a.txt", b"one\ntwo\n")
    write(root, "b.txt", b"no newline")
    write(root, "empty", b"")
    write(root, "n" * 200, b"x\n" * 5000)  # more than one chunk
    os.mkdir(os.path.join(root, "inbox", "directory"))
    os.symlink("/etc/passwd", os.path.join(root, "inbox", "link"))
    expected = {"files": 4, "bytes": 10018, "lines": 5002}

    for workers in ("4", "0"):
        with serve(INVENTORY, root, "--workers", workers) as srv:
            def job(job_id):
                status, body = srv.call("GET", f"/inventory/job?id={job_id}")
                assert status == 200, body
                return body

            def ended(job_id):
                return wait_for("job", lambda: (j := job(job_id))["state"] not in ("queued", "running") and j)

            assert srv.call("GET", "/inventory") == (200, expected)
            status, body = srv.call("POST", "/inventory/job")
            assert status == 202, body
            done = ended(body["job_id"])
            assert (done["state"], done["done"], done["total"], done["message"]) == ("done", 4, 4, "counted"), done

            # Cancel in the middle, while a request runs the same scan.
            status, body = srv.call("POST", "/inventory/job?delay_ms=1000")
            assert status == 202, body
            wait_for("progress", lambda: job(body["job_id"])["done"] >= 1)
            assert srv.call("GET", "/inventory") == (200, expected)
            assert srv.call("POST", f"/inventory/job/cancel?id={body['job_id']}")[0] == 200
            stopped = ended(body["job_id"])
            assert stopped["state"] == "cancelled" and stopped["done"] < 4, stopped
            assert srv.open_paths() == [root]

            # An error between open and close.
            os.rename(os.path.join(root, "inbox"), os.path.join(root, "away"))
            assert srv.call("GET", "/inventory")[0] == 404
            status, body = srv.call("POST", "/inventory/job")
            assert ended(body["job_id"])["state"] == "failed"
            os.rename(os.path.join(root, "away"), os.path.join(root, "inbox"))
            assert srv.call("GET", "/inventory") == (200, expected)

            assert srv.call("POST", "/inventory/job?delay_ms=x")[0] == 400
            assert srv.call("GET", "/inventory/job?id=999")[0] == 404
            # Stop with a job in the middle: serve() checks the exit code.
            srv.call("POST", "/inventory/job?delay_ms=1000")


def test_cleanup(root):
    write(root, "a.txt", b"x")
    held = [root, f"{root}/inbox", f"{root}/inbox/a.txt"]
    with serve(COMPOSE, root) as srv:
        def state(job_id):
            return srv.value(f"/state?arg={job_id}")

        # More callbacks than one host has file handles: nothing adds up.
        for _ in range(40):
            token = srv.value("/hold")
            assert token > 0, token
            assert srv.call("GET", "/trap")[0] == 500
        assert srv.open_paths() == [root]
        assert srv.value(f"/len?arg={token}") == -1, "a token outlived its callback"

        for kind in (1, 2):  # returns an error, traps
            job = srv.value(f"/start?arg={kind}")
            assert wait_for("job", lambda: (s := state(job)) >= DONE and s) == FAILED
        assert srv.open_paths() == [root]

        job = srv.value("/start?arg=3")
        wait_for("held files", lambda: srv.open_paths() == held)
        assert srv.value(f"/cancel?arg={job}") == 0
        assert wait_for("job", lambda: (s := state(job)) >= DONE and s) == CANCELLED
        assert srv.open_paths() == [root]
        srv.value("/start?arg=3")  # stop while a job holds everything

    # Without a data root there is no platform: plat_* traps, okcore still works.
    with serve(COMPOSE, None, exit_code=1) as srv:
        assert srv.call("GET", "/hold")[0] == 500
        assert srv.value("/state?arg=1") == 0

    missing = [COMPOSE, "--quiet", "--data-root", os.path.join(root, "missing")]
    assert subprocess.run(missing, stderr=subprocess.DEVNULL, timeout=10).returncode == 1


for test in (test_inventory, test_cleanup):
    with tempfile.TemporaryDirectory() as directory:  # mode 0700
        directory = os.path.realpath(directory)
        os.mkdir(os.path.join(directory, "inbox"), 0o700)
        test(directory)
print("test_compose: PASS (HTTP and job inventory, cancel, errors, traps, stale tokens, no data root)")
