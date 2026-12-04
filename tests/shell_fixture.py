import io
import re
import subprocess
import tarfile


def shell_archive():
    # Provide a real /bin/sh and its loader in the recipe, including Nix store paths.
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode="w:gz", dereference=True) as tar:
        tar.add("/bin/sh", arcname="bin/sh")
        ldd = subprocess.run(["ldd", "/bin/sh"], capture_output=True, text=True)
        for path in sorted(set(re.findall(r"(?:^|\s)(/[^\s]+)", ldd.stdout, re.M))):
            tar.add(path, arcname=path.lstrip("/"))
    return output.getvalue()
