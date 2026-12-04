#include "internal.h"
#include <limits.h>
#include <stdalign.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>

struct ArenaBlock {
    ArenaBlock *next;
    size_t used, size;
    max_align_t data[];
};

static _Noreturn void exhausted(Arena *a)
{
    if (a->escape)
        longjmp(*a->escape, 2);
    abort();
}

void *jn_reserve(Arena *a, size_t count, size_t width)
{
    const size_t alignment = alignof(max_align_t);
    if (count && width > (SIZE_MAX - alignment) / count)
        exhausted(a);
    size_t bytes = count * width;
    bytes = bytes ? (bytes + alignment - 1) / alignment * alignment : alignment;
    if (a->gc) {
        if (bytes > SIZE_MAX - a->allocated || (a->limit && bytes + a->allocated > a->limit))
            exhausted(a);
        a->allocated += bytes;
        if (tinygc_allocation_count(a->gc) >= a->next_gc) {
            tinygc_collect(a->gc);
            double next = (double)tinygc_allocation_count(a->gc) * a->gc_growth;
            a->next_gc = next >= (double)SIZE_MAX ? SIZE_MAX : (size_t)next + 1;
            if (a->next_gc < a->gc_min)
                a->next_gc = a->gc_min;
        }
        void *p = tinygc_alloc_flags(a->gc, bytes, TINYGC_ZERO);
        if (!p)
            exhausted(a);
        return p;
    }
    ArenaBlock *b = a->head;
    if (!b || b->size - b->used < bytes) {
        size_t size = bytes < 16384 ? 16384 : bytes;
        if (size > SIZE_MAX - sizeof(*b) || size > SIZE_MAX - a->allocated ||
            (a->limit && size + a->allocated > a->limit))
            exhausted(a);
        b = calloc(1, sizeof(*b) + size);
        if (!b)
            exhausted(a);
        b->next = a->head;
        b->size = size;
        a->head = b;
        a->allocated += size;
    }
    void *p = (char *)b->data + b->used;
    b->used += bytes;
    return p;
}

void jn_clear_arena(Arena *a)
{
    if (a->gc) {
        tinygc_destroy(a->gc);
        a->gc = NULL;
    }
    while (a->head) {
        ArenaBlock *next = a->head->next;
        free(a->head);
        a->head = next;
    }
    a->allocated = 0;
}

Str jn_copy_str(Arena *a, const char *p, size_t n)
{
    if (n == SIZE_MAX)
        exhausted(a);
    char *s = jn_reserve(a, n + 1, 1);
    if (n)
        memcpy(s, p, n);
    return (Str){s, n};
}

int jn_str_cmp(Str a, Str b)
{
    size_t n = a.size < b.size ? a.size : b.size;
    int result = n ? memcmp(a.data, b.data, n) : 0;
    return result ? result : (a.size > b.size) - (a.size < b.size);
}

void *jn_grow(Arena *a, const void *old, size_t used, size_t *cap, size_t width)
{
    if (*cap > SIZE_MAX / 2)
        exhausted(a);
    *cap = *cap ? *cap * 2 : 4;
    void *p = jn_reserve(a, *cap, width);
    if (used)
        memcpy(p, old, used * width);
    return p;
}

