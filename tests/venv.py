"""Exercise the generated launcher, host bindings and root lease through the CLI."""
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import socket
import subprocess
import sys
import tempfile
import time
import signal

from shell_fixture import shell_archive


def interactive(run, env, cwd):
    pid, tty = pty.fork()
    if pid == 0:
        os.chdir(cwd)
        os.execve(run, [str(run)], env)

    def expect(marker):
        data = b""
        until = time.monotonic() + 6
        while marker not in data:
            left = until - time.monotonic()
            assert left > 0 and select.select([tty], [], [], left)[0], data
            data += os.read(tty, 4096)

    try:
        os.write(tty, b"PS1='mag''pkg> '\n")
        expect(b"magpkg> ")
        os.write(tty, b"sh -c 'echo waiting; read x'\n")
        expect(b"\nwaiting\r\n")
        os.write(tty, b"\x03")
        expect(b"magpkg> ")
        os.write(tty, b"echo resumed\n")
        expect(b"\nresumed\r\n")
        os.write(tty, b"exit 19\n")
        until = time.monotonic() + 5
        while time.monotonic() < until:
            got, status = os.waitpid(pid, os.WNOHANG)
            if got:
                pid = 0
                assert os.waitstatus_to_exitcode(status) == 19
                break
            time.sleep(0.02)
        assert not pid
    finally:
        if pid:
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)
        os.close(tty)


def check(exe, base):
    store = base / "store"
    target = base / "test environment"
    env = {**os.environ, "HOME": str(base), "LC_ALL": "C", "PATH": f"{exe.parent}:{os.environ['PATH']}"}
    subprocess.run([exe, "init", "--store", store], check=True, stdout=subprocess.PIPE)
    tar = shell_archive()
    digest = hashlib.sha256(tar).hexdigest()
    (store / "fetch" / digest).write_bytes(tar)
    manifest = base / "dev.jsonnet"
    shell = {"name": "shell", "build": "untar", "fetch": [{"filename": "shell.tgz", "sha256": digest}]}
    manifest.write_text(json.dumps([shell]))

    def call(args, cwd=base, status=0, input=None):
        p = subprocess.run(args, cwd=cwd, env=env, capture_output=True, text=True, timeout=10, input=input)
        assert p.returncode == status, (args, p.returncode, p.stdout, p.stderr)
        return p

    install = [exe, "venv", target, "--store", store, "-f", manifest]
    run = target / "run"
    target.mkdir()
    (target / "keep").touch()
    assert "unrecognized" in call(install, status=1).stderr and not (target / "rootfs").exists()
    (target / "keep").unlink()
    target.rmdir()
    preview = call(install + ["--dry-run", "-v"])
    assert "cached source shell.tgz" in preview.stderr and "1 built, 0 cached" in preview.stderr
    assert "magpkg:" not in preview.stdout
    assert not target.exists()
    assert "0 built, 1 cached" in call(install).stderr
    call(install)
    work = base / "subdir"
    work.mkdir()
    assert call([run, "sh", "-c", 'printf "%s" "$PWD"'], cwd=work).stdout == str(work)
    assert call([run, "--", "sh", "-c", 'printf "%s" "$1"', "sh", "--rw spaces"]).stdout == "--rw spaces"
    assert call([run, "sh", "-c", 'read line; echo "$line"'], input="from stdin\n").stdout == "from stdin\n"
    call([run, "sh", "-ec", 'test -r /etc/resolv.conf && test -c /dev/tty && test -d /proc/1'])
    call([run, "sh", "-c", 'echo data >file; test ! -e "$1/rootfs" && ! (echo x >/bin/write)', "sh", target], cwd=work)
    assert (work / "file").read_text() == "data\n"
    call([run, "--ro", work, "sh", "-c", '! (echo x >file)'], cwd=work)
    call([run, "--ro", base, "--rw", work, "sh", "-c", 'echo changed >file'], cwd=work)
    assert (work / "file").read_text() == "changed\n"
    with socket.socket(socket.AF_UNIX) as sock:
        path = base / "agent.sock"
        sock.bind(str(path))
        call([run, "--ro", path, "sh", "-c", 'test -S "$1"', "sh", path])
    interactive(run, env, work)
    call([run, "sh", "-c", "exit 42"], status=42)
    call([run, "sh", "-c", "kill -TERM $$"], status=143)
    call([run, "absent-command"], status=127)
    assert "--rw" in call([run, "sh"], cwd="/var", status=125).stderr
    assert call([run, "--ro", "/var", "sh", "-c", "pwd"], cwd="/var").stdout == "/var\n"
    for path in ("/", "/usr", target / "rootfs"):
        assert "protected" in call([run, "--rw", path, "sh"], status=125).stderr
    assert "masked" in call([run, "sh"], cwd=target, status=125).stderr

    with subprocess.Popen([run, "sh", "-c", "echo ready; read done"], env=env, cwd=work,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as session:
        try:
            assert select.select([session.stdout], [], [], 5)[0] and session.stdout.readline() == "ready\n"
            call([run, "sh", "-c", "exit 0"])
            assert "in use" in call(install, status=1).stderr
            session.communicate("done\n", timeout=5)
        finally:
            if session.poll() is None:
                session.kill()
    journal = target / "rootfs/.magpkg/journal"
    journal.touch()
    assert "interrupted" in call([run, "sh"], status=125).stderr
    journal.unlink()
    store.rename(base / "away")
    call([run, "sh", "-c", "exit 0"])
    (base / "away").rename(store)
    manifest.write_text("[]")
    call(install)
    call([run, "sh"], status=127)


with tempfile.TemporaryDirectory(dir="/tmp", prefix="magpkg-venv-") as tmp:
    check(Path(sys.argv[1]).resolve(), Path(tmp))
print("venv creation, mounts, command execution, shared sessions, updates and offline reuse passed")
