"""Compare Zero interpreters on the same C compiler, assembler and linker inputs."""

import argparse
from pathlib import Path
import resource
from statistics import median
import subprocess
from tempfile import TemporaryDirectory


def children_cpu():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("zero", type=Path, help="bootstrap3/zero directory")
    parser.add_argument("interpreters", nargs="+", type=Path)
    parser.add_argument("--runs", type=int, default=5)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")

    zero = args.zero.resolve()
    seeds = [p.resolve() for p in args.interpreters]
    asm = Path(__file__).resolve().parents[1] / "packages/bootstrap/lisp-x86_64.s"
    with TemporaryDirectory() as temp:
        work = Path(temp)
        obj = work / "lisp.o"
        exe = work / "lisp"
        compiled = work / "from-c.s"
        workloads = {
            "zero-cc -S lisp.c": [
                (zero / "cc/cc.lisp", "-S", "-o", compiled, zero / "lisp/lisp.c"),
            ],
            "zero-as + zero-ld lisp-x86_64.s": [
                (zero / "as/as.lisp", "-o", obj, asm),
                (zero / "ld/ld.lisp", "-o", exe, obj),
            ],
        }
        for name, commands in workloads.items():
            samples = {seed: [] for seed in seeds}
            expected = None
            # Warm the page cache, then alternate the order of measured rounds.
            for n in range(args.runs + 1):
                for seed in (seeds if n % 2 == 0 else seeds[::-1]):
                    before = children_cpu()
                    for command in commands:
                        subprocess.run([seed, *command], check=True)
                    elapsed = children_cpu() - before
                    outputs = tuple(command[command.index("-o") + 1].read_bytes()
                                    for command in commands)
                    if expected is None:
                        expected = outputs
                    if outputs != expected:
                        raise RuntimeError(f"{seed} produced different bytes for {name}")
                    if n:
                        samples[seed].append(elapsed)
            print(name, flush=True)
            for seed, times in samples.items():
                print(f"  {seed}: {seed.stat().st_size:,} bytes, "
                      f"{median(times):.3f} median CPU seconds", flush=True)


if __name__ == "__main__":
    main()