void jn_append(Arena *a, Buffer *b, const char *s, size_t n)
{
    if (n >= SIZE_MAX - b->len)
        exhausted(a);
    size_t need = b->len + n + 1;
    if (need > b->cap) {
        size_t cap = b->cap <= SIZE_MAX / 2 ? b->cap * 2 : 0;
        if (cap < need)
            cap = need;
        if (cap < 32)
            cap = 32;
        char *data = jn_reserve(a, cap, 1);
        if (b->len)
            memcpy(data, b->data, b->len);
        b->data = data;
        b->cap = cap;
    }
    if (n)
        memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void jn_utf8_append(Arena *a, Buffer *b, unsigned u)
{
    char s[4];
    size_t n = u < 0x80 ? 1 : u < 0x800 ? 2 : u < 0x10000 ? 3 : 4;
    for (size_t i = n - 1; i; --i) {
        s[i] = (char)(0x80 | (u & 63));
        u >>= 6;
    }
    s[0] = (char)(u | (n == 1 ? 0 : n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0));
    jn_append(a, b, s, n);
}

int jn_utf8_read(Str s, size_t *index)
{
    if (*index >= s.size)
        return -1;
    const unsigned char *p = (const unsigned char *)s.data;
    unsigned u = p[(*index)++];
    if (u < 128)
        return (int)u;
    unsigned n = u < 0xe0 ? 1 : u < 0xf0 ? 2 : 3;
    if (u < 0xc2 || u > 0xf4 || n > s.size - *index)
        return -1;
    u &= 0x7f >> (n + 1);
    for (unsigned j = 0; j < n; j++) {
        unsigned c = p[(*index)++];
        if ((c & 0xc0) != 0x80)
            return -1;
        u = u * 64 + (c & 63);
    }
    if ((n == 2 && u < 2048) || (n == 3 && u < 65536) || (u >= 0xd800 && u <= 0xdfff) ||
        u > 0x10ffff)
        return -1;
    return (int)u;
}

static void location_text(Arena *a, Buffer *buf, Loc loc)
{
    if (!loc.file)
        return;
    jn_append(a, buf, loc.file, strlen(loc.file));
    if (!loc.line)
        return;
    char s[112];
    if (loc.end_line && loc.end_line != loc.line)
        snprintf(s, sizeof s, ":(%zu:%zu)-(%zu:%zu)", loc.line, loc.col, loc.end_line, loc.end_col);
    else if (loc.end_col > loc.col + 1)
        snprintf(s, sizeof s, ":%zu:%zu-%zu", loc.line, loc.col, loc.end_col);
    else
        snprintf(s, sizeof s, ":%zu:%zu", loc.line, loc.col);
    jn_append(a, buf, s, strlen(s));
}
void jn_push_frame(Context *c, Frame *f, const char *kind, Str name)
{
    if (c->calls >= c->vm->max_stack)
        jn_fail(c, "max stack frames exceeded.");
    *f = (Frame){c->loc, kind, name, c->trace};
    c->trace = f;
    ++c->calls;
}
void jn_pop_frame(Context *c, Frame *f)
{
    c->trace = f->prev;
    --c->calls;
}

static _Noreturn void diagnostic(Context *c, Loc loc, bool stat, const char *fmt, va_list ap)
{
    Arena *a = &c->mem;
    Buffer buf = {0};
    if (stat) {
        jn_append(a, &buf, "STATIC ERROR: ", 14);
        location_text(a, &buf, loc);
        jn_append(a, &buf, ": ", 2);
    } else
        jn_append(a, &buf, "RUNTIME ERROR: ", 15);
    va_list copy;
    va_copy(copy, ap);
    int length = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (length < 0)
        abort();
    char *msg = jn_reserve(a, (size_t)length + 1, 1);
    vsnprintf(msg, (size_t)length + 1, fmt, ap);
    va_end(ap);
    jn_append(a, &buf, msg, (size_t)length);
    jn_append(a, &buf, "\n", 1);
    if (!stat) {
        size_t n = 0;
        for (Frame *f = c->trace; f; f = f->prev)
            n += f->loc.file != NULL;
        n += loc.file != NULL;
        size_t i = 0, limit = c->vm->max_trace, upper = limit / 2, lower = limit - upper;
        for (Frame *f = c->trace;; f = f->prev) {
            if (loc.file) {
                if (limit && n > limit && i >= upper && i < n - lower) {
                    if (i == upper)
                        jn_append(a, &buf, "\t...\n", 5);
                } else {
                    jn_append(a, &buf, "\t", 1);
                    location_text(a, &buf, loc);
                    jn_append(a, &buf, "\t", 1);
                    if (f && f->kind) {
                        jn_append(a, &buf, f->kind, strlen(f->kind));
                        jn_append(a, &buf, " <", 2);
                        jn_append(a, &buf, f->name.data, f->name.size);
                        jn_append(a, &buf, ">", 1);
                    }
                    jn_append(a, &buf, "\n", 1);
                }
                i++;
            }
            if (!f)
                break;
            loc = f->loc;
        }
    }
    c->error = jsonnet_realloc(c->vm, NULL, buf.len + 1);
    memcpy(c->error, buf.data, buf.len + 1);
    longjmp(c->escape, 1);
}

_Noreturn void jn_fail(Context *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diagnostic(c, c->loc, false, fmt, ap);
}

_Noreturn void jn_syntax(Context *c, Loc loc, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diagnostic(c, loc, true, fmt, ap);
}

void jn_enter(Context *c)
{
    if (++c->depth > 1600)
        jn_fail(c, "max stack frames exceeded.");
}
void jn_leave(Context *c)
{
    --c->depth;
}

void jn_format_number(char *buf, size_t size, double n)
{
    if (n == floor(n))
        snprintf(buf, size, "%.0f", n);
    else
        snprintf(buf, size, "%.17g", n);
}
