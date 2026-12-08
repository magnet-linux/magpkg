"""Declarative installation, file ownership, and durable replay through the public CLI."""
import hashlib
import io
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tarfile
import tempfile
import time

exe = Path(sys.argv[1]).resolve()


def suite(base):
    store, root = base / "store", base / "image"
    subprocess.run([exe, "init", "--store", store], check=True, capture_output=True)

    def pkg(name, files, **attrs):
        out = io.BytesIO()
        with tarfile.open(fileobj=out, mode="w") as tar:
            for path, value in files.items():
                e = tarfile.TarInfo(path)
                if isinstance(value, int):
                    e.type, e.mode = tarfile.DIRTYPE, value
                    tar.addfile(e)
                elif isinstance(value, tuple):
                    e.type, e.linkname = tarfile.SYMTYPE, value[0]
                    tar.addfile(e)
                else:
                    data = value.encode()
                    e.size, e.mode = len(data), 0o644
                    tar.addfile(e, io.BytesIO(data))
        body = out.getvalue()
        key = hashlib.sha256(body).hexdigest()
        (store / "fetch" / key).write_bytes(body)
        return dict(name=name, build="untar", fetch=[dict(filename="in.tar", sha256=key)], **attrs)

    def args(package_list, dest=root):
        return [exe, "install", "--store", store, "--root", dest, "-e", json.dumps(package_list)]

    def run(packages, *flags, dest=root, fail=False):
        r = subprocess.run(args(packages, dest) + list(flags), capture_output=True, text=True, timeout=45)
        assert bool(r.returncode) == fail, (r.stdout, r.stderr, packages)
        return r.stderr if fail else r.stdout

    a = pkg("a", {"bin/a": "A", "etc/shared": "shared", "link": ("bin/a",)})
    b = pkg("b", {"bin/b": "B", "etc/shared": "shared"})
    tool = pkg("tool", {"private": "never install"})
    rootpkg = pkg("root", {"leaf": "v1", "tmp": 0o1777, "café": "utf8"}, buildDeps=[tool], runDeps=[a, b])
    assert "array" in run(rootpkg, fail=True)
    preview = subprocess.run(args([rootpkg]) + ["--dry-run"], capture_output=True, text=True,
                             check=True, timeout=45)
    assert "4 built, 0 cached" in preview.stderr and "magpkg:" not in preview.stdout
    plan = preview.stdout
    assert "add\tbin/a" in plan and not root.exists()
    root.mkdir()
    (root / "bin").mkdir(mode=0o750)
    (root / "preexisting").write_text("mine")
    (root / "leaf").write_text("v1")
    assert "unmanaged" in run([rootpkg], fail=True)
    assert not (root / ".magpkg").exists() and not (root / "bin/a").exists()
    (root / "leaf").unlink()
    run([rootpkg])
    assert (root / "tmp").stat().st_mode & 0o7777 == 0o1777
    assert (root / "café").read_text() == "utf8"
    assert not (root / "private").exists()
    assert os.readlink(root / "link") == "bin/a"
    assert (root / "bin").stat().st_mode & 0o777 == 0o750
    state = root / ".magpkg/state"
    ino = state.stat().st_ino
    assert not run([rootpkg]) and state.stat().st_ino == ino
    with sqlite3.connect(state) as db:
        manifest = json.loads(db.execute("SELECT data FROM manifest").fetchone()[0])
        assert len(manifest["paths"]["etc/shared"]["owners"]) == 2
        assert [name for name, selected in manifest["packages"].values() if selected] == ["root"]
    (root / "bin/a").write_text("user edit")
    assert "locally modified" in run([b], fail=True) and (root / "leaf").exists()
    run([a])  # edited file is still desired unchanged
    assert (root / "bin/a").read_text() == "user edit" and not (root / "bin/b").exists()
    (root / "bin/a").write_text("A")
    upgrade = pkg("next", {"bin/a": "A2", "etc/shared": "changed", "link": ("bin/new",)})
    assert "replace\tbin/a" in run([upgrade], "--dry-run")
    assert (root / "bin/a").read_text() == "A"
    run([upgrade])
    assert (root / "bin/a").read_text() == "A2" and os.readlink(root / "link") == "bin/new"
    conflict = run([a, upgrade], fail=True)
    assert "package conflict" in conflict and "next" in conflict and "a" in conflict
    (root / "etc/extra").write_text("mine")
    run([])
    assert (root / "etc/extra").read_text() == "mine"
    assert (root / "bin").is_dir() and not (root / "link").is_symlink()
    assert (root / "preexisting").read_text() == "mine"
    outside = base / "outside"
    outside.mkdir()
    (root / "sneak").symlink_to(outside)
    assert "conflict" in run([pkg("symlink-parent", {"sneak/file": "bad"})], fail=True)
    assert not (outside / "file").exists()
    unknown = base / "other"
    (unknown / ".magpkg").mkdir(parents=True)
    assert "unmanaged" in run([a], dest=unknown, fail=True)
    direct = pkg("flat", {"node": "leaf"})
    nested = pkg("nested", {"node/child": "child"})
    run([direct])
    run([nested])
    (root / "node/local").touch()
    assert "unmanaged" in run([direct], fail=True)
    assert (root / "node/child").exists()
    (root / "node/local").unlink()
    run([direct])
    assert (root / "node").read_text() == "leaf"

    local = base / "local-executable"
    local.write_bytes(b"local seed fixture")
    local_url = "~/" + os.path.relpath(local, Path.home())
    digest = hashlib.sha256(local.read_bytes()).hexdigest()
    seed = dict(name="fixture", build="install-executable",
                fetch=[dict(filename="fixture", sha256=digest, urls=[local_url])])
    seed_root = base / "seed-image"
    run([seed], dest=seed_root)
    installed = seed_root / "bin/fixture"
    assert installed.read_bytes() == local.read_bytes()
    assert installed.stat().st_mode & 0o777 == 0o755
    seed["fetch"][0]["sha256"] = "0" * 64
    assert "SHA-256 mismatch" in run([seed], dest=seed_root, fail=True)
    assert installed.read_bytes() == local.read_bytes()

    # Independent callers reconcile against the committed predecessor.
    concurrent_root = base / "concurrent-image"
    processes = [subprocess.Popen(args([a], concurrent_root), stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True) for _ in range(2)]
    try:
        reports = []
        for proc in processes:
            out, err = proc.communicate(timeout=30)
            assert proc.returncode == 0, err
            reports.append(out)
        assert sum("add\tbin/a" in out for out in reports) == 1, reports
        assert (concurrent_root / "bin/a").read_text() == "A"
    finally:
        for proc in processes:
            proc.kill()
            proc.wait()

    # Kill a real installer after the first durable filesystem change.
    bulk = pkg("bulk", {f"bulk/f{i:04}": f"file {i}" for i in range(48)})
    proc = subprocess.Popen(args([bulk]), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 30
        while not (root / "bulk/f0000").exists() and proc.poll() is None and time.monotonic() < deadline:
            time.sleep(0.001)
        assert proc.poll() is None and (root / "bulk/f0000").exists()
        proc.kill()
        proc.wait(timeout=5)
    finally:
        proc.kill()
        proc.wait()
        proc.stderr.close()
    with sqlite3.connect(state) as db:
        assert db.execute("SELECT COUNT(*) FROM journal").fetchone() == (1,)
    assert "interrupted" in run([bulk], "--dry-run", fail=True)
    run([bulk])
    assert (root / "bulk/f0047").read_text() == "file 47"
    with sqlite3.connect(state) as db:
        assert db.execute("SELECT COUNT(*) FROM journal").fetchone() == (0,)
    run([])
    assert not (root / "bulk").exists()


with tempfile.TemporaryDirectory(prefix="magpkg-install-") as d:
    suite(Path(d))
print("declarative installs, conflicts, runtime closure, and crash recovery passed")
