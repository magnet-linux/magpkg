"""Compare native Rust graphs and evaluation outcomes with magpkg's C evaluator."""
import argparse
import ctypes as C
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


class View(C.Structure):
    _fields_ = [("data", C.c_void_p), ("size", C.c_size_t)]

    def text(self):
        return C.string_at(self.data, self.size).decode()


class Field(C.Structure):
    _fields_ = [("name", View), ("value", C.c_void_p), ("origin", C.c_void_p)]


class Reference:
    def __init__(self, path):
        self.lib = C.CDLL(str(path.resolve()))
        ptr, size = C.c_void_p, C.c_size_t
        signatures = {
            "make": (ptr,), "destroy": (None, ptr), "realloc": (ptr, ptr, ptr, size),
            "evaluate_file_graph": (ptr, ptr, C.c_char_p, C.c_uint, C.POINTER(ptr)),
            "graph_destroy": (None, ptr), "graph_root": (ptr, ptr), "node_kind": (C.c_int, ptr),
            "node_bool": (C.c_int, ptr), "node_number": (C.c_double, ptr),
            "node_string": (View, ptr), "array_size": (size, ptr), "array_at": (ptr, ptr, size),
            "object_size": (size, ptr), "object_at": (C.POINTER(Field), ptr, size),
        }
        for name, (result, *args) in signatures.items():
            fn = getattr(self.lib, "jsonnet_" + name)
            fn.restype, fn.argtypes = result, args
            setattr(self, name, fn)

    def evaluate(self, path):
        vm = self.make()
        error = C.c_void_p()
        try:
            graph = self.evaluate_file_graph(vm, bytes(path), 0, C.byref(error))
            if not graph:
                reason = C.string_at(error).decode()
                self.realloc(vm, error, 0)
                return None, reason
        finally:
            self.destroy(vm)
        queue, known, nodes = [], {}, []

        def edge(address):
            kind = self.node_kind(address)
            if kind == 0:
                return None
            if kind == 1:
                return bool(self.node_bool(address))
            if kind == 2:
                return self.node_number(address)
            if kind == 3:
                return self.node_string(address).text()
            if address not in known:
                known[address] = len(queue)
                queue.append((address, kind))
            return {"ref": known[address]}

        try:
            root = edge(self.graph_root(graph))
            for address, kind in queue:
                if kind == 4:
                    nodes.append([edge(self.array_at(address, i)) for i in range(self.array_size(address))])
                else:
                    fields = (self.object_at(address, i).contents for i in range(self.object_size(address)))
                    nodes.append({f.name.text(): edge(f.value) for f in fields})
            return {"root": root, "nodes": nodes}, None
        finally:
            self.graph_destroy(graph)


def probe(executable, path, *args):
    try:
        result = subprocess.run([executable, path.name, *args], cwd=path.parent,
                                capture_output=True, timeout=30)
    except subprocess.TimeoutExpired:
        return None, "timeout", -1
    if result.returncode:
        return None, result.stderr.decode(errors="replace"), result.returncode
    return json.loads(result.stdout), result.stderr.decode(errors="replace"), 0


def equivalent(a, b):
    """Compare values without expanding a shared package closure."""
    pending = [(a["root"], b["root"], "$")]
    visited = set()
    while pending:
        x, y, path = pending.pop()
        if isinstance(x, dict) and isinstance(y, dict):
            pair = x["ref"], y["ref"]
            if pair in visited:
                continue
            visited.add(pair)
            x, y = a["nodes"][pair[0]], b["nodes"][pair[1]]
            if isinstance(x, list) and isinstance(y, list) and len(x) == len(y):
                pending.extend((l, r, f"{path}[{i}]") for i, (l, r) in enumerate(zip(x, y)))
                continue
            if isinstance(x, dict) and isinstance(y, dict) and x.keys() == y.keys():
                pending.extend((x[k], y[k], f"{path}.{k}") for k in x)
                continue
        elif x == y and isinstance(x, bool) == isinstance(y, bool):
            continue
        raise ValueError(f"{path}: {str(x)[:120]!r} versus {str(y)[:120]!r}")


def check_bootstrap_seed(graph):
    # catalog.jsonnet checks the successor chain down to this compiler. Walk its
    # inputs once per package to check the native toolchain down to the zero seed.
    nodes = graph["nodes"]
    pending = [i for i, n in enumerate(nodes)
               if isinstance(n, dict) and n.get("name") == "rust-bootstrap-1.90.0"]
    assert pending, "self-host graph is missing the mrustc-built compiler"
    visited = set()
    while pending:
        i = pending.pop()
        if i in visited:
            continue
        visited.add(i)
        package = nodes[i]
        if package["name"] == "bootstrap-zero-seed":
            assert package["build"] == "install-executable"
            return
        for kind in ("buildDeps", "runDeps"):
            if package.get(kind) is not None:
                pending.extend(d["ref"] for d in nodes[package[kind]["ref"]])
    raise AssertionError("the bootstrap compiler has no path to the zero seed")


