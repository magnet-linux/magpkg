#include "libjsonnet.h"
#include "libjsonnet_graph.h"
#include "yyjson.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const JsonnetNode *field(const JsonnetNode *object, const char *key)
{
    const JsonnetField *f = jsonnet_object_find(object, (JsonnetStringView){key, strlen(key)});
    assert(f);
    return f->value;
}

/* Generate bounded dependency graphs with known sharing and numeric values.
   The same recipe also has a JSON manifestation checked by an independent
   JSON decoder. Keep tree expansion small even for repeated dependencies. */
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t size)
{
    if (!size)
        return 0;
    enum { LIMIT = 8 };
    size_t count = size < LIMIT ? size : LIMIT;
    unsigned dep[LIMIT] = {0}, base[LIMIT] = {0}, expected[LIMIT] = {0};
    char src[4096];
    size_t pos = 0;
    for (size_t i = 0; i < count; i++) {
        unsigned x = bytes[i];
        dep[i] = i ? x % i : 0;
        base[i] = x >> 4;
        if (!i) {
            expected[i] = base[i];
            pos += (size_t)snprintf(src + pos, sizeof src - pos,
                                    "local p0={n:%u,deps:[],ignore::error 'hidden'}; ", base[i]);
        } else {
            expected[i] = expected[dep[i]] + base[i];
            pos += (size_t)snprintf(src + pos, sizeof src - pos,
                                    "local p%zu=p%u+{n:super.n+%u,deps:[p%u,p%u],same:self.n}; ", i,
                                    dep[i], base[i], dep[i], dep[i]);
        }
    }
    src[pos++] = '[';
    for (size_t i = 0; i < count; i++)
        pos += (size_t)snprintf(src + pos, sizeof src - pos, "%sp%zu", i ? "," : "", i);
    src[pos++] = ']';
    src[pos] = 0;
    struct JsonnetVm *vm = jsonnet_make();
    char *err = NULL;
    JsonnetGraph *g =
        jsonnet_evaluate_snippet_graph(vm, "packages", (JsonnetStringView){src, pos},
                                       bytes[0] & 1 ? JSONNET_GRAPH_ATTACH_LOCATIONS : 0, &err);
    assert(g && !err);
    int failed;
    char *text = jsonnet_evaluate_snippet(vm, "packages", src, &failed);
    assert(!failed);
    yyjson_doc *doc = yyjson_read(text, strlen(text), 0);
    assert(doc);
    jsonnet_realloc(vm, text, 0);
    jsonnet_destroy(vm);
    const JsonnetNode *root = jsonnet_graph_root(g);
    assert(jsonnet_array_size(root) == count);
    yyjson_val *json = yyjson_doc_get_root(doc);
    assert(yyjson_arr_size(json) == count);
    for (size_t i = 0; i < count; i++) {
        const JsonnetNode *pkg = jsonnet_array_at(root, i);
        assert(jsonnet_node_number(field(pkg, "n")) == expected[i]);
        yyjson_val *obj = yyjson_arr_get(json, i);
        assert(yyjson_get_num(yyjson_obj_get(obj, "n")) == expected[i]);
        assert(!yyjson_obj_get(obj, "ignore"));
        const JsonnetNode *deps = field(pkg, "deps");
        assert(jsonnet_array_size(deps) == (i ? 2 : 0));
        if (i) {
            assert(jsonnet_node_number(field(pkg, "same")) == expected[i]);
            assert(jsonnet_array_at(deps, 0) == jsonnet_array_at(root, dep[i]));
            assert(jsonnet_array_at(deps, 1) == jsonnet_array_at(root, dep[i]));
            assert(pkg != jsonnet_array_at(root, dep[i]));
        }
    }
    yyjson_doc_free(doc);
    jsonnet_graph_destroy(g);
    return 0;
}
