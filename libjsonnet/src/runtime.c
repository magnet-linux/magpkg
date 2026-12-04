#include "internal.h"
#include <math.h>
#include <stdio.h>

const char *jn_type_name(Type t)
{
    static const char *const names[] = {"null",  "boolean", "number",  "string",
                                        "array", "object",  "function"};
    return names[t];
}
void jn_require_type(Context *c, Value *v, Type t)
{
    if (v->type != t)
        jn_fail(c, "expected %s, got %s", jn_type_name(t), jn_type_name(v->type));
}
Value *jn_value(Context *c, Type t)
{
    Value *v = NEW(&c->mem, Value);
    v->type = t;
    return v;
}
Value *jn_number(Context *c, double n)
{
    if (isnan(n))
        jn_fail(c, "not a number");
    if (!isfinite(n))
        jn_fail(c, "overflow");
    Value *v = jn_value(c, V_NUM);
    v->num = n;
    return v;
}
Value *jn_boolean(Context *c, bool b)
{
    Value *v = jn_value(c, V_BOOL);
    v->num = b;
    return v;
}
Value *jn_string_value(Context *c, Str s)
{
    /* All strings crossing the VM boundary are valid UTF-8. Preserve the
       original storage on the common path. */
    size_t good = 0;
    Buffer repaired = {0};
    for (size_t pos = 0; pos < s.size;) {
        size_t start = pos;
        if ((unsigned char)s.data[pos] < 128) {
            ++pos;
            continue;
        }
        if (jn_utf8_read(s, &pos) < 0) {
            jn_append(&c->mem, &repaired, s.data + good, start - good);
            jn_utf8_append(&c->mem, &repaired, 0xfffd);
            good = pos = start + 1;
        }
    }
    if (repaired.data) {
        jn_append(&c->mem, &repaired, s.data + good, s.size - good);
        s = (Str){repaired.data, repaired.len};
    }
    Value *v = jn_value(c, V_STR);
    v->text = s;
    return v;
}
Value *jn_array(Context *c, size_t n)
{
    Value *v = jn_value(c, V_ARRAY);
    v->n = v->cap = n;
    if (n)
        v->elements = jn_reserve(&c->mem, n, sizeof *v->elements);
    return v;
}
void jn_push_element(Context *c, Value *v, Thunk *th)
{
    if (v->n == v->cap)
        v->elements = jn_grow(&c->mem, v->elements, v->n, &v->cap, sizeof *v->elements);
    v->elements[v->n++] = th;
}
Thunk *jn_ready(Context *c, Value *v)
{
    Thunk *t = NEW(&c->mem, Thunk);
    t->value = v;
    return t;
}
Thunk *jn_lazy(Context *c, Expr *e, Env *env)
{
    Thunk *t = NEW(&c->mem, Thunk);
    t->body = e;
    t->env = env;
    return t;
}
Env *jn_scope(Context *c, Env *parent)
{
    Env *env = NEW(&c->mem, Env);
    if (parent) {
        env->self = parent->self;
        env->super_limit = parent->super_limit;
        env->root = parent->root;
    }
    env->parent = parent;
    return env;
}
void jn_bind(Context *c, Env *env, Str name, Thunk *thunk)
{
    Binding *b = NEW(&c->mem, Binding);
    b->name = name;
    b->thunk = thunk;
    b->next = env->vars;
    env->vars = b;
    if (!thunk->value && !thunk->name.data)
        thunk->name = name;
}
static Thunk *find_var(Env *env, Str name)
{
    for (; env; env = env->parent)
        for (Binding *b = env->vars; b; b = b->next)
            if (same(name, b->name))
                return b->thunk;
    return NULL;
}
static void locals(Context *c, Env *env, Item *items)
{
    for (Item *i = items; i; i = i->next)
        if (i->kind == ITEM_LOCAL)
            jn_bind(c, env, i->name, jn_lazy(c, i->body, env));
}
Value *jn_force(Context *c, Thunk *t)
{
    if (t->value)
        return t->value;
    Frame frame;
    jn_push_frame(c, &frame, t->name.data ? "thunk" : NULL, t->name);
    if (t->map_func) {
        if (t->map_func->builtin || t->map_func->native) {
            Binding arg = {.thunk = t->arg};
            t->value = jn_invoke(c, t->map_func, &arg, false);
        } else {
            Env *env = jn_scope(c, t->map_func->env);
            jn_bind(c, env, t->map_func->function->items->name, t->arg);
            t->value = jn_eval(c, t->map_func->function->a, env);
        }
    } else
        t->value = jn_eval(c, t->body, t->env);
    jn_pop_frame(c, &frame);
    return t->value;
}
int64_t jn_integer(Context *c, Value *v)
{
    jn_require_type(c, v, V_NUM);
    if (fabs(v->num) > 9007199254740991.)
        jn_fail(c, "numeric value outside safe integer range for bitwise operation.");
    return (int64_t)v->num;
}

