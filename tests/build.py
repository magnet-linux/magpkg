"""Exercise the Linux runner and the on-disk protocol through independent CLI processes."""
import collections
import contextlib
import hashlib
import http.server
import io
import json
import os
from pathlib import Path
import select
import shlex
import subprocess
import sys
import tarfile
import tempfile
import threading
import time

from shell_fixture import shell_archive

EXE = Path(sys.argv[1]).resolve()


def package_hash(p):
    data = b"build:" + p.get("build", "").encode() + b"\0fetch\0"
    for item in p.get("fetch", []):
        data += item["filename"].encode() + b"\0" + item["sha256"].lower().encode() + b"\0"
    for marker, key in [(b"\0run\0", "runDeps"), (b"\0build\0", "buildDeps")]:
        data += marker + b"".join(package_hash(dep).encode() for dep in p.get(key, []))
    return hashlib.sha256(data).hexdigest()


def check_selfhost_sources(store):
    repo = Path(__file__).resolve().parents[1]
    paths = {"Makefile", "libjsonnet/Makefile", "libjsonnet/stdlib/std.jsonnet"}
    for directory in ("cmd", "libmagpkg", "libjsonnet/src", "libjsonnet/include", "libjsonnet/vendor"):
        paths.update(p.relative_to(repo).as_posix() for p in (repo / directory).rglob("*")
                     if p.suffix in (".c", ".h"))
    source_list = json.dumps(str(repo / "selfhost/sources.libsonnet"))
    expr = (f"local listed = std.objectFields(import {source_list}); "
            f"assert listed == {json.dumps(sorted(paths))} : 'update selfhost/sources.libsonnet'; []")
    subprocess.run([EXE, "build", "--store", store, "-e", expr], check=True)


def wait_for_fd(process, path):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and process.poll() is None:
        for fd in Path(f"/proc/{process.pid}/fd").glob("*"):
            try:
                if os.readlink(fd) == str(path):
                    return
            except FileNotFoundError:
                pass
        time.sleep(0.01)
    raise AssertionError(f"process {process.pid} did not open {path}")


@contextlib.contextmanager
def start(args):
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, bufsize=0) as proc:
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.kill()


