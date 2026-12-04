"""Build the private assembly seed with Zero and verify it before publishing."""

import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def compare(first, second):
    if first.read_bytes() != second.read_bytes():
        raise RuntimeError(f"{first} and {second} differ")


def build_lisp(zero, seed, source, out):
    obj = out.with_suffix(".o")
    run(seed, zero / "as/as.lisp", "-o", obj, source)
    run(seed, zero / "ld/ld.lisp", "-o", out, obj)
    return obj


def exercise(seed, work):
    # Force repeated collections in stdin mode. Retain a cycle and a boxed word
    # across collections and generate garbage in both lets and argument lists.
    result = run(seed, input=b"""
(define xs (cons 9223372036854775808 nil))
(setcdr xs xs)
(define i 0)
(while (< i 600000)
  (let ((discard (list i 0))) (setq i (+ i 1))))
(if (and (eq xs (cdr xs)) (= (car xs) (shift 1 63))) (emit 65) (exit 2))
""", stdout=subprocess.PIPE)
    if result.stdout != b"A":
        raise RuntimeError("collection changed a live value")

    # Use relative sibling loads, dotted parameters, parallel let bindings,
    # fork/exec, external symbols, embedded NULs, and a signed division edge.
    (work / "helper.lisp").write_text("(defun rest (first . others) others)\n")
    script = work / "check.lisp"
    script.write_text(r'''#!/bin/lisp
(load "helper.lisp")
(defalias alias rest)
(define n 10)
(let ((n 20) (old n))
  (unless (and (= n 20) (= old 10)) (exit 2)))
(define s (list->string (list 65 0 66)))
(unless (and (= (string-ref (substring s 1 3) 0) 0)
             (eq (car (alias nil 'ok)) 'ok)
             (symbol? (string->symbol "nil"))
             (= (signed/ (shift 1 63) -1) (shift 1 63))
             (= (mod -7 3) -1)
             (= (in-child (exit 13)) 13)
             (= (run-program (car argv) (list "-c" "exit 17")) 17))
  (exit 3))
(emit #\A)
''')
    result = run(seed, script, "/bin/sh", stdout=subprocess.PIPE)
    if result.stdout != b"A":
        raise RuntimeError("script mode returned the wrong result")

    io_script = work / "io.lisp"
    io_script.write_text("""
(define dir (getenv "SEED_TEST_DIR"))
(unless (= (mkdir dir 448) 0) (exit 2))
(define first (car argv))
(define second (car (cdr argv)))
(define link (car (cdr (cdr argv))))
(define fd (open first 577 384))
(unless (and (= (write-byte 255 fd) 1) (= (write-buffer "01234" 1 4 fd) 3)
             (= (close fd) 0) (= (rename first second) 0)
             (= (symlink second link) 0))
  (exit 3))
(define bytes (read-file-bytes link))
(define names (directory dir))
(unless (and (= (string-length bytes) 4) (= (string-ref bytes 0) 255)
             (= (string-ref bytes 3) 51) (not (cdr (cdr names)))
             (= (string-ref (car names) 0) 97)
             (= (string-ref (car (cdr names)) 0) 122)
             (= (unlink link) 0) (= (unlink second) 0) (not (directory dir)))
  (exit 4))
""")
    io_dir = work / "io"
    run(seed, io_script, io_dir / "original", io_dir / "z", io_dir / "a",
        env={**os.environ, "SEED_TEST_DIR": str(io_dir)})

    for source in (b"(car nil)", b"(/ 1 0)", b"(+ 18446744073709551616 1)",
                   b"(defun f (a a) a)", b"(string-ref \"a\" 1)", b"(if t 1)"):
        result = subprocess.run([seed], input=source, capture_output=True)
        if result.returncode != 1:
            raise RuntimeError(f"{source!r} returned {result.returncode}, expected 1")


def main():
    zero, seed, output = (Path(arg).resolve() for arg in sys.argv[1:])
    source = Path(__file__).resolve().parents[1] / "packages/bootstrap/lisp-x86_64.s"
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=output.parent) as temp:
        work = Path(temp)
        first = work / "first"
        second = work / "second"
        first_obj = build_lisp(zero, seed, source, first)
        second_obj = build_lisp(zero, first, source, second)
        compare(first_obj, second_obj)
        compare(first, second)
        exercise(second, work)
        # Exercise the C compiler, assembler, and linker against the reference
        # implementation. Bootstrap3 ships the expected self-hosted executable.
        asm = work / "reference.s"
        run(second, zero / "cc/cc.lisp", "-S", "-o", asm, zero / "lisp/lisp.c")
        rebuilt = work / "reference"
        build_lisp(zero, second, asm, rebuilt)
        compare(rebuilt, zero / "lisp/lisp")
        os.replace(second, output)
    print(f"{output} ({output.stat().st_size} bytes), self-rebuild and C seed verified")


if __name__ == "__main__":
    main()