Value *jn_object(Context *c, Layer *layer)
{
    Value *v = jn_value(c, V_OBJECT);
    v->n = 1;
    v->layers = jn_reserve(&c->mem, 1, sizeof *v->layers);
    v->layers[0] = layer;
    layer->leaf = v;
    return v;
}
void jn_add_entry(Context *c, Layer *l, Entry entry)
{
    for (size_t i = 0; i < l->n; i++)
        if (same(l->fields[i].key, entry.key))
            jn_fail(c, "duplicate field name: \"%.*s\"", (int)entry.key.size, entry.key.data);
    if (l->n == l->cap)
        l->fields = jn_grow(&c->mem, l->fields, l->n, &l->cap, sizeof *l->fields);
    l->fields[l->n++] = entry;
}
static Entry *find_entry(Value *obj, size_t *limit, Str name)
{
    while (*limit) {
        Layer *l = obj->layers[--*limit];
        if (l->omit.data && same(l->omit, name)) {
            *limit -= l->skip_layers;
            continue;
        }
        for (size_t i = 0; i < l->n; ++i)
            if (same(name, l->fields[i].key))
                return &l->fields[i];
    }
    return NULL;
}
bool jn_has_field(Value *obj, size_t limit, Str name, bool hidden)
{
    bool found = false;
    Entry *entry;
    while ((entry = find_entry(obj, &limit, name))) {
        found = true;
        if (hidden)
            return true;
        unsigned vis = entry->field ? entry->field->visibility : 1;
        if (vis != 1)
            return vis != 2;
    }
    return found;
}
static int cmp_keys(const void *a, const void *b)
{
    return jn_str_cmp(*(const Str *)a, *(const Str *)b);
}
Str *jn_keys(Context *c, Value *obj, bool hidden, size_t *size)
{
    jn_require_type(c, obj, V_OBJECT);
    size_t count = 0;
    for (size_t i = 0; i < obj->n; i++)
        count += obj->layers[i]->n;
    Str *names = jn_reserve(&c->mem, count, sizeof *names);
    size_t n = 0;
    for (size_t i = 0; i < obj->n; i++)
        for (size_t j = 0; j < obj->layers[i]->n; j++)
            names[n++] = obj->layers[i]->fields[j].key;
    qsort(names, n, sizeof *names, cmp_keys);
    size_t out = 0;
    for (size_t i = 0; i < n; i++)
        if ((!i || !same(names[i - 1], names[i])) && jn_has_field(obj, obj->n, names[i], hidden))
            names[out++] = names[i];
    *size = out;
    return names;
}
Env *jn_field_environment(Value *obj, Str name)
{
    size_t n = obj->n;
    Entry *e = find_entry(obj, &n, name);
    return e ? e->env : NULL;
}
Expr *jn_field_body(Value *obj, Str name)
{
    size_t n = obj->n;
    Entry *e = find_entry(obj, &n, name);
    return e && e->field ? e->field->body : NULL;
}
Loc jn_field_loc(Value *obj, Str name)
{
    size_t n = obj->n;
    Entry *e = find_entry(obj, &n, name);
    return e && e->field ? e->field->loc : (Loc){0};
}
static Env *layer_scope(Context *c, Value *obj, size_t index, Env *parent)
{
    Env *env = jn_scope(c, parent);
    env->self = obj;
    env->super_limit = index;
    if (!env->root)
        env->root = obj;
    locals(c, env, obj->layers[index]->items);
    return env;
}
static Str value_name(Context *c, Value *v)
{
    for (Env *env = c->current_env; env; env = env->parent)
        for (Binding *b = env->vars; b; b = b->next)
            if (b->thunk->value == v)
                return b->name;
    return str("anonymous");
}
void jn_assertions(Context *c, Value *obj)
{
    if (obj->checked)
        return;
    obj->checked = true;
    for (size_t j = obj->n; j > 0; j--) {
        Layer *l = obj->layers[j - 1];
        Env *env = NULL;
        for (Item *i = l->items; i; i = i->next)
            if (i->kind == ITEM_ASSERT) {
                if (!env)
                    env = layer_scope(c, obj, j - 1, l->env);
                Frame frame;
                jn_push_frame(c, &frame, "thunk", str("object_assert"));
                jn_eval(c, i->body, env);
                jn_pop_frame(c, &frame);
            }
    }
}
struct Cache {
    Entry *entry;
    size_t layer;
    Value *v;
    Cache *next;
};
Value *jn_lookup(Context *c, Value *obj, size_t limit, Str name)
{
    jn_require_type(c, obj, V_OBJECT);
    jn_assertions(c, obj);
    Entry *e = find_entry(obj, &limit, name);
    if (!e)
        jn_fail(c, "field does not exist: %.*s", (int)name.size, name.data);
    if (e->constant)
        return e->constant;
    for (Cache *m = obj->cache; m; m = m->next)
        if (m->entry == e && m->layer == limit) {
            if (m->v)
                return m->v;
            break;
        }
    Cache *m = NULL;
    if (c->preserve_identity || obj->layers[limit]->cache_fields) {
        m = NEW(&c->mem, Cache);
        m->entry = e;
        m->layer = limit;
        m->next = obj->cache;
        obj->cache = m;
    }
    Frame frame;
    jn_push_frame(c, &frame, "object", value_name(c, obj->layers[limit]->leaf));
    Env *env = layer_scope(c, obj, limit, e->env);
    Value *v = jn_eval(c, e->field->body, env);
    if (e->field->additive && jn_has_field(obj, limit, name, true)) {
        Value *base = jn_lookup(c, obj, limit, name);
        v = jn_combine(c, base, v);
    }
    jn_pop_frame(c, &frame);
    if (m)
        m->v = v;
    return v;
}
Value *jn_combine(Context *c, Value *a, Value *b)
{
    if (a->type == V_STR || b->type == V_STR) {
        Str left = a->type == V_STR ? a->text : jn_render(c, a, false);
        Str right = b->type == V_STR ? b->text : jn_render(c, b, false);
        Buffer buf = {0};
        jn_append(&c->mem, &buf, left.data, left.size);
        jn_append(&c->mem, &buf, right.data, right.size);
        return jn_string_value(c, (Str){buf.data, buf.len});
    }
    jn_require_type(c, b, a->type);
    if (a->type == V_NUM)
        return jn_number(c, a->num + b->num);
    if (a->type == V_ARRAY) {
        Value *v = jn_array(c, a->n + b->n);
        if (a->n)
            memcpy(v->elements, a->elements, a->n * sizeof *a->elements);
        if (b->n)
            memcpy(v->elements + a->n, b->elements, b->n * sizeof *b->elements);
        return v;
    }
    if (a->type == V_OBJECT) {
        Value *v = jn_value(c, V_OBJECT);
        v->n = a->n + b->n;
        v->layers = jn_reserve(&c->mem, v->n, sizeof *v->layers);
        memcpy(v->layers, a->layers, a->n * sizeof *a->layers);
        memcpy(v->layers + a->n, b->layers, b->n * sizeof *b->layers);
        return v;
    }
    jn_fail(c, "binary operator + does not operate on %s", jn_type_name(a->type));
}
static bool truth(Context *c, Value *v)
{
    jn_require_type(c, v, V_BOOL);
    return v->num != 0;
}

