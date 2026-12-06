"""Exercise closure tarballs through the public CLI."""
import gzip
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

from shell_fixture import shell_archive

exe = Path(sys.argv[1]).resolve()


def suite(base):
    store = base / "store"
    subprocess.run([exe, "init", "--store", store], check=True, capture_output=True)

    def package(name, data):
        digest = hashlib.sha256(data).hexdigest()
        (store / "fetch" / digest).write_bytes(data)
        return dict(name=name, build="untar", fetch=[dict(filename="in.tar", sha256=digest)])

    def files(name, entries):
        stream = io.BytesIO()
        with tarfile.open(fileobj=stream, mode="w") as tar:
            for path, kind, mode, data in entries:
                entry = tarfile.TarInfo(path)
                entry.type, entry.mode = kind, mode
                if entry.issym():
                    entry.linkname = data
                if entry.isfile():
                    entry.size = len(data)
                tar.addfile(entry, io.BytesIO(data) if entry.isfile() else None)
        return package(name, stream.getvalue())

    def args(recipe, *options):
        return [exe, "export", "--store", store, "-e", json.dumps(recipe), *options]

    def run(recipe, *options, fail=False):
        proc = subprocess.run(args(recipe, *options), capture_output=True, timeout=45)
        assert (proc.returncode != 0) == fail, proc.stderr
        return proc

    shared = ("empty", tarfile.REGTYPE, 0o644, b"")
    binary = bytes(range(256)) * 625
    leaf = files("leaf", [shared, ("bin/café", tarfile.REGTYPE, 0o755, binary),
                          ("link", tarfile.SYMTYPE, 0o777, "bin/café"),
                          ("tmp", tarfile.DIRTYPE, 0o1777, None)])
    other = files("other", [shared])
    root = dict(name="root", buildDeps=[package("shell", shell_archive())], runDeps=[leaf, other],
                build="echo recipe-stdout; echo recipe-stderr >&2; echo built > /out/proof")
    proc = run(root, "-o", "-")
    assert b"recipe-stdout" in proc.stderr and b"recipe-stderr" in proc.stderr
    plain = proc.stdout
    with tarfile.open(fileobj=io.BytesIO(plain)) as tar:
        assert tar.getnames() == ["bin", "bin/café", "empty", "link", "proof", "tmp"]
        assert all(m.mtime == m.uid == m.gid == 0 for m in tar)
        assert tar.getmember("bin/café").mode == 0o755
        assert tar.extractfile("bin/café").read() == binary
        assert tar.getmember("link").issym() and tar.getmember("link").linkname == "bin/café"
        assert tar.extractfile("proof").read() == b"built\n"
        assert tar.getmember("tmp").mode == 0o1777

    def unzstd(data):
        return subprocess.check_output(["zstd", "-dc"], input=data)

    for fmt, decode in [("tar", bytes), ("tar.gz", gzip.decompress), ("tar.zst", unzstd)]:
        out = base / ("closure." + fmt)
        assert not run([other, root], "--output", out).stdout
        encoded = out.read_bytes()
        streamed = run([root, other], "-o", "-", "--format", fmt).stdout
        assert encoded == streamed and decode(encoded) == plain
        assert b"already exists" in run(root, "-o", out, fail=True).stderr
        assert out.read_bytes() == encoded

    alias = base / "bundle.tgz"
    run(root, "-o", alias)
    assert alias.read_bytes() == (base / "closure.tar.gz").read_bytes()
    assert alias.read_bytes()[4:8] == bytes(4)
    custom = base / "bundle"
    run([], "-o", custom, "--format", "tar")
    with tarfile.open(custom) as tar:
        assert tar.getnames() == []

    for options, message in [
        (["-o", custom], b"cannot infer"),
        (["-o", alias, "--format", "tar"], b"conflicts with filename"),
        (["-o", "-", "--format", "zip"], b"unknown export format"),
    ]:
        invalid = subprocess.run([exe, "export", "-f", base / "absent", *options], capture_output=True)
        assert invalid.returncode and message in invalid.stderr

    for kind, mode, data in [(tarfile.REGTYPE, 0o644, b"different"),
                             (tarfile.REGTYPE, 0o755, b""), (tarfile.SYMTYPE, 0o777, "link")]:
        conflict = [root, files("conflict", [("empty", kind, mode, data)])]
        out = base / "conflict.tar.gz"
        assert b"package conflict" in run(conflict, "-o", out, fail=True).stderr and not out.exists()
        assert not run(conflict, "-o", "-", fail=True).stdout

    dangling = base / "dangling.tar"
    dangling.symlink_to("absent")
    assert b"already exists" in run([], "-o", dangling, fail=True).stderr and dangling.is_symlink()
    dest = base / "race.tar"
    procs = [subprocess.Popen(args(root, "-o", dest), stderr=subprocess.PIPE) for _ in range(2)]
    for proc in procs:
        proc.communicate(timeout=45)
    assert sorted(p.returncode for p in procs) == [0, 1]
    assert dest.read_bytes() == plain and not list(base.glob(".magpkg-export-*"))


with tempfile.TemporaryDirectory(prefix="magpkg-export-") as directory:
    suite(Path(directory))
print("closure exports passed")
