#include "internal.h"
#include <stdarg.h>
#include <fts.h>
#include <sys/wait.h>
#include <time.h>

int mp_fail(MpError *err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err->message, sizeof err->message, fmt, ap);
    va_end(ap);
    return -1;
}
int mp_syserr(MpError *err, const char *action)
{
    return mp_fail(err, "%s: %s", action, strerror(errno));
}
int mp_pathf(char path[PATH_MAX], MpError *err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(path, PATH_MAX, fmt, ap);
    va_end(ap);
    return n < 0 || n >= PATH_MAX ? mp_fail(err, "path too long") : 0;
}
int mp_cancelled(Build *b)
{
    return b->options->cancel && *b->options->cancel ? mp_fail(b->err, "build cancelled") : 0;
}
int mp_write_all(int fd, const void *data, size_t size)
{
    const char *p = data;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n;
        size -= (size_t)n;
    }
    return 0;
}
void mp_hash_hex(sha256_ctx *ctx, char out[65])
{
    unsigned char raw[32];
    rhash_sha256_final(ctx, raw);
    for (size_t i = 0; i < 32; i++)
        snprintf(out + 2 * i, 3, "%02x", raw[i]);
}
int mp_wait_for(pid_t pid, Build *b, const char *operation)
{
    int status;
    for (;;) {
        if (mp_cancelled(b) < 0)
            kill(pid, SIGKILL);
        pid_t r = waitpid(pid, &status, b->options->cancel ? WNOHANG : 0);
        if (r == pid)
            break;
        if (r < 0 && errno != EINTR)
            return mp_syserr(b->err, "waitpid");
        if (r == 0)
            nanosleep(&(struct timespec){.tv_nsec = 25000000}, NULL);
    }
    if (mp_cancelled(b) < 0)
        return -1;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return 0;
    if (WIFSIGNALED(status))
        return mp_fail(b->err, "%s killed by signal %d", operation, WTERMSIG(status));
    return mp_fail(b->err, "%s exited with status %d", operation, WEXITSTATUS(status));
}
int mp_remove_tree(const char *path, MpError *err)
{
    char *paths[] = {(char *)path, NULL};
    FTS *tree = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!tree)
        return mp_syserr(err, path);
    int rc = 0;
    FTSENT *e;
    for (;;) {
        errno = 0;
        e = fts_read(tree);
        if (!e) {
            if (errno)
                rc = mp_syserr(err, path);
            break;
        }
        if (e->fts_info == FTS_D) {
            if (chmod(e->fts_accpath, 0700) < 0) {
                rc = mp_syserr(err, e->fts_path);
                break;
            }
            continue;
        }
        if (e->fts_info == FTS_DNR) {
            if (chmod(e->fts_accpath, 0700) == 0 && fts_set(tree, e, FTS_AGAIN) == 0)
                continue;
        }
        if (remove(e->fts_accpath) < 0) {
            rc = mp_syserr(err, e->fts_path);
            break;
        }
    }
    fts_close(tree);
    return rc;
}