static int compare(Context *c, Value *a, Value *b)
{
    if (a->type != b->type)
        jn_fail(c, "cannot compare %s and %s", jn_type_name(a->type), jn_type_name(b->type));
    switch (a->type) {
    case V_NUM:
        return (a->num > b->num) - (a->num < b->num);
    case V_STR:
        return jn_str_cmp(a->text, b->text);
    case V_ARRAY:
        return (int)jn_std_call(c, "__compare_array", (Value *[]){a, b}, 2)->num;
    default:
        jn_fail(c, "values of type %s cannot be ordered", jn_type_name(a->type));
    }
}

static Value *binary(Context *c, Expr *e, Env *env)
{
    Str op = e->text;
    if (same(op, str("==")) || same(op, str("!=")) || same(op, str("%"))) {
        bool modulo = op.data[0] == '%';
        Value *std = jn_init_std(c);
        Value *fn = jn_lookup(c, std, std->n, str(modulo ? "mod" : "equals"));
        Binding rhs = {.thunk = jn_lazy(c, e->b, env)};
        Binding lhs = {.thunk = jn_lazy(c, e->a, env), .next = &rhs};
        Value *v = jn_invoke(c, fn, &lhs, !modulo);
        return op.data[0] == '!' ? jn_boolean(c, !v->num) : v;
    }
    Value *a = jn_eval(c, e->a, env);
    if (same(op, str("&&")) && !truth(c, a))
        return a;
    if (same(op, str("||")) && truth(c, a))
        return a;
    if (same(op, str("in")) && e->b->kind == E_VAR && same(e->b->text, str("super"))) {
        jn_require_type(c, a, V_STR);
        if (!env->self)
            jn_fail(c, "super outside object");
        return jn_boolean(c, jn_has_field(env->self, env->super_limit, a->text, true));
    }
    Value *b = jn_eval(c, e->b, env);
    if (same(op, str("+"))) {
        if (a->type == V_STR && b->type != V_STR)
            c->loc = e->b->loc;
        if (b->type == V_STR && a->type != V_STR)
            c->loc = e->a->loc;
        return jn_combine(c, a, b);
    }
    if (same(op, str("&&")) || same(op, str("||")))
        return jn_boolean(c, truth(c, b));
    if (same(op, str("<")) || same(op, str("<=")) || same(op, str(">")) || same(op, str(">="))) {
        int cmp = compare(c, a, b);
        return jn_boolean(c, (op.data[0] == '<' ? cmp < 0 : cmp > 0) || (op.size == 2 && cmp == 0));
    }
    if (same(op, str("in"))) {
        jn_require_type(c, a, V_STR);
        jn_require_type(c, b, V_OBJECT);
        return jn_boolean(c, jn_has_field(b, b->n, a->text, true));
    }
    jn_require_type(c, a, V_NUM);
    jn_require_type(c, b, V_NUM);
    switch (op.data[0]) {
    case '-':
        return jn_number(c, a->num - b->num);
    case '*':
        return jn_number(c, a->num * b->num);
    case '/':
        if (b->num == 0)
            jn_fail(c, "division by zero.");
        return jn_number(c, a->num / b->num);
    }
    int64_t x = jn_integer(c, a), y = jn_integer(c, b), r = 0;
    switch (op.data[0]) {
    case '&':
        r = x & y;
        break;
    case '|':
        r = x | y;
        break;
    case '^':
        r = x ^ y;
        break;
    case '<':
    case '>':
        if (y < 0)
            jn_fail(c, "shift by negative exponent.");
        if (op.data[0] == '<') {
            unsigned shift = (unsigned)y & 63;
            if (shift && (uint64_t)llabs(x) >= (UINT64_C(1) << (63 - shift)))
                jn_fail(c, "numeric value outside safe integer range for bitwise operation.");
            r = (int64_t)((uint64_t)x << shift);
        } else
            r = x >> ((unsigned)y & 63);
        break;
    }
    return jn_number(c, (double)r);
}

