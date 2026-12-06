"""Exercise remote manifests and Jsonnet imports against a tagged HTTP file tree."""
from collections import Counter
import hashlib
import http.server
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import threading
from urllib.parse import urlsplit

EXE = Path(sys.argv[1]).resolve()


def suite(root):
    counts = Counter()
    tag = "/tags/v1.2.3"
    manifest = tag + "/packages/system.jsonnet"
    redirects = {"/release": manifest + "?view=raw/data", "/loop": "/loop",
                 "/alias": tag + "/data/bytes"}
    responses = {}

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            counts[self.path] += 1
            if self.path in redirects:
                self.send_response(302)
                self.send_header("Location", redirects[self.path])
                self.end_headers()
                return
            body = responses.get(self.path)
            if body is None:
                file = root / urlsplit(self.path).path.lstrip("/")
                if not file.is_file():
                    self.send_error(404)
                    return
                body = file.read_bytes()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_args):
            pass

    store = root / "store"
    def run(command, *args, good=True):
        proc = subprocess.run([EXE, command, "--store", store, *args], cwd=root,
                              capture_output=True, text=True, timeout=15)
        assert (proc.returncode == 0) == good, (proc.stdout, proc.stderr)
        return proc.stdout if good else proc.stderr

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        base = f"http://127.0.0.1:{server.server_port}"
        tree = root / tag.lstrip("/")
        for directory in ("packages/nested", "data"):
            (tree / directory).mkdir(parents=True)
        main = root / manifest.lstrip("/")
        main.write_text("[import 'nested/pkg.libsonnet']")
        (tree / "data/bytes").write_bytes(b"\x00\xff")
        (tree / "data/empty").touch()
        script = tree / "packages/nested/build.txt"
        script.write_text("install-executable")
        payload = b"package contents"
        (root / "payload").write_bytes(payload)
        package = {
            "name": "example",
            "fetch": [{"filename": "example", "sha256": hashlib.sha256(payload).hexdigest(),
                       "urls": [base + "/payload"]}],
        }
        (tree / "packages/nested/pkg.libsonnet").write_text("""
            assert (importbin '../../data/bytes') == [0, 255];
            assert (importbin '../../data/./bytes') == [0, 255];
            assert (importstr '../../data/empty') == '';
        """ + json.dumps(package) + " + {build: importstr 'build.txt'}")
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            run("init")
            local = run("build", "-f", main)
            remote = run("build", "-f", base + "/release")
            assert remote.startswith("local\t") and local.split("\t")[1:] == remote.split("\t")[1:]
            assert counts[tag + "/data/bytes"] == 1
            assert counts[manifest + "?view=raw/data"] == 1

            # The same canonical resource is reached directly, via a redirect, and with a fragment.
            expr = """
                assert (importbin '%s') == [0,255];
                assert (importbin '%s/alias') == [0,255];
                assert (importbin '%s#other') == [0,255]; []
            """
            data_url = base + tag + "/data/bytes"
            run("build", "-e", expr % (data_url, base, data_url))
            assert counts[tag + "/data/bytes"] == 2
            assert counts["/alias"] == 1

            local_manifest = root / "local.jsonnet"
            local_manifest.write_text("import " + json.dumps(base + manifest))
            run("install", "--root", root / "image", "-f", local_manifest)
            assert (root / "image/bin/example").read_bytes() == payload
            run("venv", root / "env", "-e", "import " + json.dumps(base + manifest))
            assert (root / "env/rootfs/bin/example").read_bytes() == payload

            archive = root / "remote.tar.gz"
            run("export", "-o", archive, "-f", base + "/release")
            with tarfile.open(archive) as tar:
                assert tar.extractfile("bin/example").read() == payload

            script.write_text("")
            changed = run("build", "-f", base + manifest)
            assert changed.startswith("built\t") and changed.split("\t")[1] != remote.split("\t")[1]
            assert counts[tag + "/packages/nested/build.txt"] == 5

            responses["/query?source=a/b"] = b"import '?version=2'"
            responses["/query?version=2"] = b"[]"
            run("build", "-f", base + "/query?source=a/b")
            responses["/missing"] = ("import " + json.dumps(str(main))).encode()
            assert "HTTP status 404" in run("build", "-f", base + "/missing", good=False)
            responses["/file"] = ("import " + json.dumps(main.as_uri())).encode()
            assert "unsupported import URL" in run("build", "-f", base + "/file", good=False)
            assert "too many redirects" in run("build", "-f", base + "/loop", good=False)
        finally:
            server.shutdown()
            thread.join()


with tempfile.TemporaryDirectory() as tmp:
    suite(Path(tmp))
print("URL imports passed")
