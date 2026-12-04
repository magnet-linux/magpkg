#include "internal.h"
#include <math.h>
#include <stdio.h>

static const char library[] = {
#include "std.inc"
    0};
typedef struct {
    const char *name, *params;
} Builtin;
static const Builtin builtins[] = {{"makeArray", "sz func"},
                                   {"pow", "x n"},
                                   {"floor", "x"},
                                   {"ceil", "x"},
                                   {"sqrt", "x"},
                                   {"sin", "x"},
                                   {"cos", "x"},
                                   {"tan", "x"},
                                   {"asin", "x"},
                                   {"acos", "x"},
                                   {"atan", "x"},
                                   {"type", "x"},
                                   {"filter", "func arr"},
                                   {"objectHasEx", "obj f inc_hidden"},
                                   {"length", "x"},
                                   {"objectFieldsEx", "obj inc_hidden"},
                                   {"codepoint", "str"},
                                   {"char", "n"},
                                   {"log", "n"},
                                   {"exp", "n"},
                                   {"mantissa", "n"},
                                   {"exponent", "n"},
                                   {"modulo", "a b"},
                                   {"extVar", "x"},
                                   {"stripChars", "str chars"},
                                   {"lstripChars", "str chars"},
                                   {"rstripChars", "str chars"},
                                   {"sha1", "s"},
                                   {"sha256", "s"},
                                   {"sha512", "s"},
                                   {"sha3", "s"},
                                   {"primitiveEquals", "a b"},
                                   {"native", "name"},
                                   {"md5", "str"},
                                   {"trace", "str rest"},
                                   {"splitLimit", "str c maxsplits"},
                                   {"substr", "str from len"},
                                   {"range", "from to"},
                                   {"strReplace", "str from to"},
                                   {"asciiLower", "str"},
                                   {"asciiUpper", "str"},
                                   {"join", "sep arr"},
                                   {"parseJson", "str"},
                                   {"parseYaml", "str"},
                                   {"encodeUTF8", "str"},
                                   {"decodeUTF8", "arr"},
                                   {"atan2", "y x"},
                                   {"hypot", "a b"},
                                   {"objectRemoveKey", "obj key"}};
static Value *new_fn(Context *c, const char *builtin, Native *native)
{
    Value *fn = jn_value(c, V_FUNC);
    fn->function = NEW(&c->mem, Expr);
    fn->function->kind = E_FUNC;
    fn->builtin = builtin;
    fn->native = native;
    return fn;
}
Value *jn_init_std(Context *c)
{
    if (c->stdlib)
        return c->stdlib;
    Expr *e = jn_parse(c, "std.jsonnet", (Str){library, sizeof library - 1});
    Value *base = jn_eval(c, e, jn_scope(c, NULL));
    base->layers[0]->cache_fields = true;
    Layer *l = NEW(&c->mem, Layer);
    Item *hidden = NEW(&c->mem, Item);
    hidden->visibility = 2;
    for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++) {
        Value *fn = new_fn(c, builtins[i].name, NULL);
        Item **tail = &fn->function->items;
        for (const char *p = builtins[i].params; *p;) {
            size_t n = strcspn(p, " ");
            Item *param = NEW(&c->mem, Item);
            param->name = (Str){p, n};
            *tail = param;
            tail = &param->next;
            p += n;
            if (*p)
                ++p;
        }
        jn_add_entry(c, l, (Entry){str(builtins[i].name), hidden, NULL, fn});
    }
    return c->stdlib = jn_combine(c, base, jn_object(c, l));
}

