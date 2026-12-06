#include "internal.h"
#include <stdio.h>
#include <limits.h>
#include <math.h>
#include <locale.h>

char *jsonnet_realloc(struct JsonnetVm *vm, char *buf, size_t n)
{
    (void)vm;
    if (!n) {
        free(buf);
        return NULL;
    }
    char *p = realloc(buf, n);
    if (!p)
        abort();
    return p;
}
static char *duplicate(Str s)
{
    char *p = jsonnet_realloc(NULL, NULL, s.size + 1);
    if (s.size)
        memcpy(p, s.data, s.size);
    p[s.size] = 0;
    return p;
}
const char *jsonnet_version(void)
{
    return LIB_JSONNET_VERSION;
}
struct JsonnetVm *jsonnet_make(void)
{
    struct JsonnetVm *vm = calloc(1, sizeof *vm);
    if (!vm)
        abort();
    vm->max_stack = 500;
    vm->max_trace = 20;
    vm->newline = true;
    vm->gc_min = 1000;
    vm->gc_growth = 2;
    return vm;
}
void jsonnet_max_stack(struct JsonnetVm *vm, unsigned x)
{
    vm->max_stack = x;
}
void jsonnet_max_trace(struct JsonnetVm *vm, unsigned x)
{
    vm->max_trace = x;
}
void jsonnet_gc_min_objects(struct JsonnetVm *vm, unsigned x)
{
    vm->gc_min = x;
}
void jsonnet_gc_growth_trigger(struct JsonnetVm *vm, double x)
{
    if (isfinite(x) && x >= 1)
        vm->gc_growth = x;
}
void jsonnet_string_output(struct JsonnetVm *vm, int x)
{
    vm->string_output = x != 0;
}
void jsonnet_set_trailing_newline(struct JsonnetVm *vm, int x)
{
    vm->newline = x != 0;
}
void jsonnet_import_callback(struct JsonnetVm *vm, JsonnetImportCallback *cb, void *ctx)
{
    vm->importer = cb;
    vm->import_ctx = ctx;
    vm->import_from_file = false;
}
void jsonnet_import_callback_from_file(struct JsonnetVm *vm, JsonnetImportCallback *cb, void *ctx)
{
    jsonnet_import_callback(vm, cb, ctx);
    vm->import_from_file = true;
}
static void option(Opt **opts, const char *key, const char *val, bool code)
{
    Opt *o = *opts;
    while (o && strcmp(o->key, key))
        o = o->next;
    if (!o) {
        o = calloc(1, sizeof *o);
        if (!o)
            abort();
        o->key = duplicate(str(key));
        o->next = *opts;
        *opts = o;
    }
    free(o->val);
    o->val = duplicate(str(val));
    o->code = code;
}
void jsonnet_ext_var(struct JsonnetVm *vm, const char *k, const char *v)
{
    option(&vm->ext, k, v, false);
}
void jsonnet_ext_code(struct JsonnetVm *vm, const char *k, const char *v)
{
    option(&vm->ext, k, v, true);
}
void jsonnet_tla_var(struct JsonnetVm *vm, const char *k, const char *v)
{
    option(&vm->tla, k, v, false);
}
void jsonnet_tla_code(struct JsonnetVm *vm, const char *k, const char *v)
{
    option(&vm->tla, k, v, true);
}
void jsonnet_jpath_add(struct JsonnetVm *vm, const char *v)
{
    Opt *o = calloc(1, sizeof *o);
    if (!o)
        abort();
    o->val = duplicate(str(v));
    o->next = vm->paths;
    vm->paths = o;
}
void jsonnet_native_callback(struct JsonnetVm *vm, const char *name, JsonnetNativeCallback *cb,
                             void *ctx, const char *const *params)
{
    Native *n = calloc(1, sizeof *n);
    if (!n)
        abort();
    n->name = duplicate(str(name));
    n->cb = cb;
    n->ctx = ctx;
    while (params[n->n])
        ++n->n;
    n->params = calloc(n->n + 1, sizeof(char *));
    if (!n->params)
        abort();
    for (size_t i = 0; i < n->n; i++)
        n->params[i] = duplicate(str(params[i]));
    n->next = vm->natives;
    vm->natives = n;
}
void jsonnet_destroy(struct JsonnetVm *vm)
{
    if (!vm)
        return;
    Opt *lists[] = {vm->ext, vm->tla, vm->paths};
    for (size_t i = 0; i < 3; i++)
        for (Opt *o = lists[i]; o;) {
            Opt *next = o->next;
            free(o->key);
            free(o->val);
            free(o);
            o = next;
        }
    while (vm->natives) {
        Native *n = vm->natives;
        vm->natives = n->next;
        for (size_t i = 0; i < n->n; i++)
            free(n->params[i]);
        free(n->params);
        free(n->name);
        free(n);
    }
    free(vm);
}
Cleanup *jn_on_exit_eval(Context *c, void (*fn)(void *), void *arg)
{
    Cleanup *cl = NEW(&c->mem, Cleanup);
    cl->fn = fn;
    cl->arg = arg;
    cl->next = c->cleanup;
    c->cleanup = cl;
    return cl;
}
void jn_finish_cleanup(Cleanup *cl)
{
    if (cl->fn && cl->arg)
        cl->fn(cl->arg);
    cl->arg = NULL;
}
Env *jn_file_env(Context *c, const char *file)
{
    Env *env = jn_scope(c, NULL);
    Expr *e = NEW(&c->mem, Expr);
    e->kind = E_STD;
    e->text = str(file);
    e->loc = (Loc){file, 1, 1, 1, 1};
    jn_bind(c, env, str("std"), jn_lazy(c, e, env));
    return env;
}
static Expr *compile(Context *c, const char *file, Str src)
{
    Expr *e = jn_parse(c, file, src);
    jn_check_expr(c, e);
    return e;
}
static Thunk *option_value(Context *c, Opt *o)
{
    if (!o->code)
        return jn_ready(c, jn_string_value(c, str(o->val)));
    return jn_lazy(c, compile(c, o->key, str(o->val)), jn_file_env(c, o->key));
}
Value *jn_external(Context *c, Str name)
{
    for (Binding *b = c->ext; b; b = b->next)
        if (same(b->name, name))
            return jn_force(c, b->thunk);
    for (Opt *o = c->vm->ext; o; o = o->next)
        if (same(str(o->key), name)) {
            Binding *b = NEW(&c->mem, Binding);
            b->name = name;
            b->thunk = option_value(c, o);
            b->next = c->ext;
            c->ext = b;
            return jn_force(c, b->thunk);
        }
    jn_fail(c, "undefined external variable: %.*s", (int)name.size, name.data);
}

