"""Check native library packages in an initialized store (may build the toolchain)."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

exe, store = map(Path, sys.argv[1:])
repo = Path(__file__).resolve().parents[1]
catalog = json.dumps(str(repo / "packages/packages.libsonnet"))

# Public package key, pkg-config module, and linkable libraries it supplies.
libraries = {
    "bzip2": ("bzip2", ["bz2"]),
    "libarchive": ("libarchive", ["archive"]),
    "libcurl": ("libcurl", ["curl"]),
    "libressl": ("openssl", ["crypto", "ssl", "tls"]),
    "lzma": ("liblzma", ["lzma"]),
    "muslFts": ("musl-fts", ["fts"]),
    "sqlite": ("sqlite3", ["sqlite3"]),
    "zlib": ("zlib", ["z"]),
    "zstd": ("libzstd", ["zstd"]),
}


def install(root, *args):
    subprocess.run([exe, "install", "--store", store, "--root", root, *args],
                   check=True, stdout=subprocess.DEVNULL)


def check_packages(root, dev):
    keys = [key + "Dev" if dev else key for key in libraries]
    install(root, "-e", f"local p = import {catalog}; [p[k] for k in {json.dumps(keys)}]")
    lib = root / "usr/lib"
    if not dev:
        assert not (root / "usr/include").exists() and not (lib / "pkgconfig").exists()
        assert not list(lib.glob("*.so")) and not list(lib.glob("*.a"))
    for module, names in libraries.values():
        if dev:
            assert (lib / "pkgconfig" / (module + ".pc")).is_file(), module
        for name in names:
            stem = "lib" + name
            objects = [p for p in lib.glob(stem + ".so.*") if not p.is_symlink()]
            assert len(objects) == 1, (stem, objects)
            dynamic = subprocess.check_output(["readelf", "-dW", objects[0]], text=True)
            sonames = re.findall(r"\(SONAME\).*?\[(.*?)\]", dynamic)
            assert len(sonames) == 1 and (lib / sonames[0]).resolve() == objects[0], stem
            for needed in re.findall(r"\(NEEDED\).*?\[(.*?)\]", dynamic):
                assert any((d / needed).is_file() for d in (root / "lib", lib, root / "usr/lib64")), needed
            if dev:
                linker = lib / (stem + ".so")
                assert linker.is_symlink() and linker.resolve() == objects[0], stem
                assert (lib / (stem + ".a")).is_file(), stem


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp) / "image"
    check_packages(root, False)
    check_packages(root, True)
    # Reconcile back to an application-only root and exercise its loader and zstd.
    install(root, "-f", repo / "tests/libarchive-runtime.jsonnet")
    assert not (root / "usr/include").exists() and not list((root / "usr/lib").glob("*.a"))
    subprocess.run(["unshare", "--user", "--map-root-user", "chroot", root, "/bin/archive-smoke"], check=True)
print("Library runtime and development packages passed")
