#include "internal.h"
#include <time.h>

typedef struct {
    Build job;
    MpStore *store;
    const MpRecipe *recipe;
    bool *done;
    /* A session installs and publishes one object at a time. Keep path buffers
       out of recursive dependency-walk frames. */
    char path[PATH_MAX], install_dir[PATH_MAX];
    Claim claim;
} Session;

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void notify(Build *b, const char *error)
{
    if (!b->options->progress)
        return;
    const Package *p = b->package;
    MpBuildProgress event = {
        .phase = b->phase, .name = p ? (*p->name ? p->name : "pkg") : NULL,
        .hash = p ? p->hash : NULL, .detail = b->detail, .error = error,
        .elapsed_ms = monotonic_ms() - b->started_ms,
    };
    b->options->progress(b->options->data, &event);
}

void mp_build_phase(Build *b, MpBuildPhase phase, const char *detail)
{
    b->phase = phase;
    b->detail = detail;
    notify(b, NULL);
}

static void select_package(Build *b, const Package *p)
{
    b->package = p;
    b->started_ms = b->options->progress ? monotonic_ms() : 0;
    b->phase = MP_BUILD_STORE;
    b->detail = NULL;
}

static int stage_fetch(MpStore *s, const Fetch *f, const char *root, Build *b)
{
    char from[PATH_MAX], to[PATH_MAX];
    if (mp_store_path(s, SOURCE, f->digest, from, b->err) < 0 ||
        mp_pathf(to, b->err, "%s/fetch/%s", root, f->filename) < 0)
        return -1;
    int in = open(from, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        return mp_syserr(b->err, from);
    int out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0444);
    if (out < 0) {
        close(in);
        return mp_syserr(b->err, to);
    }
    char bytes[65536];
    ssize_t n;
    int rc = 0;
    sha256_ctx ctx;
    rhash_sha256_init(&ctx);
    while ((n = read(in, bytes, sizeof bytes)) > 0) {
        if (mp_cancelled(b) < 0) {
            rc = -1;
            break;
        }
        if (mp_write_all(out, bytes, (size_t)n) < 0) {
            rc = mp_syserr(b->err, to);
            break;
        }
        rhash_sha256_update(&ctx, (unsigned char *)bytes, (size_t)n);
    }
    if (n < 0 && !rc)
        rc = mp_syserr(b->err, from);
    if (close(out) < 0 && !rc)
        rc = mp_syserr(b->err, to);
    close(in);
    char hash[65];
    mp_hash_hex(&ctx, hash);
    if (!rc && strcmp(hash, f->digest))
        rc = mp_fail(b->err, "cached source %s failed SHA-256 verification", from);
    return rc;
}
static int install(Session *s, const Package *p, const char *root, bool *seen, bool named)
{
    size_t key = named ? p->index : p->artifact_index;
    if (seen[key])
        return 0;
    seen[key] = true;
    for (size_t i = 0; i < p->run.len; i++)
        if (install(s, p->run.items[i], root, seen, named) < 0)
            return -1;
    char *path = s->path, *dest = s->install_dir;
    if (mp_store_path(s->store, PACKAGE, p->hash, path, s->job.err) < 0)
        return -1;
    if (named) {
        if (mp_pathf(dest, s->job.err, "%s/store/%s-%s", root, *p->name ? p->name : "pkg",
                     p->hash) < 0)
            return -1;
        if (mkdir(dest, 0755) < 0)
            return errno == EEXIST ? 0 : mp_syserr(s->job.err, dest);
        return mp_unpack(path, dest, false, &s->job);
    }
    return mp_unpack(path, root, true, &s->job);
}
static int produce(Session *s, Package *p, const char *root, Claim *claim)
{
    Build *b = &s->job;
    char path[PATH_MAX], out[PATH_MAX];
    const char *dirs[] = {"out", "fetch", "build", "store", "dev", "proc", "tmp"};
    if (mkdir(root, 0700) < 0)
        return mp_syserr(b->err, root);
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        if (mp_pathf(path, b->err, "%s/%s", root, dirs[i]) < 0)
            return -1;
        if (mkdir(path, 0755) < 0)
            return mp_syserr(b->err, path);
    }
    if (mp_pathf(path, b->err, "%s/tmp", root) < 0)
        return -1;
    if (chmod(path, 01777) < 0)
        return mp_syserr(b->err, path);
    if (mp_pathf(out, b->err, "%s/out", root) < 0)
        return -1;
    for (int named = 0; named < 2; named++) {
        bool *seen = calloc(s->recipe->all.len, sizeof *seen);
        if (!seen)
            return mp_syserr(b->err, "allocate build closure");
        int rc = 0;
        Packages deps[] = {p->build, p->run};
        for (int k = 0; k < (named ? 1 : 2) && !rc; k++)
            for (size_t i = 0; i < deps[k].len && !rc; i++)
                rc = install(s, deps[k].items[i], root, seen, named);
        free(seen);
        if (rc < 0)
            return -1;
    }
    for (size_t i = 0; i < p->fetch_len; i++)
        if (stage_fetch(s->store, &p->fetch[i], root, b) < 0)
            return -1;
    if (!strcmp(p->script, "untar")) {
        mp_build_phase(b, MP_BUILD_RUN, "untar");
        if (!p->fetch_len)
            return mp_fail(b->err, "untar requires a fetch resource");
        for (size_t i = 0; i < p->fetch_len; i++) {
            if (mp_pathf(path, b->err, "%s/fetch/%s", root, p->fetch[i].filename) < 0 ||
                mp_unpack(path, out, false, b) < 0)
                return -1;
        }
    } else if (!strcmp(p->script, "install-executable")) {
        mp_build_phase(b, MP_BUILD_RUN, "install-executable");
        if (p->fetch_len != 1)
            return mp_fail(b->err, "install-executable requires exactly one fetch");
        char dest[PATH_MAX];
        if (mp_pathf(dest, b->err, "%s/bin", out) < 0)
            return -1;
        if (mkdir(dest, 0755) < 0)
            return mp_syserr(b->err, "create output bin directory");
        if (mp_pathf(path, b->err, "%s/fetch/%s", root, p->fetch[0].filename) < 0 ||
            mp_pathf(dest, b->err, "%s/bin/%s", out, p->fetch[0].filename) < 0)
            return -1;
        if (chmod(path, 0755) < 0 || rename(path, dest) < 0)
            return mp_syserr(b->err, dest);
    } else if (p->script[strspn(p->script, " \r\n\t")]) {
        mp_build_phase(b, MP_BUILD_RUN, NULL);
        if (mp_run_script(root, p->script, b) < 0)
            return -1;
    }
    mp_build_phase(b, MP_BUILD_PACK, NULL);
    return mp_pack(out, claim->tempfd, b);
}
static int build_package(Session *s, Package *p, Claim *claim)
{
    char work[PATH_MAX], root[PATH_MAX];
    Build *b = &s->job;
    mp_build_phase(b, MP_BUILD_PREPARE, NULL);
    if (mp_pathf(work, b->err, "%s/tmp/build-%s-XXXXXX", s->store->root, p->hash) < 0)
        return -1;
    if (!mkdtemp(work))
        return mp_syserr(b->err, work);
    int rc = mp_pathf(root, b->err, "%s/root", work);
    if (!rc)
        rc = produce(s, p, root, claim);
    MpError cleanup;
    if (!rc)
        mp_build_phase(b, MP_BUILD_CLEANUP, NULL);
    if (mp_remove_tree(work, &cleanup) < 0 && !rc) {
        *b->err = cleanup;
        rc = -1;
    }
    return rc;
}
static int realize(Session *s, Package *p)
{
    Build *b = &s->job;
    select_package(b, p);
    if (mp_cancelled(b) < 0)
        return -1;
    if (s->done[p->artifact_index])
        return 0;
    char *path = s->path;
    const char *status = "local";
    if (mp_store_path(s->store, PACKAGE, p->hash, path, b->err) < 0)
        return -1;
    int hit = mp_present(path, b->err);
    if (hit < 0)
        return -1;
    for (size_t i = 0; i < p->run.len; i++)
        if (realize(s, p->run.items[i]) < 0)
            return -1;
    if (!hit) {
        for (size_t i = 0; i < p->build.len; i++)
            if (realize(s, p->build.items[i]) < 0)
                return -1;
    }
    /* Dependency visits use the same session. Resume timing this package's own work. */
    select_package(b, p);
    if (!hit) {
        for (size_t i = 0; i < p->fetch_len; i++)
            if (mp_ensure_fetch(s->store, &p->fetch[i], b) < 0)
                return -1;
        Claim *claim = &s->claim;
        hit = mp_store_claim(s->store, PACKAGE, p->hash, NULL, claim, b);
        if (hit < 0)
            return -1;
        if (!hit) {
            if (build_package(s, p, claim) < 0) {
                mp_store_abort(claim);
                return -1;
            }
            mp_build_phase(b, MP_BUILD_PUBLISH, NULL);
            if (mp_store_publish(claim, b) < 0)
                return -1;
            status = "built";
        }
    }
    if (mp_store_path(s->store, PACKAGE, p->hash, path, b->err) < 0)
        return -1;
    s->done[p->artifact_index] = true;
    mp_build_phase(b, hit ? MP_BUILD_CACHED : MP_BUILD_BUILT, NULL);
    if (b->options->artifact)
        b->options->artifact(b->options->data, status, *p->name ? p->name : "pkg", p->hash, path);
    return 0;
}
int mp_build(MpStore *store, const MpRecipe *recipe, const MpBuildOptions *options, MpError *err)
{
    MpBuildOptions defaults = {.parallelism = 1};
    Session s = {.job = {.options = options ? options : &defaults, .err = err},
                 .store = store, .recipe = recipe};
    uint64_t started_ms = s.job.options->progress ? monotonic_ms() : 0;
    s.done = calloc(recipe->all.len, sizeof *s.done);
    if (!s.done && recipe->all.len)
        return mp_syserr(err, "allocate build state");
    int rc = 0;
    for (size_t i = 0; i < recipe->roots.len && !rc; i++)
        rc = realize(&s, recipe->roots.items[i]);
    if (rc < 0)
        notify(&s.job, err->message);
    else {
        s.job.package = NULL;
        s.job.started_ms = started_ms;
        mp_build_phase(&s.job, MP_BUILD_COMPLETE, NULL);
    }
    free(s.done);
    return rc;
}
