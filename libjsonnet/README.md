# libjsonnet

A C11 Jsonnet evaluator with the v0.22.0 embedding API and an immutable value graph API for magpkg. The Linux build produces a static library, a shared library, and a command-line evaluator. The libraries use libc and libm. The Jsonnet standard library is embedded at build time.

## Build and test

Run these commands from this directory.

```sh
make -j
build/jsonnet -e 'local d = { name: "base" }; [d, d]'
make test
make conformance
```

`make test` runs C embedding tests and a Python integration test. The latter loads the shared library, evaluates the bootstrap recipe, destroys the VM, then checks the shared dependency and both package hashes against the original Go implementation.

`make conformance` downloads the pinned upstream sources on its first run. It runs the original language harness with its success and error goldens, followed by the evaluator CLI harness. To use an existing checkout, pass `JSONNET_REF=/absolute/path/to/jsonnet`. The reference revision matches the patched Go interpreter's cpp-jsonnet submodule. [Upstream revision](https://github.com/google/jsonnet/tree/5aec27e03a61dae06461becb95089b15fe217233)

## Reading the value graph

Configure the VM with `include/libjsonnet.h`. Use `include/libjsonnet_graph.h` to evaluate a file or a length-delimited snippet. On success the graph owns every returned node, string, field and optional source location. A single destroy call frees cyclic graphs too.

```c
#include "libjsonnet.h"
#include "libjsonnet_graph.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    const char code[] = "local dep = {name: 'base'}; [dep, dep]";
    struct JsonnetVm *vm = jsonnet_make();
    char *error = NULL;
    JsonnetGraph *g = jsonnet_evaluate_snippet_graph(
        vm, "packages.jsonnet", (JsonnetStringView){code, sizeof(code) - 1}, 0, &error);
    if (!g) {
        fputs(error, stderr);
        jsonnet_realloc(vm, error, 0);
        jsonnet_destroy(vm);
        return 1;
    }
    jsonnet_destroy(vm);
    const JsonnetNode *root = jsonnet_graph_root(g);
    assert(jsonnet_array_at(root, 0) == jsonnet_array_at(root, 1));
    jsonnet_graph_destroy(g);
    return 0;
}
```

Use node pointers as traversal keys within a graph. Build persistent digests from field values and dependency digests. Array order is preserved and visible object fields iterate in UTF-8 byte order. String views carry a byte length and can contain embedded NULs. An absent field returns a null pointer. A Jsonnet null has its own node.

The exporter checks assertions, indexes fields with the final receiver for `self` and `super`, and registers each container before visiting its children. It preserves runtime sharing and back edges. A visible function produces an evaluation error. Pass `JSONNET_GRAPH_ATTACH_LOCATIONS` to retain available node and field origins.

## Fuzzing

Use Clang with compiler-rt and libFuzzer. `FUZZ_CC` selects an alternative Clang executable. On NixOS, use a wrapped compiler, for example `nix-shell -p clang --run 'make fuzz-smoke'`.

```sh
make fuzz-smoke
build/fuzzing/fuzz-jsonnet -max_total_time=300 build/fuzzing/corpus fuzz/seeds
build/fuzzing/fuzz-graph -max_total_time=300 -max_len=8 build/fuzzing/graphs
```

Both targets instrument the evaluator with AddressSanitizer and UndefinedBehaviorSanitizer. The source target exercises arbitrary input, a memory importer, JSON manifestation, and graph traversal after VM destruction. It bounds allocations per evaluation. The graph target generates valid package dependency graphs, checks their sharing and inherited fields against its own model, and verifies JSON output with a separate decoder. Reproduce a finding by passing the saved artifact as the executable's sole argument.

## Implementation

| Source | Responsibility |
|---|---|
| `src/parser.c`, `src/check.c` | Tokenization, expression parsing, lowering of syntax sugar, lexical scope checks, source ranges |
| `src/runtime.c` | Environments, lazy thunks, functions, tail calls, object layers and field lookup |
| `src/stdlib.c`, `src/data.c`, `src/hash.c` | Embedded standard library, native primitives, data parsers and digests |
| `src/output.c` | JSON output, graph construction, graph accessors |
| `src/api.c`, `src/native.c`, `src/memory.c` | VM configuration, import caches, callbacks, diagnostics, evaluation heap and graph arena |

Temporary evaluation values live on a nonmoving conservative heap. Graph storage is independent. The parser limits expression nesting to 500 and the evaluator also guards native recursion depth. These limits matter for unusually deeply nested programs. The compatibility target for numeric rendering and diagnostics is the C++ reference. The Go fork supplies the graph behavior and additional SHA primitives.

The standard library, base C API header and CLI usage text come from upstream Jsonnet under Apache-2.0. Vendored C dependencies include yyjson 0.12.0, libyaml 0.2.5, RHash 1.4.5 digest sources, and tinygc at revision `d369fefe15e702f678af8eb5fa92b4ef1eef33d3`. The collector's conservative scan function is annotated for ASan. Attribution and licenses accompany each dependency.
