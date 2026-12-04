#include "internal.h"
#include <assert.h>
#include <stdint.h>

/* Fuzzing programs get an in-memory importer. Never read host files. */
static int import_fixture(void *ctx, const char *base, const char *name, char **path, char **buf,
                          size_t *len)
{
    (void)ctx;
    (void)base;
    bool found = !strcmp(name, "fixture");
    const char *s = found ? "{ shared: [1, 2] }" : "unknown fixture";
    *len = strlen(s);
    *buf = jsonnet_realloc(NULL, NULL, *len);
    memcpy(*buf, s, *len);
    if (found) {
        *path = jsonnet_realloc(NULL, NULL, 8);
        memcpy(*path, "fixture", 8);
    }
    return !found;
}
static void walk(const JsonnetNode *root)
{
    /* Visit every reachable node once. Bound the harness work independently
       of the evaluator budget. */
    enum { MAX_NODES = 4096, SLOTS = 8192 };
    const JsonnetNode **pending = calloc(MAX_NODES, sizeof *pending);
    const JsonnetNode **seen = calloc(SLOTS, sizeof *seen);
    if (!pending || !seen)
        abort();
    size_t n = 1, count = 0;
    pending[0] = root;
    while (n && count < MAX_NODES) {
        const JsonnetNode *v = pending[--n];
        assert(v);
        size_t slot = ((uintptr_t)v >> 4) % SLOTS;
        while (seen[slot] && seen[slot] != v)
            slot = (slot + 1) % SLOTS;
        if (seen[slot])
            continue;
        seen[slot] = v;
        ++count;
        switch (jsonnet_node_kind(v)) {
        case JSONNET_NODE_NULL:
            break;
        case JSONNET_NODE_NUMBER:
            (void)jsonnet_node_number(v);
            break;
        case JSONNET_NODE_BOOL:
            assert((unsigned)jsonnet_node_bool(v) <= 1);
            break;
        case JSONNET_NODE_STRING:
            assert(jsonnet_node_string(v).data);
            break;
        case JSONNET_NODE_ARRAY:
            for (size_t j = 0; j < jsonnet_array_size(v) && n < MAX_NODES; j++)
                pending[n++] = jsonnet_array_at(v, j);
            assert(!jsonnet_array_at(v, jsonnet_array_size(v)));
            break;
        case JSONNET_NODE_OBJECT:
            for (size_t j = 0; j < jsonnet_object_size(v) && n < MAX_NODES; j++) {
                const JsonnetField *f = jsonnet_object_at(v, j);
                assert(jsonnet_object_find(v, f->name) == f);
                if (j)
                    assert(jn_str_cmp(jsonnet_object_at(v, j - 1)->name, f->name) < 0);
                pending[n++] = f->value;
            }
            assert(!jsonnet_object_at(v, jsonnet_object_size(v)));
            break;
        default:
            abort();
        }
    }
    free(seen);
    free(pending);
}
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 8192)
        return 0;
    struct JsonnetVm *vm = jsonnet_make();
    vm->memory_limit = 12u * 1024 * 1024;
    jsonnet_max_stack(vm, 64);
    jsonnet_import_callback(vm, import_fixture, NULL);
    char *error = NULL;
    JsonnetGraph *g = jsonnet_evaluate_snippet_graph(vm, "fuzz", (Str){(const char *)data, size},
                                                     JSONNET_GRAPH_ATTACH_LOCATIONS, &error);
    assert((g != NULL) != (error != NULL));
    jsonnet_realloc(vm, error, 0);
    if (!memchr(data, 0, size)) {
        char *source = jsonnet_realloc(vm, NULL, size + 1);
        memcpy(source, data, size);
        source[size] = 0;
        int failed;
        char *out = jsonnet_evaluate_snippet(vm, "fuzz", source, &failed);
        assert(out);
        jsonnet_realloc(vm, out, 0);
        free(source);
    }
    jsonnet_destroy(vm);
    if (g) {
        walk(jsonnet_graph_root(g));
        jsonnet_graph_destroy(g);
    }
    return 0;
}