static void expand(Context *c, Expr *e, Clause *cl, Env *env, Value *v)
{
    jn_enter(c);
    if (cl) {
        Value *seq = jn_eval(c, cl->value, env);
        if (!cl->name.data) {
            if (truth(c, seq))
                expand(c, e, cl->next, env, v);
        } else {
            if (seq->type != V_ARRAY)
                jn_fail(c, "In comprehension, can only iterate over array.");
            for (size_t j = 0; j < seq->n; j++) {
                Env *inner = jn_scope(c, env);
                jn_bind(c, inner, cl->name, seq->elements[j]);
                expand(c, e, cl->next, inner, v);
            }
        }
    } else
        for (Item *i = e->items; i; i = i->next) {
            if (i->kind == ITEM_VALUE) {
                Thunk *t = jn_lazy(c, i->body, env);
                t->name = str("array_element");
                jn_push_element(c, v, t);
            } else if (i->kind == ITEM_FIELD) {
                Value *key = jn_eval(c, i->key, env);
                if (key->type != V_NULL) {
                    jn_require_type(c, key, V_STR);
                    jn_add_entry(c, v->layers[0], (Entry){key->text, i, env, NULL});
                }
            }
        }
    jn_leave(c);
}
static Value *index_value(Context *c, Expr *e, Env *env)
{
    bool super = e->a->kind == E_VAR && same(e->a->text, str("super"));
    Value *obj = super ? env->self : jn_eval(c, e->a, env);
    if (!obj)
        jn_fail(c, "super outside object");
    Value *key = jn_eval(c, e->b, env);
    if (obj->type == V_OBJECT) {
        jn_require_type(c, key, V_STR);
        return jn_lookup(c, obj, super ? env->super_limit : obj->n, key->text);
    }
    if (obj->type == V_ARRAY) {
        if (key->type == V_STR) {
            Buffer buf = {0};
            jn_json_quote(&c->mem, &buf, key->text);
            jn_fail(c, "attempted index an array with string %s.", buf.data);
        }
        jn_require_type(c, key, V_NUM);
        double idx = floor(key->num);
        if (idx < 0 || idx >= (double)obj->n)
            jn_fail(c, "array bounds error: %g not within [0, %zu)", idx, obj->n);
        if (idx != key->num)
            jn_fail(c, "array index was not integer: %g", key->num);
        return jn_force(c, obj->elements[(size_t)idx]);
    }
    jn_require_type(c, obj, V_STR);
    int64_t n = jn_integer(c, key);
    if (n < 0)
        jn_fail(c, "string index out of bounds");
    size_t pos = 0, start = 0;
    for (int64_t i = 0; i <= n; i++) {
        start = pos;
        if (jn_utf8_read(obj->text, &pos) < 0)
            jn_fail(c, "string index out of bounds");
    }
    return jn_string_value(c, (Str){obj->text.data + start, pos - start});
}

