#!/usr/bin/env python3
"""The sources of older compilers: python3 tests/v8/old.py build/ok-v6.c build/ok-v5.c

ok-v7.c is the source of v0.7, stored as it was. One patch turns it into that of
v0.6, and another one that into the source of v0.5. src/ok.c is not used: it goes
on changing. Every source is checked by its hash. Without patch(1) this fails.
"""
import hashlib
import pathlib
import re
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
V7 = HERE / "ok-v7.c"
SHA256 = {
    7: "9353800be9de552b63d88e5a06464219d4ea45e1f796baa6d3c603ab12674eb3",
    6: "01f8e3ff53cc452b4aaa91a4ba347bd1091441601cbf991ea7e2418baae7c4cc",
    5: "920ab9a22abb608bffa50bbb06d8b3f6e246c338646ea7237ce590a3725b6715",
}
PATCH = {6: HERE.parent / "v7" / "ok-v7-to-v6.patch", 5: HERE.parent / "records" / "ok-v6-to-v5.patch"}


def write(version, path):
    """Writes the source of v0.VERSION to the path."""
    path = pathlib.Path(path)
    if version == 7:
        path.write_bytes(V7.read_bytes())
    else:
        with tempfile.TemporaryDirectory(prefix="ok-old-") as tmp:
            newer = pathlib.Path(tmp) / "newer.c"
            write(version + 1, newer)
            try:
                r = subprocess.run(["patch", "-s", "-o", str(path), str(newer), str(PATCH[version])], capture_output=True, text=True)
            except FileNotFoundError:
                sys.exit("old.py: patch(1) is needed to make the older compilers")
            if r.returncode != 0:
                sys.exit(f"old.py: {PATCH[version]} does not apply\n{r.stdout}{r.stderr}")
    if hashlib.sha256(path.read_bytes()).hexdigest() != SHA256[version]:
        path.unlink()
        sys.exit(f"old.py: {V7 if version == 7 else PATCH[version]} has changed: this is not the source of v0.{version}")


if __name__ == "__main__":
    for name in sys.argv[1:]:
        found = re.search(r"ok-v([567])\.c$", name)
        if not found:
            sys.exit(f"old.py: {name}: the name must be ok-v7.c, ok-v6.c or ok-v5.c")
        write(int(found[1]), name)
