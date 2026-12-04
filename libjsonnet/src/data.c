#include "internal.h"
#include "yyjson.h"
#include "yaml.h"
#include <math.h>
#include <stdio.h>

static Value *from_json(Context *c, yyjson_val *val)
{
    jn_enter(c);
    Value *v;
    switch (yyjson_get_type(val)) {
    case YYJSON_TYPE_NULL:
        v = jn_value(c, V_NULL);
        break;
    case YYJSON_TYPE_BOOL:
        v = jn_boolean(c, yyjson_get_bool(val));
        break;
    case YYJSON_TYPE_NUM:
        v = jn_number(c, yyjson_get_num(val));
        break;
    case YYJSON_TYPE_STR:
        v = jn_string_value(c, jn_copy_str(&c->mem, yyjson_get_str(val), yyjson_get_len(val)));
        break;
    case YYJSON_TYPE_ARR: {
        size_t i, n;
        yyjson_val *child;
        v = jn_array(c, yyjson_arr_size(val));
        yyjson_arr_foreach(val, i, n, child) v->elements[i] = jn_ready(c, from_json(c, child));
        break;
    }
    case YYJSON_TYPE_OBJ: {
        size_t i, n;
        yyjson_val *key, *child;
        Layer *l = NEW(&c->mem, Layer);
        v = jn_object(c, l);
        yyjson_obj_foreach(val, i, n, key, child)
        {
            Str k = jn_copy_str(&c->mem, yyjson_get_str(key), yyjson_get_len(key));
            Value *item = from_json(c, child);
            size_t j = 0;
            while (j < l->n && !same(k, l->fields[j].key))
                ++j;
            if (j < l->n)
                l->fields[j].constant = item;
            else
                jn_add_entry(c, l, (Entry){.key = k, .constant = item});
        }
        break;
    }
    default:
        jn_fail(c, "invalid JSON");
    }
    jn_leave(c);
    return v;
}
static void release_json(void *p)
{
    yyjson_doc_free(p);
}
Value *jn_parse_json_data(Context *c, Str s)
{
    yyjson_read_err err;
    Cleanup *cl = jn_on_exit_eval(c, release_json, NULL);
    yyjson_doc *doc = yyjson_read_opts((char *)s.data, s.size, 0, NULL, &err);
    if (!doc) {
        /* Match the reference diagnostic for a bad literal or trailing
           non-JSON token. yyjson reports zero-based byte offsets. */
        size_t pos = err.pos, line = 1, start = 0;
        for (size_t i = 0; i < pos && i < s.size; i++)
            if (s.data[i] == '\n') {
                ++line;
                start = i + 1;
            }
        bool trailing = err.code == YYJSON_READ_ERROR_UNEXPECTED_CONTENT;
        if (pos < s.size && (trailing || err.code == YYJSON_READ_ERROR_UNEXPECTED_CHARACTER)) {
            size_t first = pos;
            if (trailing)
                while (first > start && s.data[first - 1] > ' ')
                    --first;
            jn_fail(c,
                    "[json.exception.parse_error.101] parse error at line %zu, column %zu: "
                    "syntax error while parsing value - invalid literal; last read: '%.*s'%s",
                    line, pos - start + 1, (int)(pos - first + 1), s.data + first,
                    trailing ? "; expected end of input" : "");
        }
        jn_fail(c, "JSON parse error at line %zu, column %zu: %s", line, pos - start + 1, err.msg);
    }
    cl->arg = doc;
    Value *v = from_json(c, yyjson_doc_get_root(doc));
    jn_finish_cleanup(cl);
    return v;
}
static Value *yaml_value(Context *c, yaml_document_t *doc, int id, Value **memo, bool *active)
{
    if (active[id])
        jn_fail(c, "recursive YAML alias");
    if (memo[id])
        return memo[id];
    jn_enter(c);
    yaml_node_t *n = yaml_document_get_node(doc, id);
    active[id] = true;
    Value *v;
    if (n->type == YAML_SCALAR_NODE) {
        Str s = jn_copy_str(&c->mem, (const char *)n->data.scalar.value, n->data.scalar.length);
        v = jn_string_value(c, s);
        if (n->data.scalar.style == YAML_PLAIN_SCALAR_STYLE) {
            if (!s.size || same(s, str("null")) || same(s, str("~")))
                v = jn_value(c, V_NULL);
            else if (same(s, str("true")) || same(s, str("false")))
                v = jn_boolean(c, same(s, str("true")));
            else {
                char *end;
                double num = strtod(s.data, &end);
                if (end == s.data + s.size && isfinite(num))
                    v = jn_number(c, num);
            }
        }
    } else if (n->type == YAML_SEQUENCE_NODE) {
        v = jn_array(c, 0);
        for (yaml_node_item_t *p = n->data.sequence.items.start; p < n->data.sequence.items.top;
             p++)
            jn_push_element(c, v, jn_ready(c, yaml_value(c, doc, *p, memo, active)));
    } else {
        Layer *l = NEW(&c->mem, Layer);
        v = jn_object(c, l);
        for (yaml_node_pair_t *p = n->data.mapping.pairs.start; p < n->data.mapping.pairs.top;
             p++) {
            yaml_node_t *key = yaml_document_get_node(doc, p->key);
            if (key->type != YAML_SCALAR_NODE)
                jn_fail(c, "YAML key must be a scalar");
            Str name =
                jn_copy_str(&c->mem, (char *)key->data.scalar.value, key->data.scalar.length);
            jn_add_entry(
                c, l, (Entry){.key = name, .constant = yaml_value(c, doc, p->value, memo, active)});
        }
    }
    active[id] = false;
    memo[id] = v;
    jn_leave(c);
    return v;
}
static void release_yaml(void *p)
{
    yaml_parser_delete(p);
}
static void release_yaml_doc(void *p)
{
    yaml_document_delete(p);
}
Value *jn_parse_yaml_data(Context *c, Str s)
{
    yaml_parser_t *p = NEW(&c->mem, yaml_parser_t);
    Cleanup *cl = jn_on_exit_eval(c, release_yaml, NULL);
    if (!yaml_parser_initialize(p))
        jn_fail(c, "cannot initialize YAML parser");
    cl->arg = p;
    yaml_parser_set_input_string(p, (const unsigned char *)s.data, s.size);
    Value *docs = jn_array(c, 0);
    bool stream = false;
    for (;;) {
        yaml_document_t *doc = NEW(&c->mem, yaml_document_t);
        Cleanup *d = jn_on_exit_eval(c, release_yaml_doc, NULL);
        if (!yaml_parser_load(p, doc)) {
            size_t row = p->problem_mark.line + 1, column = p->problem_mark.column + 1;
            if (p->problem &&
                !strcmp(p->problem, "mapping values are not allowed in this context")) {
                size_t start = 0;
                for (size_t line = 1; start < s.size && line < row; start++)
                    if (s.data[start] == '\n')
                        ++line;
                size_t end = start;
                while (end < s.size && s.data[end] != '\n')
                    ++end;
                if (memchr(s.data + start, ':',
                           column > 1 && column - 1 < end - start ? column - 1 : 0)) {
                    ++column;
                    char prefix[64];
                    int base = snprintf(prefix, sizeof prefix, "%zu:%zu: ", row, column);
                    jn_fail(c,
                            "YAML error: %zu:%zu: ERROR: two colons on same line\n%s%.*s  "
                            "(size=%zu)\n%*s^  (cols %zu-%zu)\n",
                            row, column, prefix, (int)(end - start), s.data + start, end - start,
                            base + (int)column - 1, "", column, column);
                }
            }
            jn_fail(c, "YAML parse error at %zu:%zu: %s", row, column,
                    p->problem ? p->problem : "invalid document");
        }
        d->arg = doc;
        if (!yaml_document_get_root_node(doc)) {
            jn_finish_cleanup(d);
            break;
        }
        if (!doc->start_implicit)
            stream = true;
        size_t n = (size_t)(doc->nodes.top - doc->nodes.start) + 1;
        Value **memo = jn_reserve(&c->mem, n, sizeof *memo);
        bool *active = jn_reserve(&c->mem, n, sizeof *active);
        jn_push_element(c, docs, jn_ready(c, yaml_value(c, doc, 1, memo, active)));
        jn_finish_cleanup(d);
    }
    jn_finish_cleanup(cl);
    if (!docs->n)
        return jn_value(c, V_NULL);
    return docs->n == 1 && !stream ? jn_force(c, docs->elements[0]) : docs;
}