def check_reference(reference, executable):
    # Test identity explicitly where the language contract requires it. Other graphs
    # may share intermediate values differently while representing the same recipe.
    cases = [
        ("diamond", "local p={build:'ok'}; local a=[p]; [a+a, p, {build:'ok'}]", True),
        ("cycles", "local x={back:x}, y=[y]; [x, y, x]", True),
        ("yaml-alias", r"std.parseYaml('base: &p {build: p}\ncopy: *p')", True),
        ("json-rounding", "std.parseJson('1.1e-101') == 1.1e-101", True),
        ("receiver", "local x={ n: self.b, b: 1, ignore::error 'hidden' }; [x,x+{b:2,base:super.b}]", True),
        ("missing", "local unused = unknown; null", False),
        ("assertion", "{assert false: 'broken', ok: 1}", False),
        ("visible-function", "[function(x) x]", False),
        ("nul", r"{['k\u0000y']: 'a\u0000b'}", True),
        ("defaults", "function(x=7) {n:x}", True),
        ("unicode", "std.decodeUTF8(std.encodeUTF8('a🙂z'))", True),
        ("numbers", "[std.mantissa(0.5),std.exponent(8),std.modulo(-5,3),std.hypot(3,4)]", True),
        ("binary", "[importbin 'raw', importstr 'text']", True),
    ]
    paths = [
        "tests/fixtures/bootstrap.jsonnet", "examples/zero-seed.jsonnet",
        "tests/catalog.jsonnet", "packages/system.jsonnet", "tests/rust.jsonnet",
        "selfhost/selfhost.jsonnet",
    ]
    expected = json.loads((ROOT / "tests/fixtures/jsonnet-graphs.json").read_text())
    assert set(expected) == {name for name, _, _ in cases}
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        (directory / "raw").write_bytes(bytes([0, 255, 18]))
        (directory / "text").write_text("text\n")
        for name, expr, ok in cases:
            p = directory / (name + ".jsonnet")
            p.write_text(expr)
            rust, why, status = probe(executable, p)
            assert status == (0 if ok else 1), (name, status, why)
            assert rust == expected[name], (name, expected[name], rust)
            if reference:
                c, c_error = reference.evaluate(p)
                assert (c_error is None) == ok, (name, c_error)
                assert c == rust, (name, c, rust)
    for rel in paths:
        path = ROOT / rel
        rust, why, status = probe(executable, path)
        assert status == 0, (rel, status, why)
        if rel == "selfhost/selfhost.jsonnet":
            check_bootstrap_seed(rust)
        if reference:
            c, c_error = reference.evaluate(path)
            assert c_error is None, (rel, c_error)
            equivalent(c, rust)
    result = "matched the C evaluator" if reference else "passed"
    print(f"{len(cases)} graph and error fixtures and {len(paths)} repository manifests {result}")


def manifest(graph, edge, active):
    if not isinstance(edge, dict):
        return edge
    i = edge["ref"]
    if i in active:
        raise ValueError("cannot manifest a cyclic graph")
    item = graph["nodes"][i]
    active.add(i)
    try:
        if isinstance(item, list):
            return [manifest(graph, v, active) for v in item]
        return {k: manifest(graph, v, active) for k, v in item.items()}
    finally:
        active.remove(i)


def check_corpus(suite, executable):
    files = sorted(suite.glob("*.jsonnet"))
    if not files:
        raise SystemExit(f"no language fixtures in {suite}")
    failures = []
    for path in files:
        opts = ["--tla-fixture"] if path.name.startswith("tla.") else []
        graph, why, status = probe(executable, path, *opts)
        error = path.name.startswith("error.")
        if status == 0:
            try:
                value = manifest(graph, graph["root"], set())
            except ValueError as e:
                status, why = 1, str(e)
        if status == 1 and error:
            continue
        if status == 0 and not error:
            golden = path.with_suffix(path.suffix + ".golden")
            output = golden.read_text() if golden.exists() else "true"
            trace = "".join(line for line in output.splitlines(keepends=True) if line.startswith("TRACE: "))
            expected = json.loads(output[len(trace):])
            if why != trace:
                failures.append(f"{path.name}: trace output differs: {why!r}")
                continue
            if value == expected and isinstance(value, bool) == isinstance(expected, bool):
                continue
            why = f"expected {str(expected)[:120]}, got {str(value)[:120]}"
        failures.append(f"{path.name}: {why or 'unexpected success'}")
    print(f"{len(files)-len(failures)}/{len(files)} upstream language cases matched values or expected rejection")
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", type=Path, help="pinned upstream test_suite directory")
    parser.add_argument("--c-library", type=Path, help="compare with a compiled C graph reference")
    parser.add_argument("--probe", type=Path, default=ROOT / "target/debug/examples/jsonnet_probe")
    args = parser.parse_args()
    if args.upstream:
        check_corpus(args.upstream, args.probe.resolve())
    else:
        reference = Reference(args.c_library) if args.c_library else None
        check_reference(reference, args.probe.resolve())
