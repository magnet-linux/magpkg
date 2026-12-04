#include "internal.h"
#include <ctype.h>
#include <math.h>

typedef enum { END, WORD, NUMBER, STRING, SYMBOL } TokenKind;
typedef struct {
    TokenKind kind;
    Str text;
    Loc loc;
    bool block;
} Token;
typedef struct {
    Context *c;
    Str source;
    size_t pos, line, col;
    const char *file;
    Token tok, last;
    unsigned depth;
} Parser;

static int peek(Parser *p, size_t ahead)
{
    return ahead < p->source.size - p->pos ? (unsigned char)p->source.data[p->pos + ahead] : -1;
}
static int take(Parser *p)
{
    int ch = peek(p, 0);
    if (ch < 0)
        return ch;
    ++p->pos;
    if (ch == '\n') {
        ++p->line;
        p->col = 1;
    } else
        ++p->col;
    return ch;
}
static bool starts(Parser *p, const char *s)
{
    size_t n = strlen(s);
    return n <= p->source.size - p->pos && !memcmp(p->source.data + p->pos, s, n);
}
static Loc location(Parser *p)
{
    return (Loc){p->file, p->line, p->col, p->line, p->col};
}
static bool alpha(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static bool digit(int c)
{
    return c >= '0' && c <= '9';
}
static void spaces(Parser *p)
{
    for (;;) {
        int ch = peek(p, 0);
        if (isspace(ch)) {
            take(p);
            continue;
        }
        if (ch == '#' || starts(p, "//")) {
            while ((ch = take(p)) >= 0 && ch != '\n') {
            }
        } else if (starts(p, "/*")) {
            Loc loc = location(p);
            take(p);
            take(p);
            while (!starts(p, "*/"))
                if (take(p) < 0)
                    jn_syntax(p->c, loc, "Multi-line comment has no terminating */.");
            take(p);
            take(p);
        } else
            break;
    }
}

/* Find the literal boundary before decoding escapes. Lexical truncation has
   priority over an invalid escape inside an unterminated literal. */
static Loc quoted_range(Parser *p, Loc loc, int quote)
{
    Parser scan = *p;
    while (peek(&scan, 0) >= 0) {
        int ch = take(&scan);
        if (ch == quote) {
            loc.end_line = scan.line;
            loc.end_col = scan.col;
            return loc;
        }
        if (ch == '\\')
            take(&scan);
    }
    jn_syntax(p->c, loc, "unterminated string");
}
static unsigned hex4(Parser *p, Loc loc, int quote)
{
    unsigned code = 0;
    for (int i = 0; i < 4; ++i) {
        int ch = take(p);
        if (ch == quote) {
            loc.end_line = p->line;
            loc.end_col = p->col;
            jn_syntax(p->c, loc, "Truncated unicode escape sequence in string literal.");
        }
        if (!isxdigit(ch))
            jn_syntax(p->c, quoted_range(p, loc, quote),
                      "Malformed unicode escape character, should be hex: '%c'", ch);
        code = code * 16 + (digit(ch) ? ch - '0' : tolower(ch) - 'a' + 10);
    }
    return code;
}

static Str quoted(Parser *p, Loc loc, bool verbatim)
{
    int quote = take(p);
    Buffer buf = {0};
    for (;;) {
        int ch = take(p);
        if (ch < 0)
            jn_syntax(p->c, loc, "unterminated string");
        if (ch == quote) {
            if (!verbatim || peek(p, 0) != quote)
                break;
            take(p);
        } else if (ch == '\\' && !verbatim) {
            ch = take(p);
            switch (ch) {
            case '"':
            case '\'':
            case '/':
            case '\\':
                break;
            case 'b':
                ch = '\b';
                break;
            case 'f':
                ch = '\f';
                break;
            case 't':
                ch = '\t';
                break;
            case 'n':
                ch = '\n';
                break;
            case 'r':
                ch = '\r';
                break;
            case 'u': {
                unsigned u = hex4(p, loc, quote);
                if (u >= 0xd800 && u <= 0xdbff) {
                    if (!starts(p, "\\u"))
                        jn_syntax(p->c, loc, "Missing low surrogate.");
                    take(p);
                    take(p);
                    unsigned low = hex4(p, loc, quote);
                    if (low < 0xdc00 || low > 0xdfff)
                        jn_syntax(p->c, loc, "Invalid low surrogate.");
                    u = 0x10000 + (u - 0xd800) * 1024 + low - 0xdc00;
                } else if (u >= 0xdc00 && u <= 0xdfff)
                    jn_syntax(p->c, loc, "Unexpected low surrogate.");
                jn_utf8_append(&p->c->mem, &buf, u);
                continue;
            }
            case -1:
                jn_syntax(p->c, loc, "unterminated string");
            default:
                jn_syntax(p->c, quoted_range(p, loc, quote),
                          "Unknown escape sequence in string literal: '%c'", ch);
            }
        }
        char byte = (char)ch;
        jn_append(&p->c->mem, &buf, &byte, 1);
    }
    return (Str){buf.data ? buf.data : "", buf.len};
}

static Str block_string(Parser *p, Loc loc)
{
    take(p);
    take(p);
    take(p);
    bool chomp = peek(p, 0) == '-';
    if (chomp)
        take(p);
    while (peek(p, 0) == ' ' || peek(p, 0) == '\t' || peek(p, 0) == '\r')
        take(p);
    if (take(p) != '\n')
        jn_syntax(p->c, loc, "text block syntax requires new line after |||.");
    Buffer buf = {0};
    Str indent = {0};
    for (;;) {
        size_t start = p->pos;
        while (peek(p, 0) == ' ' || peek(p, 0) == '\t')
            take(p);
        size_t width = p->pos - start;
        if (peek(p, 0) < 0)
            jn_syntax(p->c, loc, "text block not terminated with |||");
        if (peek(p, 0) == '\r' && peek(p, 1) == '\n')
            take(p);
        if (peek(p, 0) == '\n' && width == 0) {
            take(p);
            jn_append(&p->c->mem, &buf, "\n", 1);
            continue;
        }
        if ((!indent.size || width < indent.size) && starts(p, "|||")) {
            take(p);
            take(p);
            take(p);
            break;
        }
        if (!indent.size)
            indent = (Str){p->source.data + start, width};
        if (!indent.size)
            jn_syntax(p->c, loc, "text block not terminated with |||");
        if (width < indent.size || memcmp(p->source.data + start, indent.data, indent.size)) {
            if (!width)
                jn_syntax(p->c, loc, "text block not terminated with |||");
            jn_syntax(p->c, loc,
                      "text block indentation mismatch: expected at least %zu %s%s, found %zu %s%s",
                      indent.size, *indent.data == ' ' ? "space" : "tab",
                      indent.size == 1 ? "" : "s", width,
                      p->source.data[start] == ' ' ? "space" : "tab", width == 1 ? "" : "s");
        }
        while (peek(p, 0) >= 0 && peek(p, 0) != '\n')
            take(p);
        if (take(p) < 0)
            jn_syntax(p->c, loc, "unexpected EOF");
        size_t length = p->pos - start - indent.size - 1;
        const char *line = p->source.data + start + indent.size;
        jn_append(&p->c->mem, &buf, line, length);
        jn_append(&p->c->mem, &buf, "\n", 1);
    }
    if (chomp && buf.len)
        buf.data[--buf.len] = 0;
    return (Str){buf.data ? buf.data : "", buf.len};
}

static void digits(Parser *p)
{
    while (digit(peek(p, 0))) {
        take(p);
        if (peek(p, 0) == '_' && digit(peek(p, 1)))
            take(p);
    }
}

static void next(Parser *p)
{
    p->last = p->tok;
    spaces(p);
    Loc loc = location(p);
    Token t = {.loc = loc, .kind = SYMBOL};
    size_t start = p->pos;
    int ch = peek(p, 0);
    if (ch < 0)
        t.kind = END;
    else if (alpha(ch)) {
        t.kind = WORD;
        while (alpha(peek(p, 0)) || digit(peek(p, 0)))
            take(p);
    } else if (digit(ch)) {
        t.kind = NUMBER;
        if (ch == '0')
            take(p);
        else
            digits(p);
        if (peek(p, 0) == '.') {
            take(p);
            if (!digit(peek(p, 0)))
                jn_syntax(p->c, loc, "Number requires a digit after decimal point.");
            digits(p);
        }
        if (peek(p, 0) == 'e' || peek(p, 0) == 'E') {
            take(p);
            if (peek(p, 0) == '+' || peek(p, 0) == '-')
                take(p);
            if (!digit(peek(p, 0)))
                jn_syntax(p->c, loc, "Number requires an exponent.");
            digits(p);
        }
    } else if (ch == '\'' || ch == '"' || ch == '@') {
        bool verbatim = ch == '@';
        if (verbatim) {
            take(p);
            if (peek(p, 0) != '"' && peek(p, 0) != '\'')
                jn_syntax(p->c, loc, "Expected verbatim string.");
        }
        t.kind = STRING;
        t.text = quoted(p, loc, verbatim);
    } else if (starts(p, "|||")) {
        t.kind = STRING;
        t.block = true;
        t.text = block_string(p, loc);
    } else {
        static const char *const ops[] = {"==", "!=", "<=", ">=", "&&", "||", "<<", ">>", NULL};
        take(p);
        for (size_t i = 0; ops[i]; ++i)
            if (ch == ops[i][0] && peek(p, 0) == ops[i][1]) {
                take(p);
                break;
            }
        if (!ch || ch > 127 || !strchr("[]{}()+-*/:.,;$=!<>|&~%^", ch))
            jn_syntax(p->c, loc, "Could not lex the character '%c'", ch);
    }
    if (t.kind != STRING)
        t.text = (Str){p->source.data + start, p->pos - start};
    t.loc.end_line = p->line;
    t.loc.end_col = p->col;
    p->tok = t;
}
static bool at(Parser *p, const char *s)
{
    return (p->tok.kind == WORD || p->tok.kind == SYMBOL) && same(p->tok.text, str(s));
}
static bool eat(Parser *p, const char *s)
{
    if (!at(p, s))
        return false;
    next(p);
    return true;
}
static void need(Parser *p, const char *s)
{
    if (!eat(p, s))
        jn_syntax(p->c, p->tok.loc, "expected '%s'", s);
}
static bool reserved(Str s)
{
    static const char *const words[] = {"assert",     "else",  "error",  "false",     "for",
                                        "function",   "if",    "import", "importbin", "importstr",
                                        "in",         "local", "null",   "self",      "super",
                                        "tailstrict", "then",  "true",   NULL};
    for (size_t i = 0; words[i]; i++)
        if (same(s, str(words[i])))
            return true;
    return false;
}
static Str ident(Parser *p)
{
    Token t = p->tok;
    if (t.kind != WORD || reserved(t.text))
        jn_syntax(p->c, t.loc, "expected identifier");
    next(p);
    return t.text;
}
static Expr *node(Parser *p, ExprKind kind, Loc loc)
{
    Expr *e = NEW(&p->c->mem, Expr);
    e->kind = kind;
    e->loc = loc;
    return e;
}
static Expr *expr(Parser *, int);
static Expr *literal(Parser *p, Str s, Loc loc)
{
    Expr *e = node(p, E_STR, loc);
    e->text = s;
    return e;
}
static void unique(Parser *p, Item *head, Str name, Loc loc)
{
    for (; head; head = head->next)
        if (head->name.data && same(head->name, name))
            jn_syntax(p->c, loc, "duplicate local var: %.*s", (int)name.size, name.data);
}

static Expr *function(Parser *p, Loc loc, bool method)
{
    Expr *e = node(p, E_FUNC, loc);
    need(p, "(");
    Item **tail = &e->items;
    while (!eat(p, ")")) {
        Item *i = NEW(&p->c->mem, Item);
        i->loc = p->tok.loc;
        i->name = ident(p);
        if (eat(p, "="))
            i->body = expr(p, 0);
        *tail = i;
        tail = &i->next;
        if (!eat(p, ",")) {
            need(p, ")");
            break;
        }
    }
    if (!method)
        e->a = expr(p, 0);
    return e;
}
static Item *binding(Parser *p, Item *list)
{
    Item *i = NEW(&p->c->mem, Item);
    i->kind = ITEM_LOCAL;
    i->loc = p->tok.loc;
    i->name = ident(p);
    unique(p, list, i->name, i->loc);
    Expr *fn = at(p, "(") ? function(p, i->loc, true) : NULL;
    need(p, "=");
    i->body = expr(p, 0);
    if (fn) {
        fn->a = i->body;
        i->body = fn;
    }
    return i;
}
static Expr *assertion(Parser *p, Loc loc)
{
    Expr *e = node(p, E_ASSERT, loc);
    e->a = expr(p, 0);
    if (eat(p, ":"))
        e->b = expr(p, 0);
    return e;
}
static Clause *clauses(Parser *p)
{
    Clause *head = NULL, **tail = &head;
    while (at(p, "for") || at(p, "if")) {
        Clause *cl = NEW(&p->c->mem, Clause);
        if (eat(p, "for")) {
            cl->name = ident(p);
            need(p, "in");
        } else
            next(p);
        cl->value = expr(p, 0);
        *tail = cl;
        tail = &cl->next;
    }
    return head;
}
static Expr *container(Parser *p, bool obj, Loc loc)
{
    Expr *e = node(p, obj ? E_OBJECT : E_ARRAY, loc);
    const char *end = obj ? "}" : "]";
    Item **tail = &e->items;
    size_t fields = 0;
    while (!eat(p, end)) {
        Item *i;
        if (obj && eat(p, "local"))
            i = binding(p, e->items);
        else {
            i = NEW(&p->c->mem, Item);
            i->loc = p->tok.loc;
            if (obj && eat(p, "assert")) {
                i->kind = ITEM_ASSERT;
                i->body = assertion(p, i->loc);
                i->body->loc = i->body->b ? i->body->b->loc : i->body->a->loc;
            } else if (obj) {
                i->kind = ITEM_FIELD;
                if (eat(p, "[")) {
                    i->computed = true;
                    i->key = expr(p, 0);
                    need(p, "]");
                } else {
                    Token key = p->tok;
                    if (key.kind == STRING)
                        next(p);
                    else if (key.kind == WORD && !reserved(key.text))
                        next(p);
                    else
                        jn_syntax(p->c, key.loc, "unexpected: %.*s while parsing field definition",
                                  (int)key.text.size, key.text.data);
                    i->key = literal(p, key.text, key.loc);
                    for (Item *prev = e->items; prev; prev = prev->next)
                        if (!prev->computed && prev->key && prev->key->kind == E_STR &&
                            same(prev->key->text, key.text))
                            jn_syntax(p->c, key.loc, "duplicate field: %.*s", (int)key.text.size,
                                      key.text.data);
                }
                Expr *fn = at(p, "(") ? function(p, i->loc, true) : NULL;
                i->additive = eat(p, "+");
                if (fn && i->additive)
                    jn_syntax(p->c, i->loc, "cannot use +: syntax sugar in a method: %.*s",
                              (int)i->key->text.size, i->key->text.data);
                need(p, ":");
                i->visibility = 1;
                while (i->visibility < 3 && eat(p, ":"))
                    i->visibility++;
                i->body = expr(p, 0);
                if (fn) {
                    fn->a = i->body;
                    i->body = fn;
                }
                ++fields;
            } else {
                i->body = expr(p, 0);
                ++fields;
            }
        }
        *tail = i;
        tail = &i->next;
        bool comma = eat(p, ",");
        if (at(p, "for")) {
            if (fields != 1)
                jn_syntax(p->c, p->tok.loc, "comprehension requires a single field or element");
            if (obj)
                for (Item *f = e->items; f; f = f->next) {
                    if (f->kind == ITEM_ASSERT)
                        jn_syntax(p->c, p->tok.loc, "object comprehension cannot have asserts.");
                    if (f->kind == ITEM_FIELD && !f->computed)
                        jn_syntax(p->c, p->tok.loc,
                                  "object comprehensions can only have [e] fields.");
                    if (f->kind == ITEM_FIELD && f->visibility != 1)
                        jn_syntax(p->c, p->tok.loc,
                                  "object comprehensions cannot have hidden fields.");
                }
            e->clauses = clauses(p);
            need(p, end);
            break;
        }
        if (!comma && !at(p, end))
            jn_syntax(p->c, p->tok.loc,
                      obj ? "expected a comma before next field."
                          : "expected a comma before next array element.");
    }
    return e;
}
static Expr *primary(Parser *p)
{
    Token t = p->tok;
    Expr *e;
    if (eat(p, "local")) {
        e = node(p, E_LOCAL, t.loc);
        Item **tail = &e->items;
        do {
            *tail = binding(p, e->items);
            tail = &(*tail)->next;
        } while (eat(p, ","));
        need(p, ";");
        e->a = expr(p, 0);
    } else if (eat(p, "function"))
        e = function(p, t.loc, false);
    else if (eat(p, "if")) {
        e = node(p, E_IF, t.loc);
        e->a = expr(p, 0);
        need(p, "then");
        e->b = expr(p, 0);
        e->c = eat(p, "else") ? expr(p, 0) : node(p, E_NULL, t.loc);
    } else if (eat(p, "assert")) {
        e = assertion(p, t.loc);
        need(p, ";");
        e->c = expr(p, 0);
    } else if (eat(p, "error")) {
        e = node(p, E_ERROR, t.loc);
        e->a = expr(p, 0);
    } else if (at(p, "import") || at(p, "importstr") || at(p, "importbin")) {
        next(p);
        Token path = p->tok;
        Expr *body = expr(p, 0);
        if (body->kind != E_STR)
            jn_syntax(p->c, body->loc, "computed imports are not allowed.");
        if (path.block)
            jn_syntax(p->c, path.loc, "Cannot use text blocks in import statements.");
        e = node(p, E_IMPORT, t.loc);
        e->text = t.text;
        e->a = body;
    } else if (eat(p, "["))
        e = container(p, false, t.loc);
    else if (eat(p, "{"))
        e = container(p, true, t.loc);
    else if (eat(p, "(")) {
        e = node(p, E_PAREN, t.loc);
        e->a = expr(p, 0);
        need(p, ")");
    } else if (at(p, "+") || at(p, "-") || at(p, "~") || at(p, "!")) {
        next(p);
        e = node(p, E_UNARY, t.loc);
        e->text = t.text;
        e->a = expr(p, 12);
    } else if (eat(p, "null"))
        e = node(p, E_NULL, t.loc);
    else if (at(p, "true") || at(p, "false")) {
        e = node(p, E_BOOL, t.loc);
        e->num = at(p, "true");
        next(p);
    } else if (t.kind == NUMBER) {
        next(p);
        e = node(p, E_NUM, t.loc);
        char *s = jn_reserve(&p->c->mem, t.text.size + 1, 1);
        size_t n = 0;
        for (size_t j = 0; j < t.text.size; ++j)
            if (t.text.data[j] != '_')
                s[n++] = t.text.data[j];
        e->num = strtod(s, NULL);
    } else if (t.kind == STRING) {
        next(p);
        e = literal(p, t.text, t.loc);
    } else if (at(p, "$") || at(p, "self") || at(p, "super") ||
               (t.kind == WORD && !reserved(t.text))) {
        next(p);
        e = node(p, E_VAR, t.loc);
        e->text = t.text;
    } else if (t.kind == END)
        jn_syntax(p->c, t.loc, "unexpected end of file.");
    else
        jn_syntax(p->c, t.loc, "unexpected: \"%.*s\" while parsing terminal", (int)t.text.size,
                  t.text.data);
    return e;
}
static int precedence(Parser *p)
{
    static const char *const ops[][5] = {{"||"},
                                         {"&&"},
                                         {"|"},
                                         {"^"},
                                         {"&"},
                                         {"==", "!="},
                                         {"<", "<=", ">", ">=", "in"},
                                         {"<<", ">>"},
                                         {"+", "-"},
                                         {"*", "/", "%"}};
    for (size_t i = 0; i < sizeof ops / sizeof *ops; ++i)
        for (size_t j = 0; j < 5 && ops[i][j]; ++j)
            if (at(p, ops[i][j]))
                return (int)i + 1;
    return 0;
}
static Expr *expr(Parser *p, int min_prec)
{
    if (++p->depth > 500)
        jn_syntax(p->c, p->tok.loc, "Exceeded maximum parse depth limit.");
    Expr *e = primary(p);
    for (;;) {
        e->loc.end_line = p->last.loc.end_line;
        e->loc.end_col = p->last.loc.end_col;
        Expr *n;
        if (eat(p, ".")) {
            Loc l = p->tok.loc;
            Str key = ident(p);
            n = node(p, E_INDEX, e->loc);
            n->b = literal(p, key, l);
        } else if (eat(p, "[")) {
            n = node(p, E_INDEX, e->loc);
            if (!at(p, ":"))
                n->b = expr(p, 0);
            if (eat(p, ":")) {
                n->kind = E_SLICE;
                if (!at(p, "]") && !at(p, ":"))
                    n->c = expr(p, 0);
                if (eat(p, ":") && !at(p, "]"))
                    n->d = expr(p, 0);
            }
            need(p, "]");
        } else if (eat(p, "(")) {
            n = node(p, E_CALL, e->loc);
            Item **tail = &n->items;
            bool named = false;
            while (!eat(p, ")")) {
                Item *arg = NEW(&p->c->mem, Item);
                arg->loc = p->tok.loc;
                Expr *argbody = expr(p, 0);
                if (eat(p, "=")) {
                    if (argbody->kind != E_VAR)
                        jn_syntax(p->c, arg->loc, "expected parameter name");
                    named = true;
                    arg->name = argbody->text;
                    unique(p, n->items, arg->name, arg->loc);
                    argbody = expr(p, 0);
                } else if (named)
                    jn_syntax(p->c, arg->loc,
                              "Positional argument after a named argument is not allowed");
                arg->body = argbody;
                *tail = arg;
                tail = &arg->next;
                if (!eat(p, ",")) {
                    need(p, ")");
                    break;
                }
            }
            n->strict = eat(p, "tailstrict");
        } else if (at(p, "{")) {
            n = node(p, E_BINARY, e->loc);
            n->text = str("+");
            n->b = primary(p);
        } else {
            int prec = precedence(p);
            if (!prec || prec < min_prec)
                break;
            n = node(p, E_BINARY, e->loc);
            n->text = p->tok.text;
            next(p);
            n->b = expr(p, prec + 1);
        }
        n->a = e;
        e = n;
    }
    e->loc.end_line = p->last.loc.end_line;
    e->loc.end_col = p->last.loc.end_col;
    --p->depth;
    return e;
}

Expr *jn_parse(Context *c, const char *filename, Str source)
{
    if (!source.data)
        source = str("");
    Parser p = {.c = c, .source = source, .line = 1, .col = 1, .file = filename};
    next(&p);
    Expr *e = expr(&p, 0);
    if (p.tok.kind != END)
        jn_syntax(c, p.tok.loc, "did not expect: %.*s", (int)p.tok.text.size, p.tok.text.data);
    return e;
}
