#include "internal.h"
#include <stdio.h>

void jn_json_quote(Arena *mem, Buffer *buf, Str text)
{
    jn_append(mem, buf, "\"", 1);
    for (size_t i = 0; i < text.size; i++) {
        unsigned char ch = (unsigned char)text.data[i];
        const char *escaped = NULL;
        switch (ch) {
        case '"':
            escaped = "\\\"";
            break;
        case '\\':
            escaped = "\\\\";
            break;
        case '\b':
            escaped = "\\b";
            break;
        case '\t':
            escaped = "\\t";
            break;
        case '\r':
            escaped = "\\r";
            break;
        case '\n':
            escaped = "\\n";
            break;
        case '\f':
            escaped = "\\f";
            break;
        }
        if (escaped)
            jn_append(mem, buf, escaped, 2);
        else if (ch < 32 || ch == 127) {
            char code[7];
            snprintf(code, sizeof code, "\\u%04x", ch);
            jn_append(mem, buf, code, 6);
        } else
            jn_append(mem, buf, text.data + i, 1);
    }
    jn_append(mem, buf, "\"", 1);
}

static void indent(Arena *mem, Buffer *buf, size_t depth)
{
    jn_append(mem, buf, "\n", 1);
    while (depth--)
        jn_append(mem, buf, "   ", 3);
}
static void write_value(Context *c, Buffer *buf, Value *v, bool pretty, size_t depth, Str name)
{
    Arena *mem = &c->mem;
    switch (v->type) {
    case V_NULL:
        jn_append(mem, buf, "null", 4);
        return;
    case V_BOOL:
        jn_append(mem, buf, v->num ? "true" : "false", v->num ? 4 : 5);
        return;
    case V_NUM: {
        char s[384];
        jn_format_number(s, sizeof s, v->num);
        jn_append(mem, buf, s, strlen(s));
        return;
    }
    case V_STR:
        jn_json_quote(mem, buf, v->text);
        return;
    case V_FUNC:
        jn_fail(c, "couldn't manifest function in JSON output.");
    default:
        break;
    }
    jn_enter(c);

    bool obj = v->type == V_OBJECT;
    size_t n = v->n;
    Str *names = NULL;
    if (obj) {
        jn_assertions(c, v);
        names = jn_keys(c, v, false, &n);
    }
    jn_append(mem, buf, obj ? "{" : "[", 1);
    for (size_t i = 0; i < n; i++) {
        if (i)
            jn_append(mem, buf, pretty ? "," : ", ", pretty ? 1 : 2);
        if (pretty)
            indent(mem, buf, depth + 1);
        Value *elem;
        if (obj) {
            jn_json_quote(mem, buf, names[i]);
            jn_append(mem, buf, ": ", 2);
            elem = jn_lookup(c, v, v->n, names[i]);
        } else
            elem = jn_force(c, v->elements[i]);
        Expr *body = obj ? jn_field_body(v, names[i]) : v->elements[i]->body;
        Loc caller = c->loc;
        Env *before = c->current_env;
        Frame frame;
        jn_push_frame(c, &frame, obj ? "object" : "thunk", obj ? name : str("array_element"));
        if (body)
            c->loc = body->loc;
        if (obj)
            c->current_env = jn_field_environment(v, names[i]);
        write_value(c, buf, elem, pretty, depth + 1,
                    body && body->kind == E_VAR && !same(body->text, str("self"))
                        ? body->text
                        : str("anonymous"));
        jn_pop_frame(c, &frame);
        c->loc = caller;
        c->current_env = before;
    }
    if (pretty && n)
        indent(mem, buf, depth);
    if (!n)
        jn_append(mem, buf, " ", 1);
    jn_append(mem, buf, obj ? "}" : "]", 1);
    jn_leave(c);
}
Str jn_render(Context *c, Value *v, bool pretty)
{
    Buffer buf = {0};
    write_value(c, &buf, v, pretty, 0, str("anonymous"));
    return (Str){buf.data, buf.len};
}