static Env *arguments(Context *c, Value *fn, Binding *args)
{
    Env *env = jn_scope(c, fn->env);
    Item *param = fn->function->items;
    for (Binding *b = args; b; b = b->next) {
        Str name = b->name;
        if (!name.data) {
            if (!param) {
                size_t n = 0;
                for (Item *p = fn->function->items; p; p = p->next)
                    n++;
                jn_fail(c, "too many args, function has %zu parameter(s)", n);
            }
            name = param->name;
            param = param->next;
        } else {
            /* The Go fork calls these math arguments x. The reference C ABI
               and std.jsonnet call them n. Both names bind the same slot. */
            if (fn->builtin && same(name, str("x")) &&
                (same(str(fn->builtin), str("exp")) || same(str(fn->builtin), str("log")) ||
                 same(str(fn->builtin), str("exponent")) ||
                 same(str(fn->builtin), str("mantissa"))))
                name = str("n");
            if (fn->builtin && !strcmp(fn->builtin, "md5") && same(name, str("s")))
                name = str("str");
            Item *i = fn->function->items;
            while (i && !same(i->name, name))
                i = i->next;
            if (!i)
                jn_fail(c, "function has no parameter %.*s", (int)name.size, name.data);
        }
        for (Binding *prev = env->vars; prev; prev = prev->next)
            if (same(prev->name, name))
                jn_fail(c, "binding parameter a second time: %.*s", (int)name.size, name.data);
        jn_bind(c, env, name, b->thunk);
    }
    for (Item *i = fn->function->items; i; i = i->next) {
        Binding *b = env->vars;
        while (b && !same(b->name, i->name))
            b = b->next;
        if (!b) {
            if (!i->body)
                jn_fail(c, "function parameter %.*s not bound in call.", (int)i->name.size,
                        i->name.data);
            jn_bind(c, env, i->name, jn_lazy(c, i->body, env));
        }
    }
    return env;
}
static Value *eval_inner(Context *, Expr *, Env *, Frame *, bool);
Value *jn_invoke(Context *c, Value *fn, Binding *args, bool strict)
{
    jn_require_type(c, fn, V_FUNC);
    jn_enter(c);
    Env *env = arguments(c, fn, args);
    Value *v;
    if (fn->builtin || fn->native) {
        for (Binding *b = env->vars; b; b = b->next)
            b->thunk->name = (Str){0};
        v = fn->native ? jn_native_apply(c, fn->native, env) : jn_builtin_apply(c, fn, env);
    } else {
        Frame frame;
        Str name = c->loc.file && !strcmp(c->loc.file, "Top-level function") ? str("top_level")
                                                                             : value_name(c, fn);
        jn_push_frame(c, &frame, "function", name);
        if (strict)
            for (Item *i = fn->function->items; i; i = i->next)
                jn_force(c, find_var(env, i->name));
        v = eval_inner(c, fn->function->a, env, &frame, strict);
        jn_pop_frame(c, &frame);
    }
    jn_leave(c);
    return v;
}
Value *jn_std_call(Context *c, const char *name, Value **vals, size_t n)
{
    Value *std = jn_init_std(c);
    Value *fn = jn_lookup(c, std, std->n, str(name));
    Binding *args = jn_reserve(&c->mem, n, sizeof *args);
    for (size_t i = 0; i < n; i++) {
        args[i].thunk = jn_ready(c, vals[i]);
        if (i + 1 < n)
            args[i].next = &args[i + 1];
    }
    return jn_invoke(c, fn, n ? args : NULL, false);
}
Value *jn_eval(Context *c, Expr *e, Env *env)
{
    return eval_inner(c, e, env, NULL, false);
}
static Value *eval_inner(Context *c, Expr *e, Env *env, Frame *owner, bool trim)
{
    Loc saved = c->loc;
    Env *outer = c->current_env;
    jn_enter(c);
    Value *v = NULL;
    for (;;) {
        c->loc = e->loc;
        c->current_env = env;
        switch (e->kind) {
        case E_PAREN:
            e = e->a;
            continue;
        case E_NULL:
            v = jn_value(c, V_NULL);
            break;
        case E_BOOL:
            v = jn_boolean(c, e->num != 0);
            break;
        case E_NUM:
            v = jn_number(c, e->num);
            break;
        case E_STR:
            v = jn_string_value(c, e->text);
            break;
        case E_VAR: {
            if (same(e->text, str("self")))
                v = env->self;
            else if (same(e->text, str("$")))
                v = env->root;
            else {
                Thunk *t = find_var(env, e->text);
                if (t)
                    v = jn_force(c, t);
            }
            if (!v)
                jn_fail(c, "Unknown variable: %.*s", (int)e->text.size, e->text.data);
            break;
        }
        case E_FUNC:
            v = jn_value(c, V_FUNC);
            v->function = e;
            v->env = env;
            break;
        case E_LOCAL:
            env = jn_scope(c, env);
            locals(c, env, e->items);
            e = e->a;
            continue;
        case E_IF:
            e = truth(c, jn_eval(c, e->a, env)) ? e->b : e->c;
            continue;
        case E_ASSERT:
            if (!truth(c, jn_eval(c, e->a, env))) {
                if (!e->b)
                    jn_fail(c, e->c ? "Assertion failed." : "Object assertion failed.");
                Value *msg = jn_eval(c, e->b, env);
                Str s = msg->type == V_STR ? msg->text : jn_render(c, msg, false);
                jn_fail(c, "%.*s", (int)s.size, s.data);
            }
            if (e->c) {
                e = e->c;
                continue;
            }
            v = jn_value(c, V_NULL);
            break;
        case E_ERROR: {
            Value *msg = jn_eval(c, e->a, env);
            Str s = msg->type == V_STR ? msg->text : jn_render(c, msg, false);
            jn_fail(c, "%.*s", (int)s.size, s.data);
        }
        case E_STD: {
            Layer *l = NEW(&c->mem, Layer);
            Item *field = NEW(&c->mem, Item);
            field->visibility = 2;
            jn_add_entry(c, l, (Entry){str("thisFile"), field, NULL, jn_string_value(c, e->text)});
            v = jn_combine(c, jn_init_std(c), jn_object(c, l));
            break;
        }
        case E_IMPORT:
            v = jn_load_import(c, e->loc.file, e->a->text, e->text);
            break;
        case E_ARRAY:
        case E_OBJECT:
            if (e->kind == E_ARRAY)
                v = jn_array(c, 0);
            else {
                Layer *l = NEW(&c->mem, Layer);
                l->items = e->items;
                l->env = env;
                v = jn_object(c, l);
            }
            expand(c, e, e->clauses, env, v);
            break;
        case E_CALL: {
            Value *fn = jn_eval(c, e->a, env);
            Binding *head = NULL, **tail = &head;
            for (Item *i = e->items; i; i = i->next) {
                Binding *b = NEW(&c->mem, Binding);
                b->name = i->name;
                b->thunk = jn_lazy(c, i->body, env);
                *tail = b;
                tail = &b->next;
            }
            if (trim && owner && fn->type == V_FUNC && !fn->builtin && !fn->native) {
                env = arguments(c, fn, head);
                c->current_env = outer;
                owner->name = value_name(c, fn);
                owner->loc = e->loc;
                trim = e->strict;
                if (trim)
                    for (Item *i = fn->function->items; i; i = i->next)
                        jn_force(c, find_var(env, i->name));
                e = fn->function->a;
                continue;
            }
            v = jn_invoke(c, fn, head, e->strict);
            break;
        }
        case E_INDEX:
            v = index_value(c, e, env);
            break;
        case E_SLICE: {
            Value *args[4];
            Expr *parts[] = {e->a, e->b, e->c, e->d};
            for (int i = 0; i < 4; i++)
                args[i] = parts[i] ? jn_eval(c, parts[i], env) : jn_value(c, V_NULL);
            v = jn_std_call(c, "slice", args, 4);
            break;
        }
        case E_BINARY:
            v = binary(c, e, env);
            break;
        case E_UNARY: {
            Value *a = jn_eval(c, e->a, env);
            if (e->text.data[0] == '!')
                v = jn_boolean(c, !truth(c, a));
            else if (e->text.data[0] == '~')
                v = jn_number(c, (double)~jn_integer(c, a));
            else {
                jn_require_type(c, a, V_NUM);
                v = jn_number(c, e->text.data[0] == '-' ? -a->num : a->num);
            }
            break;
        }
        }
        jn_leave(c);
        c->loc = saved;
        c->current_env = outer;
        return v;
    }
}
