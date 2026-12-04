#include "internal.h"
#include <sys/file.h>
#include <time.h>

static const char *dirs[] = {"pkgs", "fetch", "locks", "locks/pkg", "locks/fetch", "tmp"};
static int directory(const char *path, bool create, MpError *err)
{
    if (create && mkdir(path, 0755) < 0 && errno != EEXIST)
        return mp_syserr(err, path);
    struct stat st;
    if (lstat(path, &st) < 0)
        return mp_syserr(err, path);
    return S_ISDIR(st.st_mode) ? 0 : mp_fail(err, "%s is not a directory", path);
}
static int layout(const char *root, bool create, MpError *err)
{
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        char path[PATH_MAX];
        if (mp_pathf(path, err, "%s/%s", root, dirs[i]) < 0 || directory(path, create, err) < 0)
            return -1;
    }
    return 0;
}
int mp_store_init(const char *root, MpError *err)
{
    char p[PATH_MAX];
    if (!root || !*root)
        return mp_fail(err, "empty store path");
    if (mp_pathf(p, err, "%s", root) < 0)
        return -1;
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            if (mkdir(p, 0755) < 0 && errno != EEXIST)
                return mp_syserr(err, p);
            *s = '/';
        }
    if (directory(p, true, err) < 0)
        return -1;
    return layout(p, true, err);
}
int mp_store_open(const char *root, MpStore **out, MpError *err)
{
    *out = NULL;
    if (!root || !*root)
        return mp_fail(err, "empty store path");
    char *path = realpath(root, NULL);
    if (!path)
        return mp_syserr(err, root);
    if (layout(path, false, err) < 0) {
        free(path);
        return -1;
    }
    MpStore *s = calloc(1, sizeof *s);
    if (!s) {
        free(path);
        return mp_syserr(err, "allocate store");
    }
    s->root = path;
    *out = s;
    return 0;
}
const char *mp_store_root(const MpStore *s)
{
    return s->root;
}
void mp_store_close(MpStore *s)
{
    if (s) {
        free(s->root);
        free(s);
    }
}
int mp_store_path(MpStore *s, ObjectKind kind, const char *hash, char path[PATH_MAX], MpError *err)
{
    return kind == PACKAGE ? mp_pathf(path, err, "%s/pkgs/%s.tar.zst", s->root, hash)
                           : mp_pathf(path, err, "%s/fetch/%s", s->root, hash);
}
int mp_present(const char *path, MpError *err)
{
    struct stat st;
    if (lstat(path, &st) < 0)
        return errno == ENOENT ? 0 : mp_syserr(err, path);
    return S_ISREG(st.st_mode) ? 1 : mp_fail(err, "invalid store object %s", path);
}
void mp_store_abort(Claim *c)
{
    if (*c->temp)
        unlink(c->temp);
    if (c->tempfd >= 0)
        close(c->tempfd);
    if (c->dirfd >= 0)
        close(c->dirfd);
    if (c->lockfd >= 0)
        close(c->lockfd);
    c->tempfd = c->dirfd = c->lockfd = -1;
    c->temp[0] = 0;
}
int mp_store_claim(MpStore *s, ObjectKind kind, const char *hash, const char *filename,
                   Claim *c, Build *b)
{
    mp_build_phase(b, MP_BUILD_STORE, filename);
    *c = (Claim){.tempfd = -1, .dirfd = -1, .lockfd = -1};
    if (mp_store_path(s, kind, hash, c->path, b->err) < 0)
        return -1;
    int hit = mp_present(c->path, b->err);
    if (hit)
        return hit;
    char lock[PATH_MAX], dir[PATH_MAX], temp[PATH_MAX];
    if (mp_pathf(lock, b->err, "%s/locks/%s/%s", s->root, kind == PACKAGE ? "pkg" : "fetch", hash) <
            0 ||
        mp_pathf(dir, b->err, "%s/%s", s->root, kind == PACKAGE ? "pkgs" : "fetch") < 0 ||
        mp_pathf(temp, b->err, "%s/.%s.XXXXXX", dir, hash) < 0)
        return -1;
    c->lockfd = open(lock, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (c->lockfd < 0)
        return mp_syserr(b->err, lock);
    bool waiting = false;
    for (;;) {
        if (mp_cancelled(b) < 0)
            goto abort;
        if (flock(c->lockfd, LOCK_EX | (!waiting || b->options->cancel ? LOCK_NB : 0)) == 0)
            break;
        if (errno == EINTR)
            continue;
        if (errno != EWOULDBLOCK) {
            mp_syserr(b->err, lock);
            goto abort;
        }
        if (!waiting) {
            mp_build_phase(b, kind == PACKAGE ? MP_BUILD_WAIT_PACKAGE : MP_BUILD_WAIT_SOURCE,
                           filename);
            waiting = true;
        }
        if (b->options->cancel)
            nanosleep(&(struct timespec){.tv_nsec = 50000000}, NULL);
    }
    if (waiting)
        mp_build_phase(b, MP_BUILD_STORE, filename);
    hit = mp_present(c->path, b->err);
    if (hit) {
        mp_store_abort(c);
        return hit;
    }
    c->dirfd = open(dir, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (c->dirfd < 0) {
        mp_syserr(b->err, dir);
        goto abort;
    }
    c->tempfd = mkostemp(temp, O_CLOEXEC);
    if (c->tempfd < 0) {
        mp_syserr(b->err, temp);
        goto abort;
    }
    strcpy(c->temp, temp);
    return 0;
abort:
    mp_store_abort(c);
    return -1;
}
int mp_store_publish(Claim *c, Build *b)
{
    int rc = mp_cancelled(b);
    if (!rc &&
        (fchmod(c->tempfd, 0444) < 0 || fsync(c->tempfd) < 0 || rename(c->temp, c->path) < 0))
        rc = mp_syserr(b->err, c->path);
    if (!rc) {
        c->temp[0] = 0;
        if (fsync(c->dirfd) < 0)
            rc = mp_syserr(b->err, c->path);
    }
    mp_store_abort(c);
    return rc;
}
