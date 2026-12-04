#include "internal.h"
struct JsonnetJsonValue {
    Type type;
    char *string, *key;
    double num;
    struct JsonnetJsonValue *child, *last, *next;
};
typedef struct JsonnetJsonValue Json;
typedef struct JsonnetVm VM;
static Json *make(Type t)
{
    Json *j = calloc(1, sizeof *j);
    if (!j)
        abort();
    j->type = t;
    return j;
}
static char *dup_string(const char *s)
{
    char *p = jsonnet_realloc(NULL, NULL, strlen(s) + 1);
    return strcpy(p, s);
}
const char *jsonnet_json_extract_string(VM *vm, const Json *j)
{
    (void)vm;
    return j->type == V_STR ? j->string : NULL;
}
int jsonnet_json_extract_number(VM *vm, const Json *j, double *out)
{
    (void)vm;
    if (j->type != V_NUM)
        return 0;
    *out = j->num;
    return 1;
}
int jsonnet_json_extract_bool(VM *vm, const Json *j)
{
    (void)vm;
    return j->type == V_BOOL ? j->num != 0 : 2;
}
int jsonnet_json_extract_null(VM *vm, const Json *j)
{
    (void)vm;
    return j->type == V_NULL;
}
Json *jsonnet_json_make_null(VM *vm)
{
    (void)vm;
    return make(V_NULL);
}
Json *jsonnet_json_make_bool(VM *vm, int v)
{
    (void)vm;
    Json *j = make(V_BOOL);
    j->num = v != 0;
    return j;
}
Json *jsonnet_json_make_number(VM *vm, double v)
{
    (void)vm;
    Json *j = make(V_NUM);
    j->num = v;
    return j;
}
Json *jsonnet_json_make_string(VM *vm, const char *s)
{
    (void)vm;
    Json *j = make(V_STR);
    j->string = dup_string(s);
    return j;
}
Json *jsonnet_json_make_array(VM *vm)
{
    (void)vm;
    return make(V_ARRAY);
}
Json *jsonnet_json_make_object(VM *vm)
{
    (void)vm;
    return make(V_OBJECT);
}
void jsonnet_json_array_append(VM *vm, Json *arr, Json *v)
{
    (void)vm;
    if (arr->last)
        arr->last->next = v;
    else
        arr->child = v;
    arr->last = v;
}
void jsonnet_json_destroy(VM *vm, Json *v)
{
    if (!v)
        return;
    for (Json *j = v->child; j;) {
        Json *next = j->next;
        jsonnet_json_destroy(vm, j);
        j = next;
    }
    free(v->string);
    free(v->key);
    free(v);
}
void jsonnet_json_object_append(VM *vm, Json *obj, const char *key, Json *v)
{
    v->key = dup_string(key);
    for (Json **slot = &obj->child; *slot; slot = &(*slot)->next)
        if (!strcmp((*slot)->key, key)) {
            Json *old = *slot;
            v->next = old->next;
            *slot = v;
            if (obj->last == old)
                obj->last = v;
            jsonnet_json_destroy(vm, old);
            return;
        }
    jsonnet_json_array_append(vm, obj, v);
}
static void free_json(void *v)
{
    jsonnet_json_destroy(NULL, v);
}
static Value *unpack(Context *c, Json *j)
{
    jn_enter(c);
    Value *out;
    switch (j->type) {
    case V_NULL:
        out = jn_value(c, V_NULL);
        break;
    case V_BOOL:
        out = jn_boolean(c, j->num != 0);
        break;
    case V_NUM:
        out = jn_number(c, j->num);
        break;
    case V_STR:
        out = jn_string_value(c, jn_copy_str(&c->mem, j->string, strlen(j->string)));
        break;
    case V_ARRAY:
        out = jn_array(c, 0);
        for (Json *p = j->child; p; p = p->next)
            jn_push_element(c, out, jn_ready(c, unpack(c, p)));
        break;
    case V_OBJECT: {
        Layer *l = NEW(&c->mem, Layer);
        out = jn_object(c, l);
        for (Json *p = j->child; p; p = p->next)
            jn_add_entry(c, l,
                         (Entry){.key = jn_copy_str(&c->mem, p->key, strlen(p->key)),
                                 .constant = unpack(c, p)});
        break;
    }
    default:
        jn_fail(c, "invalid native result");
    }
    jn_leave(c);
    return out;
}
Value *jn_native_apply(Context *c, Native *fn, Env *env)
{
    const Json **argv = jn_reserve(&c->mem, fn->n + 1, sizeof *argv);
    for (size_t i = 0; i < fn->n; i++) {
        Binding *b = env->vars;
        while (!same(b->name, str(fn->params[i])))
            b = b->next;
        Value *v = jn_force(c, b->thunk);
        Cleanup *cl = jn_on_exit_eval(c, free_json, NULL);
        Json *j;
        switch (v->type) {
        case V_NULL:
            j = jsonnet_json_make_null(c->vm);
            break;
        case V_BOOL:
            j = jsonnet_json_make_bool(c->vm, v->num != 0);
            break;
        case V_NUM:
            j = jsonnet_json_make_number(c->vm, v->num);
            break;
        case V_STR:
            j = jsonnet_json_make_string(c->vm,
                                         jn_copy_str(&c->mem, v->text.data, v->text.size).data);
            break;
        default:
            jn_fail(c, "native extensions only accept primitive arguments");
        }
        cl->arg = j;
        argv[i] = j;
    }
    int success = 0;
    Cleanup *cl = jn_on_exit_eval(c, free_json, NULL);
    Json *result = fn->cb(fn->ctx, argv, &success);
    cl->arg = result;
    if (!result)
        jn_fail(c, "native callback returned NULL");
    if (!success)
        jn_fail(c, "%s", result->type == V_STR ? result->string : "native callback failed");
    Value *v = unpack(c, result);
    jn_finish_cleanup(cl);
    return v;
}
