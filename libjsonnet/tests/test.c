#include "libjsonnet.h"
#include "libjsonnet_graph.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JsonnetStringView view(const char *s)
{
    return (JsonnetStringView){s, strlen(s)};
}
static JsonnetGraph *graph(struct JsonnetVm *vm, const char *source, unsigned flags)
{
    char *error = NULL;
    JsonnetGraph *g =
        jsonnet_evaluate_snippet_graph(vm, "fixture.jsonnet", view(source), flags, &error);
    if (error)
        fprintf(stderr, "%s", error);
    assert(g && !error);
    return g;
}
static const JsonnetNode *field(const JsonnetNode *n, const char *name)
{
    const JsonnetField *f = jsonnet_object_find(n, view(name));
    assert(f);
    return f->value;
}
static void rejects(struct JsonnetVm *vm, const char *source, const char *why)
{
    char *err = NULL;
    JsonnetGraph *g = jsonnet_evaluate_snippet_graph(vm, "bad", view(source), 0, &err);
    assert(!g && err && strstr(err, why));
    jsonnet_realloc(vm, err, 0);
}
static struct JsonnetJsonValue *double_it(void *ctx, const struct JsonnetJsonValue *const *args,
                                          int *ok)
{
    struct JsonnetVm *vm = ctx;
    double n;
    assert(jsonnet_json_extract_number(vm, args[0], &n));
    *ok = 1;
    return jsonnet_json_make_number(vm, 2 * n);
}
static void callback_and_errors(void)
{
    struct JsonnetVm *vm = jsonnet_make();
    jsonnet_ext_code(vm, "key", "1+2");
    jsonnet_tla_var(vm, "name", "package");
    jsonnet_native_callback(vm, "double", double_it, vm, (const char *[]){"x", NULL});
    JsonnetGraph *g =
        graph(vm, "function(name) { [name]: std.native('double')(std.extVar('key')) }", 0);
    assert(jsonnet_node_number(field(jsonnet_graph_root(g), "package")) == 6);
    jsonnet_graph_destroy(g);
    jsonnet_destroy(vm);
    vm = jsonnet_make();
    jsonnet_native_callback(vm, "double", double_it, vm, (const char *[]){"x", NULL});
    rejects(vm, "{f: function() 1}", "function");
    rejects(vm, "function() function(x) x", "function");
    rejects(vm, "function() std.native('double')", "function");
    rejects(vm, "{assert false: 'broken'}", "broken");
    rejects(vm, "local x=x; x", "stack");
    rejects(vm, "local unused=missing; true", "Unknown variable");
    int err;
    char *s = jsonnet_evaluate_snippet(vm, "cyclic", "local a=[a]; a", &err);
    assert(err && s);
    jsonnet_realloc(vm, s, 0);
    s = jsonnet_evaluate_snippet(vm, "scratch", "[3,4]", &err);
    assert(!err && !strcmp(s, "[\n   3,\n   4\n]\n"));
    jsonnet_realloc(vm, s, 0);
    jsonnet_destroy(vm);
}
static int importer(void *ctx, const char *base, const char *rel, char **found, char **buf,
                    size_t *len)
{
    (void)ctx;
    const char *path, *content;
    if (!strcmp(rel, "main")) {
        assert(!strcmp(base, ""));
        path = "pkg/main";
        content = "[import 'a',import 'a',importbin 'raw']";
    } else if (!strcmp(rel, "a")) {
        assert(!strcmp(base, "pkg/"));
        path = "pkg/a";
        content = "{answer: 42}";
    } else {
        assert(!strcmp(rel, "raw"));
        path = "pkg/raw";
        content = "\0\377";
    }
    *len = !strcmp(rel, "raw") ? 2 : strlen(content);
    *found = jsonnet_realloc(NULL, NULL, strlen(path) + 1);
    strcpy(*found, path);
    *buf = jsonnet_realloc(NULL, NULL, *len);
    memcpy(*buf, content, *len);
    return 0;
}
static void files(void)
{
    struct JsonnetVm *vm = jsonnet_make();
    jsonnet_import_callback(vm, importer, NULL);
    char *err = NULL;
    JsonnetGraph *g = jsonnet_evaluate_file_graph(vm, "main", 0, &err);
    assert(g && !err);
    jsonnet_destroy(vm);
    const JsonnetNode *root = jsonnet_graph_root(g), *raw = jsonnet_array_at(root, 2);
    assert(jsonnet_array_at(root, 0) == jsonnet_array_at(root, 1));
    assert(jsonnet_node_number(jsonnet_array_at(raw, 0)) == 0);
    assert(jsonnet_node_number(jsonnet_array_at(raw, 1)) == 255);
    assert(!jsonnet_node_origin(raw));
    jsonnet_graph_destroy(g);
}
int main(void)
{
    struct JsonnetVm *vm = jsonnet_make();
    JsonnetGraph *g = graph(vm,
                            "local dep={x:1}; local arr=[dep]; local cyclic={back:cyclic};"
                            "{ z: [dep,dep,{x:1}], a: arr+arr, c:cyclic, hidden::error 'bad',"
                            "  o: ({x:1,y:self.x}+{x:2,s:super.x}),"
                            "  b: true, n:null, ['k\\u0000y']:'a\\u0000b' }",
                            JSONNET_GRAPH_ATTACH_LOCATIONS);
    jsonnet_destroy(vm);
    const JsonnetNode *root = jsonnet_graph_root(g), *z = field(root, "z"), *a = field(root, "a");
    assert(jsonnet_node_kind(root) == JSONNET_NODE_OBJECT && jsonnet_object_size(root) == 7);
    assert(jsonnet_array_at(z, 0) == jsonnet_array_at(z, 1));
    assert(jsonnet_array_at(z, 0) != jsonnet_array_at(z, 2));
    assert(jsonnet_array_at(a, 0) == jsonnet_array_at(a, 1));
    assert(jsonnet_array_at(a, 0) == jsonnet_array_at(z, 0));
    assert(field(root, "c") == field(field(root, "c"), "back"));
    assert(jsonnet_node_number(field(field(root, "o"), "y")) == 2);
    assert(jsonnet_node_number(field(field(root, "o"), "s")) == 1);
    assert(jsonnet_node_bool(field(root, "b")));
    assert(jsonnet_node_kind(field(root, "n")) == JSONNET_NODE_NULL);
    const JsonnetField *f = jsonnet_object_find(root, (JsonnetStringView){"k\0y", 3});
    JsonnetStringView s = jsonnet_node_string(f->value);
    assert(s.size == 3 && !memcmp(s.data, "a\0b", 3));
    f = jsonnet_object_at(root, 0);
    assert(f->name.size == 1 && *f->name.data == 'a' && f->origin);
    assert(!strcmp(f->origin->filename.data, "fixture.jsonnet") &&
           !strcmp(f->origin->context.data, "Field \"a\""));
    assert(!jsonnet_object_find(root, view("hidden")) && !jsonnet_object_at(root, 7) &&
           !jsonnet_array_at(z, 3));
    jsonnet_graph_destroy(g);
    files();
    callback_and_errors();
    puts("graph and embedding tests pass");
    return 0;
}
