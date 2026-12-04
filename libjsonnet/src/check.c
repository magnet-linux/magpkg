#include "internal.h"

typedef struct Name {
    Str text;
    struct Name *next;
} Name;
static Name *declare(Context *c, Name *outer, Str text)
{
    Name *n = NEW(&c->mem, Name);
    n->text = text;
    n->next = outer;
    return n;
}
static void check(Context *c, Expr *e, Name *names, bool object_scope, bool allow_super)
{
    jn_enter(c);
    while (e) {
        bool super_ok = allow_super;
        allow_super = false;
        if (e->kind == E_VAR) {
            if (same(e->text, str("self")) || same(e->text, str("super")) ||
                same(e->text, str("$"))) {
                if (!object_scope)
                    jn_syntax(c, e->loc, "Can't use %.*s outside of an object.", (int)e->text.size,
                              e->text.data);
                if (same(e->text, str("super")) && !super_ok)
                    jn_syntax(c, e->loc, "expected an index after super");
            } else {
                Name *n = names;
                while (n && !same(n->text, e->text))
                    n = n->next;
                if (!n)
                    jn_syntax(c, e->loc, "Unknown variable: %.*s", (int)e->text.size, e->text.data);
            }
            break;
        }
        for (Clause *cl = e->clauses; cl; cl = cl->next) {
            check(c, cl->value, names, object_scope, false);
            if (cl->name.data)
                names = declare(c, names, cl->name);
        }
        Name *outer = names;
        for (Item *i = e->items; i; i = i->next)
            if (i->kind == ITEM_LOCAL || e->kind == E_FUNC)
                names = declare(c, names, i->name);
        if (e->kind == E_CALL)
            check(c, e->a, names, object_scope, false);
        for (Item *i = e->items; i; i = i->next) {
            if (e->kind == E_FUNC)
                for (Item *j = e->items; j != i; j = j->next)
                    if (same(j->name, i->name))
                        jn_syntax(c, e->loc, "Duplicate function parameter: %.*s",
                                  (int)i->name.size, i->name.data);
            if (i->key)
                check(c, i->key, outer, object_scope, false);
            if (i->body)
                check(c, i->body, names, object_scope || e->kind == E_OBJECT, false);
        }
        if (e->b)
            check(c, e->b, names, object_scope, e->kind == E_BINARY && same(e->text, str("in")));
        if (e->c)
            check(c, e->c, names, object_scope, false);
        if (e->d)
            check(c, e->d, names, object_scope, false);
        allow_super = e->kind == E_INDEX;
        e = e->kind == E_CALL ? NULL : e->a;
    }
    jn_leave(c);
}
void jn_check_expr(Context *c, Expr *e)
{
    check(c, e, declare(c, NULL, str("std")), false, false);
}