struct JsonnetNode {
    JsonnetNodeKind kind;
    JsonnetOrigin *origin;
    union {
        double number;
        Str string;
        struct {
            size_t n;
            JsonnetNode **elements;
        } arr;
        struct {
            size_t n;
            JsonnetField *fields;
        } obj;
    } as;
};
struct JsonnetGraph {
    Arena mem;
    JsonnetNode *root;
};
typedef struct Seen {
    Value *value;
    JsonnetNode *node;
    struct Seen *next;
} Seen;
typedef struct {
    Context *c;
    JsonnetGraph *g;
    Seen **seen;
    size_t cap, count;
    unsigned flags;
} Builder;
static size_t bucket(Value *v, size_t cap)
{
    uintptr_t x = (uintptr_t)v >> 3;
    x ^= x >> 16;
    x *= (uintptr_t)0x9e3779b1u;
    x ^= x >> 15;
    return x & (cap - 1);
}
static JsonnetOrigin *origin(Builder *b, Loc loc, Str context)
{
    if (!(b->flags & JSONNET_GRAPH_ATTACH_LOCATIONS) || !loc.file)
        return NULL;
    Arena *a = &b->g->mem;
    JsonnetOrigin *o = NEW(a, JsonnetOrigin);
    o->filename = jn_copy_str(a, loc.file, strlen(loc.file));
    o->context = jn_copy_str(a, context.data, context.size);
    o->begin_line = loc.line;
    o->begin_column = loc.col;
    o->end_line = loc.end_line;
    o->end_column = loc.end_col;
    return o;
}
static void rehash(Builder *b)
{
    size_t cap = b->cap ? b->cap * 2 : 64;
    Seen **slots = jn_reserve(&b->c->mem, cap, sizeof *slots);
    for (size_t i = 0; i < b->cap; i++) {
        for (Seen *s = b->seen[i]; s;) {
            Seen *next = s->next;
            size_t j = bucket(s->value, cap);
            s->next = slots[j];
            slots[j] = s;
            s = next;
        }
    }
    b->seen = slots;
    b->cap = cap;
}
static JsonnetNode *freeze(Builder *b, Value *v, JsonnetOrigin *o)
{
    if (!b->cap || b->count >= b->cap)
        rehash(b);
    size_t index = bucket(v, b->cap);
    for (Seen *s = b->seen[index]; s; s = s->next)
        if (s->value == v)
            return s->node;
    Context *c = b->c;
    jn_enter(c);
    Arena *a = &b->g->mem;
    JsonnetNode *n = NEW(a, JsonnetNode);
    Seen *s = NEW(&c->mem, Seen);
    s->value = v;
    s->node = n;
    s->next = b->seen[index];
    b->seen[index] = s;
    ++b->count;
    n->origin = o;
    switch (v->type) {
    case V_NULL:
        n->kind = JSONNET_NODE_NULL;
        break;
    case V_BOOL:
        n->kind = JSONNET_NODE_BOOL;
        n->as.number = v->num;
        break;
    case V_NUM:
        n->kind = JSONNET_NODE_NUMBER;
        n->as.number = v->num;
        break;
    case V_STR:
        n->kind = JSONNET_NODE_STRING;
        n->as.string = jn_copy_str(a, v->text.data, v->text.size);
        break;
    case V_FUNC:
        jn_fail(c, "couldn't manifest function as ValueGraph");
    case V_ARRAY:
        n->kind = JSONNET_NODE_ARRAY;
        n->as.arr.n = v->n;
        n->as.arr.elements = jn_reserve(a, v->n, sizeof *n->as.arr.elements);
        for (size_t i = 0; i < v->n; ++i) {
            Thunk *t = v->elements[i];
            JsonnetOrigin *elem = t->body ? origin(b, t->body->loc, str("")) : NULL;
            n->as.arr.elements[i] = freeze(b, jn_force(c, t), elem);
        }
        break;
    case V_OBJECT: {
        n->kind = JSONNET_NODE_OBJECT;
        jn_assertions(c, v);
        size_t count;
        Str *names = jn_keys(c, v, false, &count);
        n->as.obj.n = count;
        n->as.obj.fields = jn_reserve(a, count, sizeof(JsonnetField));
        for (size_t i = 0; i < count; i++) {
            JsonnetField *f = &n->as.obj.fields[i];
            f->name = jn_copy_str(a, names[i].data, names[i].size);
            JsonnetOrigin *field = NULL;
            if (b->flags & JSONNET_GRAPH_ATTACH_LOCATIONS) {
                Buffer ctx = {0};
                jn_append(&c->mem, &ctx, "Field ", 6);
                jn_json_quote(&c->mem, &ctx, names[i]);
                field = origin(b, jn_field_loc(v, names[i]), (Str){ctx.data, ctx.len});
            }
            f->origin = field;
            f->value = freeze(b, jn_lookup(c, v, v->n, names[i]), field);
        }
        break;
    }
    }
    jn_leave(c);
    return n;
}
JsonnetGraph *jn_new_graph(Context *c)
{
    JsonnetGraph *g = calloc(1, sizeof *g);
    if (!g)
        longjmp(c->escape, 2);
    g->mem.escape = &c->escape;
    g->mem.limit = c->vm->memory_limit;
    return g;
}
void jn_fill_graph(Context *c, JsonnetGraph *g, Value *v, Loc loc, unsigned flags)
{
    Builder b = {.g = g, .c = c, .flags = flags};
    g->root = freeze(&b, v, origin(&b, loc, str("")));
    g->mem.escape = NULL;
}
void jsonnet_graph_destroy(JsonnetGraph *g)
{
    if (g) {
        jn_clear_arena(&g->mem);
        free(g);
    }
}
const JsonnetNode *jsonnet_graph_root(const JsonnetGraph *g)
{
    return g->root;
}
JsonnetNodeKind jsonnet_node_kind(const JsonnetNode *n)
{
    return n->kind;
}
const JsonnetOrigin *jsonnet_node_origin(const JsonnetNode *n)
{
    return n->origin;
}
int jsonnet_node_bool(const JsonnetNode *n)
{
    return n->as.number != 0;
}
double jsonnet_node_number(const JsonnetNode *n)
{
    return n->as.number;
}
Str jsonnet_node_string(const JsonnetNode *n)
{
    return n->as.string;
}
size_t jsonnet_array_size(const JsonnetNode *n)
{
    return n->as.arr.n;
}
const JsonnetNode *jsonnet_array_at(const JsonnetNode *n, size_t i)
{
    return i < n->as.arr.n ? n->as.arr.elements[i] : NULL;
}
size_t jsonnet_object_size(const JsonnetNode *n)
{
    return n->as.obj.n;
}
const JsonnetField *jsonnet_object_at(const JsonnetNode *n, size_t i)
{
    return i < n->as.obj.n ? &n->as.obj.fields[i] : NULL;
}
const JsonnetField *jsonnet_object_find(const JsonnetNode *n, Str key)
{
    size_t lo = 0, hi = n->as.obj.n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int diff = jn_str_cmp(key, n->as.obj.fields[mid].name);
        if (!diff)
            return &n->as.obj.fields[mid];
        if (diff < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return NULL;
}
