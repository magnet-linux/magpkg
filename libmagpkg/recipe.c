#include "internal.h"
#include <ctype.h>

static const JsonnetNode *field(const JsonnetNode *n, const char *key)
{
    const JsonnetField *f = jsonnet_object_find(n, (JsonnetStringView){key, strlen(key)});
    return f && jsonnet_node_kind(f->value) != JSONNET_NODE_NULL ? f->value : NULL;
}
static int string(const JsonnetNode *n, const char *key, bool required, char **out, MpError *err)
{
    if ((!n && required) || (n && jsonnet_node_kind(n) != JSONNET_NODE_STRING))
        return mp_fail(err, "%s must be a string", key);
    JsonnetStringView v = n ? jsonnet_node_string(n) : (JsonnetStringView){"", 0};
    if (memchr(v.data, 0, v.size))
        return mp_fail(err, "%s contains a NUL byte", key);
    *out = strndup(v.data, v.size);
    return *out ? 0 : mp_syserr(err, "copy recipe string");
}
static int list(const JsonnetNode *n, const char *key, size_t *len, void **data, size_t width,
                MpError *err)
{
    if (!n)
        return 0;
    if (jsonnet_node_kind(n) != JSONNET_NODE_ARRAY)
        return mp_fail(err, "%s must be an array", key);
    *len = jsonnet_array_size(n);
    if (!*len)
        return 0;
    *data = calloc(*len, width);
    if (!*data) {
        *len = 0;
        return mp_syserr(err, "allocate recipe array");
    }
    return 0;
}
static bool component(const char *s)
{
    return *s && strcmp(s, ".") && strcmp(s, "..") && !strpbrk(s, "/\r\n");
}
static int read_fetch(const JsonnetNode *n, Fetch *f, MpError *err)
{
    if (jsonnet_node_kind(n) != JSONNET_NODE_OBJECT)
        return mp_fail(err, "fetch entries must be objects");
    if (string(field(n, "filename"), "fetch.filename", true, &f->filename, err) < 0 ||
        string(field(n, "sha256"), "fetch.sha256", true, &f->digest, err) < 0)
        return -1;
    if (!component(f->filename))
        return mp_fail(err, "invalid fetch filename");
    if (strlen(f->digest) != 64)
        return mp_fail(err, "fetch SHA-256 must contain 64 hex digits");
    for (char *s = f->digest; *s; s++) {
        if (!isxdigit((unsigned char)*s))
            return mp_fail(err, "invalid fetch SHA-256");
        *s = (char)tolower((unsigned char)*s);
    }
    const JsonnetNode *urls = field(n, "urls");
    void *data = NULL;
    if (list(urls, "fetch.urls", &f->urls_len, &data, sizeof *f->urls, err) < 0)
        return -1;
    f->urls = data;
    for (size_t i = 0; i < f->urls_len; i++)
        if (string(jsonnet_array_at(urls, i), "fetch URL", true, &f->urls[i], err) < 0)
            return -1;
    return 0;
}
static void update(sha256_ctx *ctx, const char *text, size_t len)
{
    rhash_sha256_update(ctx, (const unsigned char *)text, len);
}
static void recipe_hash(Package *p)
{
    sha256_ctx ctx;
    rhash_sha256_init(&ctx);
    update(&ctx, "build:", 6);
    update(&ctx, p->script, strlen(p->script));
    update(&ctx, "\0fetch\0", 7);
    for (size_t i = 0; i < p->fetch_len; i++) {
        update(&ctx, p->fetch[i].filename, strlen(p->fetch[i].filename) + 1);
        update(&ctx, p->fetch[i].digest, 65);
    }
    update(&ctx, "\0run\0", 5);
    for (size_t i = 0; i < p->run.len; i++)
        update(&ctx, p->run.items[i]->hash, 64);
    update(&ctx, "\0build\0", 7);
    for (size_t i = 0; i < p->build.len; i++)
        update(&ctx, p->build.items[i]->hash, 64);
    mp_hash_hex(&ctx, p->hash);
}
static int definition(MpRecipe *r, const JsonnetNode *n, Package **out, unsigned depth,
                      MpError *err)
{
    if (jsonnet_node_kind(n) != JSONNET_NODE_OBJECT)
        return mp_fail(err, "package must be an object");
    for (size_t i = 0; i < r->all.len; i++) {
        Package *p = r->all.items[i];
        if (p->source == n) {
            if (!*p->hash)
                return mp_fail(err, "dependency cycle at %s", p->name);
            *out = p;
            return 0;
        }
    }
    if (depth > 1024)
        return mp_fail(err, "package dependency graph is too deep");
    Package **items = reallocarray(r->all.items, r->all.len + 1, sizeof *items);
    if (!items)
        return mp_syserr(err, "allocate package graph");
    r->all.items = items;
    Package *p = calloc(1, sizeof *p);
    if (!p)
        return mp_syserr(err, "allocate package");
    p->index = r->all.len;
    r->all.items[r->all.len++] = p;
    p->source = n;
    if (string(field(n, "name"), "name", false, &p->name, err) < 0 ||
        string(field(n, "build"), "build", false, &p->script, err) < 0)
        return -1;
    if (*p->name && !component(p->name))
        return mp_fail(err, "invalid package name");
    const JsonnetNode *fetch = field(n, "fetch");
    void *data = NULL;
    if (list(fetch, "fetch", &p->fetch_len, &data, sizeof *p->fetch, err) < 0)
        return -1;
    p->fetch = data;
    for (size_t i = 0; i < p->fetch_len; i++) {
        if (read_fetch(jsonnet_array_at(fetch, i), &p->fetch[i], err) < 0)
            return -1;
        for (size_t j = 0; j < i; j++)
            if (!strcmp(p->fetch[i].filename, p->fetch[j].filename))
                return mp_fail(err, "duplicate fetch filename %s", p->fetch[i].filename);
    }
    Packages *deps[] = {&p->run, &p->build};
    const char *keys[] = {"runDeps", "buildDeps"};
    for (int k = 0; k < 2; k++) {
        const JsonnetNode *a = field(n, keys[k]);
        data = NULL;
        if (list(a, keys[k], &deps[k]->len, &data, sizeof(Package *), err) < 0)
            return -1;
        deps[k]->items = data;
        for (size_t i = 0; i < deps[k]->len; i++)
            if (definition(r, jsonnet_array_at(a, i), &deps[k]->items[i], depth + 1, err) < 0)
                return -1;
    }
    if (!p->script[strspn(p->script, " \r\n\t")] && !p->fetch_len && !p->run.len && !p->build.len)
        return mp_fail(err, "empty package definition");
    recipe_hash(p);
    p->artifact_index = p->index;
    for (size_t i = 0; i < r->all.len; i++) {
        Package *other = r->all.items[i];
        if (other != p && !strcmp(other->hash, p->hash)) {
            p->artifact_index = other->artifact_index;
            break;
        }
    }
    *out = p;
    return 0;
}
int mp_recipe_from_graph(const JsonnetGraph *graph, MpRecipe **out, MpError *err)
{
    *out = NULL;
    const JsonnetNode *root = graph ? jsonnet_graph_root(graph) : NULL;
    if (!root)
        return mp_fail(err, "missing recipe graph");
    MpRecipe *r = calloc(1, sizeof *r);
    if (!r)
        return mp_syserr(err, "allocate recipe");
    bool array = jsonnet_node_kind(root) == JSONNET_NODE_ARRAY;
    r->root_array = array;
    r->roots.len = array ? jsonnet_array_size(root) : 1;
    r->roots.items = calloc(r->roots.len, sizeof *r->roots.items);
    if (!r->roots.items && r->roots.len) {
        mp_recipe_free(r);
        return mp_syserr(err, "allocate roots");
    }
    for (size_t i = 0; i < r->roots.len; i++) {
        if (definition(r, array ? jsonnet_array_at(root, i) : root, &r->roots.items[i], 0, err) <
            0) {
            mp_recipe_free(r);
            return -1;
        }
    }
    for (size_t i = 0; i < r->all.len; i++)
        r->all.items[i]->source = NULL;
    *out = r;
    return 0;
}
void mp_recipe_free(MpRecipe *r)
{
    if (!r)
        return;
    for (size_t i = 0; i < r->all.len; i++) {
        Package *p = r->all.items[i];
        for (size_t j = 0; j < p->fetch_len; j++) {
            Fetch *f = &p->fetch[j];
            for (size_t k = 0; k < f->urls_len; k++)
                free(f->urls[k]);
            free(f->urls);
            free(f->filename);
            free(f->digest);
        }
        free(p->fetch);
        free(p->name);
        free(p->script);
        free(p->run.items);
        free(p->build.items);
        free(p);
    }
    free(r->all.items);
    free(r->roots.items);
    free(r);
}