def run_tests(root):
    store = root / "store"
    subprocess.run([EXE, "init", "--store", store], check=True, capture_output=True)
    subprocess.run([EXE, "build", "--store", store, "-f", Path(__file__).with_name("catalog.jsonnet")], check=True)
    check_selfhost_sources(store)
    payload = shell_archive()
    counts = collections.Counter()
    fetching, release = threading.Event(), threading.Event()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            counts[self.path] += 1
            if self.path == "/shell":
                fetching.set()
                assert release.wait(10)
                data = payload
            else:
                data = b"bad mirror"
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    url = "http://127.0.0.1:%s" % server.server_port
    digest = hashlib.sha256(payload).hexdigest()
    tool = {"name": "shell", "build": "untar", "fetch": [
        {"filename": "shell.tgz", "sha256": digest.upper(), "urls": [url + "/shell"]}]}
    marker = root / "host-marker"
    marker.touch()
    script = """set -eu
[ "$PWD" = /build ]
[ "$BUILD_PARALLELISM" = 3 ]
[ -c /dev/null ] && [ -d /proc/1 ]
[ ! -e @HOST_MARKER@ ]
while read -r interface counters; do
  case "$interface" in lo:|Inter-*|face) ;; *:) exit 9 ;; esac
done < /proc/net/dev
set -- /store/shell-*/bin/sh
[ -x "$1" ]
echo script-ran
read token
printf 'success\\n' > /out/proof
""".replace("@HOST_MARKER@", shlex.quote(str(marker)))
    recipe = {"name": "hello", "buildDeps": [tool], "build": script}
    file = root / "recipe.jsonnet"
    file.write_text(json.dumps(recipe))
    cmd = [EXE, "build", "--store", store, "--parallelism", "3"]

    def invoke(*args, good=True):
        p = subprocess.run(cmd + list(args), capture_output=True, text=True, timeout=25)
        assert (p.returncode == 0) == good, (p.stdout, p.stderr)
        return p.stdout if good else p.stderr

    def clean(*args):
        output = subprocess.check_output([EXE, "clean", "--store", store, *args], text=True)
        return set(map(Path, output.splitlines()))

    try:
        with start(cmd + ["-f", file]) as first:
            assert fetching.wait(8)
            with start(cmd + ["-f", file]) as second:
                wait_for_fd(second, store / "locks/fetch" / digest)
                assert select.select([second.stderr], [], [], 5)[0], "missing source lock progress"
                assert second.stderr.readline() == b"magpkg: shell: waiting for source lock shell.tgz\n"
                assert not (store / "fetch" / digest).exists()
                assert not clean()  # the partial HTTP download is still owned
                release.set()
                hash_ = package_hash(recipe)
                for proc in (first, second):
                    wait_for_fd(proc, store / "locks/pkg" / hash_)
                assert not (store / "pkgs" / (hash_ + ".tar.zst")).exists()
                # Anonymous workspaces from older versions wait for idle package locks.
                legacy = store / "tmp/build-aBC123"
                legacy.mkdir()
                assert not clean() and legacy.is_dir()
                assert list((store / "tmp").glob(f"build-{hash_}-*"))
                both = ""
                progress = ""
                for proc in (first, second):
                    proc.stdin.write(b"go\n")
                for proc in (first, second):
                    out, err = proc.communicate(timeout=20)
                    assert proc.returncode == 0, (out, err)
                    both += out.decode()
                    progress += err.decode()
        assert "waiting for source lock" not in progress  # already read the single notification
        for phase in ("fetching shell.tgz", "preparing build root", "running recipe (3 jobs)",
                      "packing archive", "built in "):
            assert phase in progress and phase not in both, (phase, progress, both)
        assert counts["/shell"] == 1, counts
        assert both.splitlines().count("script-ran") == 1, both
        for name in ["shell", "hello"]:
            for status in ["built", "local"]:
                assert both.count(status + "\t" + name + "-") == 1, both
        archive = Path(next(l.split("\t")[2] for l in both.splitlines() if "\thello-" in l))
        assert subprocess.check_output(["tar", "--zstd", "-xOf", archive, "proof"]) == b"success\n"
        assert clean("--dry-run") == {legacy} and legacy.exists()
        assert clean() == {legacy}
        assert not list((store / "tmp").iterdir())
        assert not list((store / "pkgs").glob(".*"))
        assert not list((store / "fetch").glob(".*"))

        # GNU bootstrap releases use both compressions. Their packaged source
        # files have equal canonical mtimes when a downstream build opens them.
        sources = []
        for compression in ("xz", "bz2"):
            data = io.BytesIO()
            with tarfile.open(fileobj=data, mode="w:" + compression) as tar:
                entry = tarfile.TarInfo("rélease-" + compression)
                entry.size, entry.mtime = 1, 123
                tar.addfile(entry, io.BytesIO(b"x"))
            blob = data.getvalue()
            key = hashlib.sha256(blob).hexdigest()
            (store / "fetch" / key).write_bytes(blob)
            sources.append(dict(build="untar", fetch=[dict(filename="input.tar." + compression,
                                                           sha256=key)]))
        check_sources = """set -eu
test -s /rélease-xz && test -s /rélease-bz2
test ! /rélease-xz -nt /rélease-bz2
test ! /rélease-bz2 -nt /rélease-xz
"""
        invoke("-e", json.dumps(dict(buildDeps=[tool] + sources, build=check_sources)))

        # A local package needs only its runtime inputs. Changing its name retains identity.
        alias = dict(recipe, name="alias")
        line = invoke("-e", json.dumps(alias)).strip()
        assert line.startswith("local\talias-") and line.endswith(str(archive)), line
        for flags in ([], ["--verbose"]):
            cached = subprocess.run(cmd + flags + ["-e", json.dumps(alias)], capture_output=True,
                                    text=True, check=True)
            assert "0 built, 1 cached" in cached.stderr and cached.stdout.strip() == line
            assert (f"alias [{package_hash(alias)[:12]}]: cached" in cached.stderr) == bool(flags)
        assert counts["/shell"] == 1

        bad_fetch = {"name": "bad", "build": "untar", "fetch": [
            {"filename": "x", "sha256": "0" * 64, "urls": [url + "/bad"]}]}
        failed = invoke("-e", json.dumps(dict(buildDeps=[bad_fetch])), good=False)
        assert "bad: failed while fetching x after " in failed and "SHA-256 mismatch" in failed
        assert not (store / "fetch" / ("0" * 64)).exists()
        assert not list((store / "fetch").glob(".*"))
        local_url = dict(bad_fetch["fetch"][0], urls=["file:///ignored"])
        assert "file" in invoke("-e", json.dumps(dict(bad_fetch, fetch=[local_url])), good=False).lower()
        assert "cycle" in invoke("-e", "local p={buildDeps:[p]};p", good=False)
        failed = invoke("-e", json.dumps(dict(recipe, build="exit 7")), good=False)
        assert "hello: failed while running recipe after " in failed and failed.count("status 7") == 1
        assert not list((store / "tmp").iterdir())

        # A downstream build only materializes its inputs' runtime closures.
        private = dict(recipe, name="private", build="echo private > /out/private")
        tool2 = dict(recipe, name="compiler", buildDeps=[tool, private],
                     build="test -f /private && echo compiler > /out/compiler")
        invoke("-e", json.dumps(tool2))
        (store / "pkgs" / (package_hash(private) + ".tar.zst")).unlink()
        downstream = dict(recipe, buildDeps=[tool, tool2],
                          build="test -f /compiler && test ! -e /private")
        invoke("-e", json.dumps(downstream))
        assert not (store / "pkgs" / (package_hash(private) + ".tar.zst")).exists()

        # Known recipe keys from the patched Go implementation. Seed cache entries
        # so this check can run without the historical compiler bootstrap archive.
        historical = Path(__file__).resolve().parents[1] / "libjsonnet/tests/fixtures/bootstrap.jsonnet"
        hashes = ["235d01aebd4fabd0901ac94c21d1474c1eb987ccf93dffa3eb67e1668d332597",
                  "3299936c3139837a0436f5e9fdd1c43ba48c2fd976f4a88dfccc5155acc072d1"]
        for key in hashes:
            os.link(archive, store / "pkgs" / (key + ".tar.zst"))
        results = invoke("-f", historical).splitlines()
        assert [line.split("\t")[2] for line in results] == [
            str(store / "pkgs" / (key + ".tar.zst")) for key in hashes]
        # A bad mirror is discarded before trying the next HTTP URL.
        (store / "fetch" / digest).unlink()
        mirrors = dict(tool["fetch"][0], urls=[url + "/bad", url + "/shell"])
        invoke("-e", json.dumps({"fetch": [mirrors]}))
        assert (store / "fetch" / digest).read_bytes() == payload

        blocked = dict(recipe, build="echo waiting; read line; echo done > /out/proof")
        args = cmd + ["-e", json.dumps(blocked)]
        lock = store / "locks/pkg" / package_hash(blocked)
        with start(args) as owner:
            for expected in [b"local\t", b"waiting"]:
                assert select.select([owner.stdout], [], [], 10)[0], "runner did not start"
                assert owner.stdout.readline().startswith(expected)
            with start(args) as cancelled:
                wait_for_fd(cancelled, lock)
                assert select.select([cancelled.stderr], [], [], 5)[0], "missing package lock progress"
                assert cancelled.stderr.readline() == b"magpkg: hello: waiting for package lock\n"
                cancelled.terminate()
                _, err = cancelled.communicate(timeout=5)
                assert cancelled.returncode != 0 and b"cancelled" in err, err
            with start(args) as waiter:
                wait_for_fd(waiter, lock)
                owner.kill()
                assert owner.wait(timeout=5) != 0
                out, err = waiter.communicate(b"go\n", timeout=20)
                assert waiter.returncode == 0 and b"built\t" in out, (out, err)
        stale = set((store / "pkgs").glob(".*")) | set((store / "tmp").iterdir())
        assert len(stale) == 2  # the killed builder's staging archive and worktree
        partial = store / "fetch" / f".{digest}.abc123"
        partial.touch()
        stale.add(partial)
        # Unknown entries, top-level symlinks and published artifacts are outside the scope.
        unknown = store / "tmp/build-user-data"
        unknown.mkdir()
        outside = root / "keep"
        outside.mkdir()
        (outside / "file").touch()
        link = store / f"tmp/build-{hash_}-xyz789"
        link.symlink_to(outside)
        next(p for p in stale if p.is_dir()).joinpath("linked").symlink_to(outside)
        preview = clean("--dry-run")
        assert preview == stale and all(p.exists() for p in stale), (preview, stale)
        assert clean() == stale and all(not p.exists() for p in stale)
        assert not clean()
        assert unknown.is_dir() and link.is_symlink() and (outside / "file").exists()
        assert archive.exists() and (store / "fetch" / digest).exists() and lock.exists()
    finally:
        release.set()
        server.shutdown()
        server.server_close()
        thread.join()

with tempfile.TemporaryDirectory(prefix="magpkg-test-") as tmp:
    run_tests(Path(tmp))
print("concurrent HTTP fetch and build, cache reuse, failure, crash recovery, and cleanup passed")