struct Imported {
    const char *base;
    Str rel, bytes;
    const char *path;
    Thunk *code;
    Imported *next;
};
static const char *join_path(Context *c, Str dir, Str rel)
{
    Buffer buf = {0};
    jn_append(&c->mem, &buf, dir.data, dir.size);
    if (dir.size && dir.data[dir.size - 1] != '/')
        jn_append(&c->mem, &buf, "/", 1);
    jn_append(&c->mem, &buf, rel.data, rel.size);
    return buf.data;
}
static void close_file(void *fp)
{
    fclose(fp);
}
static Imported *read_import(Context *c, const char *from, Str rel)
{
    if (!rel.size)
        jn_fail(c, "couldn't open import \"\": the empty string is not a valid filename");
    if (memchr(rel.data, 0, rel.size))
        jn_fail(c, "import path contains NUL");
    const char *slash = strrchr(from, '/');
    Str dir = {from, slash ? (size_t)(slash + 1 - from) : 0};
    const char *base = c->vm->import_from_file ? from : jn_copy_str(&c->mem, dir.data, dir.size).data;
    for (Imported *i = c->imports; i; i = i->next)
        if (!strcmp(i->base, base) && same(i->rel, rel))
            return i;
    Imported *i = NEW(&c->mem, Imported);
    i->base = base;
    i->rel = rel;
    if (c->vm->importer) {
        Cleanup *p = jn_on_exit_eval(c, free, NULL), *b = jn_on_exit_eval(c, free, NULL);
        char *path = NULL, *bytes = NULL;
        size_t n = 0;
        const char *request = jn_copy_str(&c->mem, rel.data, rel.size).data;
        int err = c->vm->importer(c->vm->import_ctx, base, request, &path, &bytes, &n);
        p->arg = path;
        b->arg = bytes;
        if (err && !(c->vm->import_from_file && err == JSONNET_IMPORT_LOCAL))
            jn_fail(c, "couldn't open import \"%s\": %.*s", request, (int)n, bytes ? bytes : "");
        if (!err) {
            if (!path || (!bytes && n))
                jn_fail(c, "invalid import callback result");
            i->path = jn_copy_str(&c->mem, path, strlen(path)).data;
            i->bytes = jn_copy_str(&c->mem, bytes, n);
        }
        jn_finish_cleanup(p);
        jn_finish_cleanup(b);
    }
    if (!i->path) {
        bool absolute = rel.size && rel.data[0] == '/';
        i->path = join_path(c, absolute ? str("") : dir, rel);
        Cleanup *cl = jn_on_exit_eval(c, close_file, NULL);
        FILE *fp = fopen(i->path, "rb");
        for (Opt *o = c->vm->paths; !absolute && !fp && o; o = o->next) {
            i->path = join_path(c, str(o->val), rel);
            fp = fopen(i->path, "rb");
        }
        if (!fp) {
            Buffer quoted = {0};
            jn_json_quote(&c->mem, &quoted, rel);
            jn_fail(c, "couldn't open import %s: no match locally or in the Jsonnet library paths.",
                    quoted.data);
        }
        cl->arg = fp;
        char bytes[8192];
        size_t n;
        Buffer buf = {0};
        while ((n = fread(bytes, 1, sizeof bytes, fp)))
            jn_append(&c->mem, &buf, bytes, n);
        if (ferror(fp))
            jn_fail(c, "cannot read %s", i->path);
        jn_finish_cleanup(cl);
        i->bytes = (Str){buf.data ? buf.data : "", buf.len};
    }
    /* Canonical paths supplied by the importer identify an evaluated module
       across distinct import sites. */
    for (Imported *prev = c->imports; prev; prev = prev->next)
        if (!strcmp(prev->path, i->path))
            return prev;
    i->next = c->imports;
    c->imports = i;
    return i;
}
Value *jn_load_import(Context *c, const char *from, Str rel, Str kind)
{
    Imported *i = read_import(c, from, rel);
    if (same(kind, str("importstr")))
        return jn_string_value(c, i->bytes);
    if (same(kind, str("importbin"))) {
        Value *a = jn_array(c, i->bytes.size);
        for (size_t j = 0; j < a->n; j++)
            a->elements[j] = jn_ready(c, jn_number(c, (unsigned char)i->bytes.data[j]));
        return a;
    }
    if (!i->code)
        i->code = jn_lazy(c, compile(c, i->path, i->bytes), jn_file_env(c, i->path));
    i->code->name = str("import");
    return jn_force(c, i->code);
}
typedef enum { OUT_JSON, OUT_MULTI, OUT_STREAM, OUT_GRAPH } Mode;
static Str manifest(Context *c, Value *v)
{
    if (!c->vm->string_output)
        return jn_render(c, v, true);
    if (v->type != V_STR)
        jn_fail(c, "expected string result, got: %s", jn_type_name(v->type));
    return v->text;
}
static char *output(Context *c, Value *v, Mode mode)
{
    Buffer buf = {0};
    size_t n = 1;
    Str *names = NULL;
    if (mode == OUT_MULTI) {
        if (v->type != V_OBJECT)
            jn_fail(c,
                    "multi mode: top-level object was a %s, should be an object whose keys are "
                    "filenames and values hold the JSON for that file.",
                    jn_type_name(v->type));
        jn_assertions(c, v);
        names = jn_keys(c, v, false, &n);
    }
    if (mode == OUT_STREAM) {
        if (v->type != V_ARRAY)
            jn_fail(c,
                    "stream mode: top-level object was a %s, should be an array whose elements "
                    "hold the JSON for each document in the stream.",
                    jn_type_name(v->type));
        n = v->n;
    }
    for (size_t j = 0; j < n; ++j) {
        Value *one = v;
        if (mode == OUT_MULTI) {
            if (memchr(names[j].data, 0, names[j].size))
                jn_fail(c, "output filename contains NUL");
            jn_append(&c->mem, &buf, names[j].data, names[j].size);
            jn_append(&c->mem, &buf, "", 1);
            one = jn_lookup(c, v, v->n, names[j]);
        } else if (mode == OUT_STREAM)
            one = jn_force(c, v->elements[j]);
        Str s = manifest(c, one);
        jn_append(&c->mem, &buf, s.data, s.size);
        if (c->vm->newline)
            jn_append(&c->mem, &buf, "\n", 1);
        if (mode != OUT_JSON)
            jn_append(&c->mem, &buf, "", 1);
    }
    return duplicate((Str){buf.data, buf.len});
}
typedef struct {
    JsonnetGraph *graph;
    char *text;
    char *error;
} Result;
static Result evaluate(struct JsonnetVm *vm, const char *filename, const Str *source, Mode mode,
                       unsigned flags, void *stack_anchor)
{
    Context *c = calloc(1, sizeof *c);
    if (!c)
        abort();
    c->vm = vm;
    c->preserve_identity = mode == OUT_GRAPH;
    c->mem.escape = &c->escape;
    c->mem.limit = vm->memory_limit;
    Result *r = calloc(1, sizeof *r);
    if (!r)
        abort();
    c->mem.gc = tinygc_create(stack_anchor);
    if (!c->mem.gc || tinygc_add_root(c->mem.gc, c, sizeof *c) != 0)
        abort();
    tinygc_set_threshold(c->mem.gc, SIZE_MAX);
    c->mem.gc_min = c->mem.next_gc = vm->gc_min;
    c->mem.gc_growth = vm->gc_growth;
    int err = setjmp(c->escape);
    if (!err) {
        if (flags & ~JSONNET_GRAPH_ATTACH_LOCATIONS)
            jn_fail(c, "unknown graph flags");
        Str src;
        const char *file = filename;
        if (source)
            src = *source;
        else {
            Imported *i = read_import(c, "", str(filename));
            src = i->bytes;
            file = i->path;
        }
        Expr *e = compile(c, file, src);
        c->calls = 1;
        Value *v = jn_eval(c, e, jn_file_env(c, file));
        c->calls = 0;
        if (v->type == V_FUNC) {
            c->loc = (Loc){.file = "Top-level function"};
            Binding *args = NULL;
            for (Opt *o = vm->tla; o; o = o->next) {
                Binding *b = NEW(&c->mem, Binding);
                b->name = str(o->key);
                b->thunk = option_value(c, o);
                b->next = args;
                args = b;
            }
            v = jn_invoke(c, v, args, false);
        }
        c->loc = (Loc){.file = "During manifestation"};
        if (mode == OUT_GRAPH) {
            r->graph = jn_new_graph(c);
            jn_fill_graph(c, r->graph, v, e->loc, flags);
        } else
            r->text = output(c, v, mode);
    } else {
        jsonnet_graph_destroy(r->graph);
        r->graph = NULL;
        r->error =
            err == 2 ? duplicate(str("RUNTIME ERROR: allocation limit exceeded\n")) : c->error;
    }
    for (Cleanup *cl = c->cleanup; cl; cl = cl->next)
        jn_finish_cleanup(cl);
    jn_clear_arena(&c->mem);
    free(c);
    Result result = *r;
    free(r);
    return result;
}
/* Keep the collector boundary outside every evaluation frame. */
static Result run(struct JsonnetVm *vm, const char *filename, const Str *source, Mode mode,
                  unsigned flags)
{
    void *anchor = NULL;
    locale_t numeric = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (!numeric)
        abort();
    locale_t previous = uselocale(numeric);
    Result result = evaluate(vm, filename, source, mode, flags, &anchor);
    uselocale(previous);
    freelocale(numeric);
    return result;
}
JsonnetGraph *jsonnet_evaluate_file_graph(struct JsonnetVm *vm, const char *file, unsigned flags,
                                          char **error)
{
    Result r = run(vm, file, NULL, OUT_GRAPH, flags);
    *error = r.error;
    return r.graph;
}
JsonnetGraph *jsonnet_evaluate_snippet_graph(struct JsonnetVm *vm, const char *file, Str source,
                                             unsigned flags, char **error)
{
    Result r = run(vm, file, &source, OUT_GRAPH, flags);
    *error = r.error;
    return r.graph;
}
static char *text_result(struct JsonnetVm *vm, const char *file, const char *src, Mode mode,
                         int *error)
{
    Str s = src ? str(src) : str("");
    Result r = run(vm, file, src ? &s : NULL, mode, 0);
    *error = r.error != NULL;
    return r.error ? r.error : r.text;
}
#define EVALUATE(suffix, mode)                                                                     \
    char *jsonnet_evaluate_file##suffix(struct JsonnetVm *vm, const char *f, int *err)             \
    {                                                                                              \
        return text_result(vm, f, NULL, mode, err);                                                \
    }                                                                                              \
    char *jsonnet_evaluate_snippet##suffix(struct JsonnetVm *vm, const char *f, const char *s,     \
                                           int *err)                                               \
    {                                                                                              \
        return text_result(vm, f, s, mode, err);                                                   \
    }
EVALUATE(, OUT_JSON)
EVALUATE(_multi, OUT_MULTI)
EVALUATE(_stream, OUT_STREAM)