static size_t count_chars(Context *c, Str s)
{
    size_t n = 0;
    for (size_t p = 0; p < s.size; n++)
        if (jn_utf8_read(s, &p) < 0)
            jn_fail(c, "invalid UTF-8");
    return n;
}
static Value *join(Context *c, Value *sep, Value *arr)
{
    if (sep->type != V_STR && sep->type != V_ARRAY)
        jn_fail(c, "join requires string or array separator");
    jn_require_type(c, arr, V_ARRAY);
    Buffer buf = {0};
    Value *out = jn_array(c, 0);
    bool first = true;
    for (size_t j = 0; j < arr->n; j++) {
        Value *v = jn_force(c, arr->elements[j]);
        if (v->type == V_NULL)
            continue;
        if (v->type != sep->type)
            jn_fail(c, "expected %s but arr[%zu] was %s", jn_type_name(sep->type), j,
                    jn_type_name(v->type));
        Value *parts[] = {sep, v};
        for (size_t k = first ? 1 : 0; k < 2; k++) {
            Value *part = parts[k];
            if (sep->type == V_STR)
                jn_append(&c->mem, &buf, part->text.data, part->text.size);
            else
                for (size_t m = 0; m < part->n; m++)
                    jn_push_element(c, out, part->elements[m]);
        }
        first = false;
    }
    return sep->type == V_ARRAY ? out
                                : jn_string_value(c, (Str){buf.data ? buf.data : "", buf.len});
}
static Value *replace_split(Context *c, Str s, Str needle, Str replacement, int64_t max, bool split)
{
    if (!needle.size)
        jn_fail(c, "'from' string must not be zero length.");
    Buffer buf = {0};
    Value *out = jn_array(c, 0);
    size_t start = 0;
    for (size_t p = 0; p < s.size && needle.size <= s.size - p;) {
        if (memcmp(s.data + p, needle.data, needle.size)) {
            ++p;
            continue;
        }
        if (split) {
            if (max >= 0 && out->n >= (uint64_t)max)
                break;
            jn_push_element(c, out,
                            jn_ready(c, jn_string_value(c, (Str){s.data + start, p - start})));
        } else {
            jn_append(&c->mem, &buf, s.data + start, p - start);
            jn_append(&c->mem, &buf, replacement.data, replacement.size);
        }
        start = p += needle.size;
    }
    if (split) {
        jn_push_element(c, out,
                        jn_ready(c, jn_string_value(c, (Str){s.data + start, s.size - start})));
        return out;
    }
    jn_append(&c->mem, &buf, s.data + start, s.size - start);
    return jn_string_value(c, (Str){buf.data, buf.len});
}
static Value *native_fn(Context *c, Str name)
{
    for (Native *n = c->vm->natives; n; n = n->next)
        if (same(str(n->name), name)) {
            Value *fn = new_fn(c, NULL, n);
            Item **tail = &fn->function->items;
            for (size_t i = 0; i < n->n; i++) {
                Item *p = NEW(&c->mem, Item);
                p->name = str(n->params[i]);
                *tail = p;
                tail = &p->next;
            }
            return fn;
        }
    return jn_value(c, V_NULL);
}
static Str string_arg(Context *c, Value *v)
{
    jn_require_type(c, v, V_STR);
    return v->text;
}
static bool contains_char(Str chars, int code)
{
    for (size_t i = 0; i < chars.size;)
        if (jn_utf8_read(chars, &i) == code)
            return true;
    return false;
}
static Value *strip_chars(Context *c, Str source, Str chars, bool left, bool right)
{
    size_t start = 0, end = source.size;
    if (left) {
        while (start < end) {
            size_t next = start;
            if (!contains_char(chars, jn_utf8_read(source, &next)))
                break;
            start = next;
        }
    }
    if (right) {
        while (end > start) {
            size_t begin = end - 1;
            while (begin > start && ((unsigned char)source.data[begin] & 0xc0) == 0x80)
                --begin;
            size_t pos = begin;
            if (!contains_char(chars, jn_utf8_read(source, &pos)))
                break;
            end = begin;
        }
    }
    return jn_string_value(c, (Str){source.data + start, end - start});
}
Value *jn_builtin_apply(Context *c, Value *fn, Env *env)
{
    Value *args[3] = {0};
    const char *name = fn->builtin;
    size_t count = 0;
    Loc loc = c->loc;
    for (Item *i = fn->function->items; i; i = i->next) {
        Binding *b = env->vars;
        while (b && !same(b->name, i->name))
            b = b->next;
        args[count++] = jn_force(c, b->thunk);
    }
    c->loc = loc;
    Value *a = args[0], *b = args[1], *d = args[2];
#define IS(s) (strcmp(name, (s)) == 0)
    if (IS("type"))
        return jn_string_value(c, str(jn_type_name(a->type)));
    if (IS("length")) {
        size_t n = 0;
        switch (a->type) {
        case V_ARRAY:
            n = a->n;
            break;
        case V_STR:
            n = count_chars(c, a->text);
            break;
        case V_OBJECT:
            jn_keys(c, a, false, &n);
            break;
        case V_FUNC:
            for (Item *i = a->function->items; i; i = i->next)
                n++;
            break;
        default:
            jn_fail(c, "length operates on strings, objects, functions and arrays");
        }
        return jn_number(c, (double)n);
    }
    if (IS("objectHasEx")) {
        jn_require_type(c, a, V_OBJECT);
        jn_require_type(c, b, V_STR);
        jn_require_type(c, d, V_BOOL);
        return jn_boolean(c, jn_has_field(a, a->n, b->text, d->num != 0));
    }
    if (IS("objectFieldsEx")) {
        jn_require_type(c, b, V_BOOL);
        size_t n;
        Str *names = jn_keys(c, a, b->num != 0, &n);
        Value *out = jn_array(c, n);
        for (size_t i = 0; i < n; i++)
            out->elements[i] = jn_ready(c, jn_string_value(c, names[i]));
        return out;
    }
    if (IS("objectRemoveKey")) {
        jn_require_type(c, a, V_OBJECT);
        jn_require_type(c, b, V_STR);
        Layer *l = NEW(&c->mem, Layer);
        l->omit = b->text;
        l->skip_layers = a->n;
        return jn_combine(c, a, jn_object(c, l));
    }
    if (IS("makeArray") || IS("range")) {
        int64_t x = jn_integer(c, a), n = x, start = 0;
        bool map = IS("makeArray");
        if (map) {
            jn_require_type(c, b, V_FUNC);
            if (n < 0)
                jn_fail(c, "makeArray requires size >= 0, got %lld", (long long)n);
            if (!b->function->items || b->function->items->next)
                jn_fail(c, "makeArray function must take 1 param");
        } else {
            start = x;
            n = jn_integer(c, b) - x + 1;
            if (n < 0)
                n = 0;
        }
        if ((uint64_t)n > SIZE_MAX / sizeof(Thunk *))
            jn_fail(c, "array too large");
        Value *out = jn_array(c, (size_t)n);
        for (size_t i = 0; i < out->n; i++) {
            Thunk *idx = jn_ready(c, jn_number(c, (double)start + (double)i));
            if (map) {
                Thunk *t = jn_lazy(c, NULL, NULL);
                t->name = str("array_element");
                t->map_func = b;
                t->arg = idx;
                out->elements[i] = t;
            } else
                out->elements[i] = idx;
        }
        return out;
    }
    if (IS("filter")) {
        jn_require_type(c, a, V_FUNC);
        jn_require_type(c, b, V_ARRAY);
        Value *out = jn_array(c, 0);
        for (size_t i = 0; i < b->n; i++) {
            Binding arg = {.thunk = b->elements[i]};
            Value *v = jn_invoke(c, a, &arg, false);
            jn_require_type(c, v, V_BOOL);
            if (v->num)
                jn_push_element(c, out, b->elements[i]);
        }
        return out;
    }
    if (IS("primitiveEquals")) {
        if (a->type != b->type)
            return jn_boolean(c, false);
        if (a->type == V_STR)
            return jn_boolean(c, same(a->text, b->text));
        if (a->type <= V_NUM)
            return jn_boolean(c, a->num == b->num);
        if (a->type == V_FUNC)
            jn_fail(c, "cannot test equality of functions");
        jn_fail(c, "primitiveEquals operates on primitive values");
    }
    if (IS("extVar"))
        return jn_external(c, string_arg(c, a));
    if (IS("native"))
        return native_fn(c, string_arg(c, a));
    if (IS("trace")) {
        if (a->type != V_STR)
            jn_fail(c, "Builtin function trace expected string as first parameter but got %s",
                    jn_type_name(a->type));
        Str msg = string_arg(c, a);
        fprintf(stderr, "TRACE: %s:%zu %.*s\n", loc.file, loc.line, (int)msg.size, msg.data);
        return b;
    }
    if (IS("stripChars") || IS("lstripChars") || IS("rstripChars"))
        return strip_chars(c, string_arg(c, a), string_arg(c, b), !IS("rstripChars"),
                           !IS("lstripChars"));
    if (IS("join"))
        return join(c, a, b);
    if (IS("splitLimit"))
        return replace_split(c, string_arg(c, a), string_arg(c, b), str(""), jn_integer(c, d),
                             true);
    if (IS("strReplace"))
        return replace_split(c, string_arg(c, a), string_arg(c, b), string_arg(c, d), 0, false);
    if (IS("parseJson"))
        return jn_parse_json_data(c, string_arg(c, a));
    if (IS("parseYaml"))
        return jn_parse_yaml_data(c, string_arg(c, a));
    if (IS("md5") || IS("sha1") || IS("sha256") || IS("sha512") || IS("sha3"))
        return jn_digest(c, name, string_arg(c, a));
    if (IS("codepoint")) {
        if (a->type != V_STR)
            jn_fail(c, "Builtin function codepoint expected (string) but got (%s)",
                    jn_type_name(a->type));
        Str s = string_arg(c, a);
        size_t pos = 0;
        int u = jn_utf8_read(s, &pos);
        if (u < 0 || pos != s.size)
            jn_fail(c, "codepoint takes a string of length 1");
        return jn_number(c, u);
    }
    if (IS("char")) {
        int64_t u = jn_integer(c, a);
        if (u < 0 || u > 0x10ffff || (u >= 0xd800 && u <= 0xdfff))
            jn_fail(c, "invalid unicode codepoint");
        Buffer buf = {0};
        jn_utf8_append(&c->mem, &buf, (unsigned)u);
        return jn_string_value(c, (Str){buf.data, buf.len});
    }
    if (IS("encodeUTF8")) {
        Str s = string_arg(c, a);
        Value *out = jn_array(c, s.size);
        for (size_t i = 0; i < out->n; i++)
            out->elements[i] = jn_ready(c, jn_number(c, (unsigned char)s.data[i]));
        return out;
    }
    if (IS("decodeUTF8")) {
        jn_require_type(c, a, V_ARRAY);
        char *bytes = jn_reserve(&c->mem, a->n + 1, 1);
        for (size_t i = 0; i < a->n; i++) {
            Value *v = jn_force(c, a->elements[i]);
            if (v->type != V_NUM)
                jn_fail(c, "Element %zu of the provided array was not a number", i);
            int64_t octet = jn_integer(c, v);
            if (octet < 0 || octet > 255 || octet != v->num)
                jn_fail(c, "Element %zu of the provided array was not an integer in range [0,255]",
                        i);
            bytes[i] = (char)octet;
        }
        return jn_string_value(c, (Str){bytes, a->n});
    }
    if (IS("substr")) {
        Str s = string_arg(c, a);
        int64_t start = jn_integer(c, b), n = jn_integer(c, d);
        if (start < 0 || n < 0)
            jn_fail(c, "substr requires nonnegative indices");
        size_t p = 0;
        while (start-- > 0 && p < s.size)
            jn_utf8_read(s, &p);
        size_t begin = p;
        while (n-- > 0 && p < s.size)
            jn_utf8_read(s, &p);
        return jn_string_value(c, (Str){s.data + begin, p - begin});
    }
    if (IS("asciiLower") || IS("asciiUpper")) {
        Str s = string_arg(c, a);
        char *buf = jn_reserve(&c->mem, s.size + 1, 1);
        bool up = IS("asciiUpper");
        for (size_t i = 0; i < s.size; i++) {
            char ch = s.data[i];
            if (up && ch >= 'a' && ch <= 'z')
                ch -= 32;
            if (!up && ch >= 'A' && ch <= 'Z')
                ch += 32;
            buf[i] = ch;
        }
        return jn_string_value(c, (Str){buf, s.size});
    }
    jn_require_type(c, a, V_NUM);
    if (b)
        jn_require_type(c, b, V_NUM);
    double x = a->num, y = b ? b->num : 0;
    if (IS("pow"))
        return jn_number(c, pow(x, y));
    if (IS("floor"))
        return jn_number(c, floor(x));
    if (IS("ceil"))
        return jn_number(c, ceil(x));
    if (IS("sqrt"))
        return jn_number(c, sqrt(x));
    if (IS("cos"))
        return jn_number(c, cos(x));
    if (IS("sin"))
        return jn_number(c, sin(x));
    if (IS("tan"))
        return jn_number(c, tan(x));
    if (IS("acos"))
        return jn_number(c, acos(x));
    if (IS("asin"))
        return jn_number(c, asin(x));
    if (IS("atan"))
        return jn_number(c, atan(x));
    if (IS("atan2"))
        return jn_number(c, atan2(x, y));
    if (IS("hypot"))
        return jn_number(c, hypot(x, y));
    if (IS("log"))
        return jn_number(c, log(x));
    if (IS("exp"))
        return jn_number(c, exp(x));
    if (IS("modulo")) {
        if (y == 0)
            jn_fail(c, "division by zero.");
        return jn_number(c, fmod(x, y));
    }
    int exponent;
    double mantissa = frexp(x, &exponent);
    return jn_number(c, IS("exponent") ? exponent : mantissa);
#undef IS
}
