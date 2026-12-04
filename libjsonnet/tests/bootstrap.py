"""Verify package identity through the public C ABI against the Go bootstrap fixture."""
import ctypes as C
import hashlib
from pathlib import Path
import sys


class String(C.Structure):
    _fields_ = [("data", C.c_void_p), ("size", C.c_size_t)]

    def bytes(self):
        return C.string_at(self.data, self.size)


class Field(C.Structure):
    _fields_ = [("name", String), ("node", C.c_void_p), ("origin", C.c_void_p)]


lib = C.CDLL(str(Path(sys.argv[1]).resolve()))


def api(name, result, *arguments):
    func = getattr(lib, "jsonnet_" + name)
    func.restype = result
    func.argtypes = arguments
    return func


ptr = C.c_void_p
make = api("make", ptr)
destroy = api("destroy", None, ptr)
evaluate = api("evaluate_file_graph", ptr, ptr, C.c_char_p, C.c_uint, C.POINTER(ptr))
release = api("realloc", ptr, ptr, ptr, C.c_size_t)
free_graph = api("graph_destroy", None, ptr)
root = api("graph_root", ptr, ptr)
find = api("object_find", C.POINTER(Field), ptr, String)
at = api("array_at", ptr, ptr, C.c_size_t)
size = api("array_size", C.c_size_t, ptr)
string = api("node_string", String, ptr)


def field(obj, name):
    key = C.create_string_buffer(name)
    result = find(obj, String(C.cast(key, ptr), len(name)))
    return result.contents.node if result else None


def elements(array):
    return [at(array, i) for i in range(size(array))] if array else []


def package_hash(node, cache, visiting):
    if node in cache:
        return cache[node]
    assert node not in visiting, "dependency cycle"
    visiting.add(node)
    build = field(node, b"build")
    data = bytearray(b"build:" + (string(build).bytes() if build else b"") + b"\0fetch\0")
    for fetch in elements(field(node, b"fetch")):
        data.extend(string(field(fetch, b"filename")).bytes() + b"\0")
        data.extend(string(field(fetch, b"sha256")).bytes().lower() + b"\0")
    for marker, key in [(b"\0run\0", b"runDeps"), (b"\0build\0", b"buildDeps")]:
        data.extend(marker)
        for dep in elements(field(node, key)):
            data.extend(package_hash(dep, cache, visiting).encode("ascii"))
    visiting.remove(node)
    cache[node] = hashlib.sha256(data).hexdigest()
    return cache[node]


vm = make()
err = ptr()
graph = evaluate(vm, bytes(Path(__file__).parent / "fixtures/bootstrap.jsonnet"), 0, C.byref(err))
try:
    if not graph:
        message = C.string_at(err).decode()
        release(vm, err, 0)
        raise RuntimeError(message)
finally:
    destroy(vm)
try:
    bootstrap, hello = elements(root(graph))
    assert elements(field(hello, b"buildDeps")) == [bootstrap]
    cache = {}
    assert package_hash(hello, cache, set()) == "3299936c3139837a0436f5e9fdd1c43ba48c2fd976f4a88dfccc5155acc072d1"
    assert cache[bootstrap] == "235d01aebd4fabd0901ac94c21d1474c1eb987ccf93dffa3eb67e1668d332597"
    print("both Go bootstrap hashes match")
finally:
    free_graph(graph)
