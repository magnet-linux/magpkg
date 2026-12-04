#include "install.h"
#include <dirent.h>
#include <linux/fs.h>
#include <sys/syscall.h>

bool mpi_path_ok(const char *path)
{
    if (!path || !*path || strlen(path) >= PATH_MAX)
        return false;
    const char *p = path;
    do {
        size_t n = strcspn(p, "/");
        if (!n || n > NAME_MAX || (n == 1 && *p == '.') || (n == 2 && !memcmp(p, "..", 2)) ||
            (p == path && n == 7 && !memcmp(p, ".magpkg", 7)) || !strncmp(p, ".magpkg-txn-", 12))
            return false;
        p += n;
        if (!*p)
            return true;
        p++;
    } while (*p);
    return false;
}
int mpi_parent(Install *i, const char *path, char name[NAME_MAX + 1])
{
    if (!mpi_path_ok(path)) {
        errno = EINVAL;
        return -1;
    }
    if (i->root < 0) {
        errno = ENOENT;
        return -1;
    }
    int fd = fcntl(i->root, F_DUPFD_CLOEXEC, 3);
    while (fd >= 0) {
        const char *slash = strchr(path, '/');
        if (!slash) {
            strcpy(name, path);
            break;
        }
        size_t n = slash - path;
        memcpy(name, path, n);
        name[n] = 0;
        int child = openat(fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int saved = errno;
        close(fd);
        errno = saved;
        fd = child;
        path = slash + 1;
    }
    return fd;
}
bool mpi_equal(const Fingerprint *a, const Fingerprint *b)
{
    return a->kind == b->kind && a->mode == b->mode && !strcmp(a->sig, b->sig);
}
Fingerprint mpi_columns(sqlite3_stmt *s, int col)
{
    Fingerprint fp = {.kind = sqlite3_column_int(s, col), .mode = sqlite3_column_int(s, col + 1)};
    const unsigned char *sig = sqlite3_column_text(s, col + 2);
    if (sig)
        snprintf(fp.sig, sizeof fp.sig, "%s", sig);
    return fp;
}
int mpi_inspect(Install *i, int parent, const char *name, Fingerprint *fp)
{
    *fp = (Fingerprint){0};
    if (parent < 0)
        return 0;
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) < 0)
        return errno == ENOENT ? 0 : mp_syserr(i->err, name);
    fp->mode = st.st_mode & 07777;
    sha256_ctx sha;
    rhash_sha256_init(&sha);
    if (S_ISREG(st.st_mode)) {
        fp->kind = REGULAR;
        int fd = openat(parent, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0)
            return mp_syserr(i->err, name);
        char buf[65536];
        ssize_t n;
        while ((n = read(fd, buf, sizeof buf)) > 0) {
            if (mpi_stop(i) < 0) {
                close(fd);
                return -1;
            }
            rhash_sha256_update(&sha, (const unsigned char *)buf, n);
        }
        int rc = n < 0 ? mp_syserr(i->err, name) : 0;
        close(fd);
        if (rc < 0)
            return -1;
    } else if (S_ISLNK(st.st_mode)) {
        fp->kind = LINK;
        char target[PATH_MAX];
        ssize_t n = readlinkat(parent, name, target, sizeof target);
        if (n < 0 || n == (ssize_t)sizeof target)
            return mp_fail(i->err, "cannot read link %s", name);
        rhash_sha256_update(&sha, (const unsigned char *)target, n);
    } else {
        fp->kind = S_ISDIR(st.st_mode) ? DIRECTORY : OTHER;
        return 0;
    }
    mp_hash_hex(&sha, fp->sig);
    return 0;
}
static int op(Install *i, int phase, const char *act, const char *path, Fingerprint before,
              Fingerprint after)
{
    return mpi_exec(i,
                    "INSERT INTO ops(phase,act,path,kind,mode,sig,akind,amode,asig) "
                    "VALUES(%d,%Q,%Q,%d,%d,%Q,%d,%d,%Q)",
                    phase, act, path, before.kind, before.mode, before.sig, after.kind, after.mode,
                    after.sig);
}
static int add_path(Install *i, const char *path, Fingerprint want)
{
    Fingerprint working = want;
    if (want.kind == DIRECTORY)
        working.mode |= 0700;
    if (op(i, want.kind == DIRECTORY ? 1 : 2, "add", path, (Fingerprint){0}, working) < 0)
        return -1;
    return working.mode != want.mode ? op(i, 3, "chmod", path, working, want) : 0;
}
static int contents_remain(Install *i, int parent, const char *name, const char *path)
{
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return mp_syserr(i->err, path);
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return mp_syserr(i->err, path);
    }
    int rc = 0;
    while (!rc) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) {
            if (errno)
                rc = mp_syserr(i->err, path);
            break;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        sqlite3_stmt *s =
            mpi_query(i, "SELECT 1 FROM ops WHERE phase=0 AND path=%Q||'/'||%Q", path, e->d_name);
        if (!s) {
            rc = -1;
            break;
        }
        int step = sqlite3_step(s);
        if (step != SQLITE_ROW)
            rc = step == SQLITE_DONE ? 1 : mpi_error(i);
        sqlite3_finalize(s);
    }
    closedir(dir);
    return rc;
}
static int changing_parent(Install *i, const char *path)
{
    sqlite3_stmt *s = mpi_query(i,
                                "SELECT 1 FROM old JOIN files USING(path) WHERE old.kind!=%d AND "
                                "files.kind=%d AND substr(%Q,1,length(old.path)+1)=old.path||'/'",
                                DIRECTORY, DIRECTORY, path);
    if (!s)
        return -1;
    int step = sqlite3_step(s);
    sqlite3_finalize(s);
    return step == SQLITE_ROW ? 1 : step == SQLITE_DONE ? 0 : mpi_error(i);
}
static int conflict(Install *i, const char *path, const char *why)
{
    mp_fail(i->err, "conflict at %s: %s", path, why);
    if (i->options->change)
        i->options->change(i->options->data, "conflict", path);
    return 1;
}
static int existing_dir(Install *i, const char *path, int parent, const char *name, Fingerprint old,
                        Fingerprint want, Fingerprint live, bool owned)
{
    bool remove = owned && want.kind != DIRECTORY;
    if (remove) {
        int keep = contents_remain(i, parent, name, path);
        if (keep < 0)
            return -1;
        if (keep && want.kind)
            return conflict(i, path, "directory contains unmanaged entries");
        if (keep)
            remove = false;
    }
    if (!owned && want.kind && want.kind != DIRECTORY)
        return conflict(i, path, "preexisting directory");
    Fingerprint final = live, working = live;
    if (owned && want.kind == DIRECTORY && want.mode != old.mode)
        final = want;
    if ((remove || final.mode != live.mode) && !mpi_equal(&old, &live))
        return conflict(i, path, "locally modified directory");
    if (faccessat(parent, name, W_OK | X_OK, AT_EACCESS) < 0) {
        sqlite3_stmt *s = mpi_query(
            i, "SELECT 1 FROM ops WHERE substr(path,1,length(%Q)+1)=%Q||'/' LIMIT 1", path, path);
        if (!s)
            return -1;
        int step = sqlite3_step(s);
        sqlite3_finalize(s);
        if (step != SQLITE_ROW && step != SQLITE_DONE)
            return mpi_error(i);
        if (step == SQLITE_ROW) {
            if (!owned)
                return conflict(i, path, "preexisting directory is not writable");
            working.mode |= 0700;
            if (op(i, -1, "chmod", path, live, working) < 0)
                return -1;
        }
    }
    if (remove) {
        if (op(i, 0, "remove", path, working, (Fingerprint){0}) < 0)
            return -1;
        return want.kind ? add_path(i, path, want) : 0;
    }
    if (!owned && want.kind && mpi_exec(i, "UPDATE files SET owned=0 WHERE path=%Q", path) < 0)
        return -1;
    return working.mode != final.mode ? op(i, 3, "chmod", path, working, final) : 0;
}
static int plan_path(Install *i, sqlite3_stmt *s)
{
    const char *path = (const char *)sqlite3_column_text(s, 0);
    Fingerprint old = mpi_columns(s, 1), want = mpi_columns(s, 5), live;
    bool owned = sqlite3_column_int(s, 4);
    char name[NAME_MAX + 1];
    int parent = mpi_parent(i, path, name);
    if (parent < 0 && errno != ENOENT) {
        if (errno != ENOTDIR || changing_parent(i, path) != 1)
            return conflict(i, path, "parent is inaccessible or is not a directory");
    }
    int rc = mpi_inspect(i, parent, name, &live);
    if (rc < 0)
        goto done;
    if (!old.kind && live.kind && !(live.kind == DIRECTORY && want.kind == DIRECTORY)) {
        rc = conflict(i, path, "unmanaged entry");
        goto done;
    }
    if (!live.kind) {
        if (want.kind)
            rc = add_path(i, path, want);
        goto done;
    }
    if (live.kind == DIRECTORY && (!old.kind || old.kind == DIRECTORY)) {
        rc = existing_dir(i, path, parent, name, old, want, live, owned);
        goto done;
    }
    if (old.kind && mpi_equal(&old, &want))
        goto done;
    if (old.kind == DIRECTORY && !owned) {
        if (want.kind)
            rc = conflict(i, path, "preexisting directory");
        goto done;
    }
    if (!mpi_equal(&live, &old)) {
        rc = conflict(i, path, "locally modified");
        goto done;
    }
    if (!want.kind || want.kind == DIRECTORY) {
        rc = op(i, 0, "remove", path, live, (Fingerprint){0});
        if (!rc && want.kind)
            rc = add_path(i, path, want);
    } else
        rc = op(i, 2, "replace", path, live, want);
done:
    if (parent >= 0)
        close(parent);
    return rc;
}
int mpi_plan(Install *i)
{
    sqlite3_stmt *s =
        mpi_query(i, "SELECT p.path,o.kind,o.mode,o.sig,o.owned,f.kind,f.mode,f.sig "
                     "FROM (SELECT path FROM old UNION SELECT path FROM files) p LEFT JOIN old o "
                     "ON o.path=p.path "
                     "LEFT JOIN files f ON f.path=p.path ORDER BY length(p.path) DESC,p.path");
    if (!s)
        return -1;
    int step, rc = 0;
    MpError first = {{0}};
    while ((step = sqlite3_step(s)) == SQLITE_ROW) {
        if (mpi_stop(i) < 0 || (rc = plan_path(i, s)) < 0) {
            rc = -1;
            break;
        }
        if (rc > 0 && !*first.message)
            first = *i->err;
        rc = 0;
    }
    if (!rc && step != SQLITE_DONE)
        rc = mpi_error(i);
    sqlite3_finalize(s);
    if (rc)
        return rc;
    if (*first.message) {
        *i->err = first;
        return 1;
    }
    return mpi_exec(i, "DELETE FROM chunks WHERE path NOT IN (SELECT path FROM ops WHERE phase=2); "
                       "DROP TABLE old;");
}
static int stage_leaf(Install *i, const char *path, const char *temp, int dir,
                      const Fingerprint *want)
{
    sqlite3_stmt *s = mpi_query(i, "SELECT data FROM chunks WHERE path=%Q ORDER BY seq", path);
    if (!s)
        return -1;
    int rc = 0;
    sha256_ctx sha;
    rhash_sha256_init(&sha);
    if (want->kind == LINK) {
        if (sqlite3_step(s) != SQLITE_ROW)
            rc = mp_fail(i->err, "missing symlink target for %s", path);
        else {
            const char *target = (const char *)sqlite3_column_text(s, 0);
            if (!target || strlen(target) != (size_t)sqlite3_column_bytes(s, 0))
                rc = mp_fail(i->err, "invalid symlink target for %s", path);
            else {
                rhash_sha256_update(&sha, (const unsigned char *)target, strlen(target));
                if (symlinkat(target, dir, temp) < 0)
                    rc = mp_syserr(i->err, path);
            }
        }
    } else {
        int fd = openat(dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0)
            rc = mp_syserr(i->err, path);
        else {
            int step;
            while ((step = sqlite3_step(s)) == SQLITE_ROW) {
                if (mpi_stop(i) < 0) {
                    rc = -1;
                    break;
                }
                const unsigned char *bytes = sqlite3_column_blob(s, 0);
                size_t count = sqlite3_column_bytes(s, 0);
                if (mp_write_all(fd, bytes, count) < 0) {
                    rc = mp_syserr(i->err, path);
                    break;
                }
                rhash_sha256_update(&sha, bytes, count);
            }
            if (!rc && step != SQLITE_DONE)
                rc = mpi_error(i);
            if (!rc && (fchmod(fd, want->mode) < 0 || fsync(fd) < 0))
                rc = mp_syserr(i->err, path);
            close(fd);
        }
    }
    char digest[65];
    mp_hash_hex(&sha, digest);
    if (!rc && strcmp(digest, want->sig))
        rc = mp_fail(i->err, "journal content mismatch for %s", path);
    sqlite3_finalize(s);
    return rc;
}
static int apply_one(Install *i, sqlite3_stmt *s, bool recovery)
{
    int id = sqlite3_column_int(s, 0), phase = sqlite3_column_int(s, 1);
    const char *action = (const char *)sqlite3_column_text(s, 2),
               *path = (const char *)sqlite3_column_text(s, 3);
    Fingerprint before = mpi_columns(s, 4), after = mpi_columns(s, 7), live;
    char name[NAME_MAX + 1], temp[100];
    int dir = mpi_parent(i, path, name);
    if (dir < 0) {
        if (recovery && !phase && errno == ENOENT)
            return 0;
        return mp_syserr(i->err, path);
    }
    const char *token = (const char *)sqlite3_column_text(s, 10);
    if (!token || sqlite3_column_bytes(s, 10) != 32 || strspn(token, "0123456789abcdef") != 32) {
        close(dir);
        return mp_fail(i->err, "invalid install journal token");
    }
    snprintf(temp, sizeof temp, ".magpkg-txn-%s-%d", token, id);
    int rc = mpi_inspect(i, dir, name, &live);
    if (rc < 0)
        goto done;
    if (recovery && mpi_equal(&after, &live))
        goto sync;
    if (!mpi_equal(&before, &live)) {
        rc = mp_fail(i->err, "conflict during install at %s", path);
        goto done;
    }
    if (!phase) {
        if (unlinkat(dir, name, before.kind == DIRECTORY ? AT_REMOVEDIR : 0) < 0)
            rc = mp_syserr(i->err, path);
    } else if (after.kind == DIRECTORY) {
        bool add = !strcmp(action, "add");
        const char *working = add ? temp : name;
        if (add && recovery && unlinkat(dir, temp, AT_REMOVEDIR) < 0 && errno != ENOENT) {
            rc = mp_syserr(i->err, temp);
            goto done;
        }
        if (add && mkdirat(dir, temp, 0700) < 0) {
            rc = mp_syserr(i->err, path);
            goto done;
        }
        int fd = openat(dir, working, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0 || fchmod(fd, after.mode) < 0 || fsync(fd) < 0)
            rc = mp_syserr(i->err, path);
        if (fd >= 0)
            close(fd);
        if (!rc && add && syscall(SYS_renameat2, dir, temp, dir, name, RENAME_NOREPLACE) < 0)
            rc = mp_syserr(i->err, path);
    } else {
        if (recovery && unlinkat(dir, temp, 0) < 0 && errno != ENOENT) {
            rc = mp_syserr(i->err, temp);
            goto done;
        }
        rc = stage_leaf(i, path, temp, dir, &after);
        if (!rc &&
            syscall(SYS_renameat2, dir, temp, dir, name, before.kind ? 0 : RENAME_NOREPLACE) < 0)
            rc = mp_syserr(i->err, path);
    }
sync:
    if (!rc && fsync(dir) < 0)
        rc = mp_syserr(i->err, path);
done:
    close(dir);
    return rc;
}
int mpi_apply(Install *i, bool recovery)
{
    /* A phase contains at most one operation per path. Commit progress in
       batches within it. After a crash a completed batch prefix can be
       recognized by its final fingerprints, even if its DB commit was lost. */
    const char *next = "SELECT o.id,o.phase,o.act,o.path,o.kind,o.mode,o.sig,"
                       "o.akind,o.amode,o.asig,(SELECT token FROM txn) FROM ops o "
                       "WHERE done=0 ORDER BY phase,CASE WHEN phase IN(0,3) THEN -length(o.path) "
                       "ELSE length(o.path) END,o.path LIMIT 1";
    for (;;) {
        if (mpi_exec(i, "BEGIN") < 0)
            return -1;
        int batch_phase = -1, rc = 0;
        bool finished = false;
        for (int n = 0; n < 64; n++) {
            if (mpi_stop(i) < 0) {
                rc = -1;
                break;
            }
            sqlite3_stmt *s = mpi_query(i, "%s", next);
            if (!s) {
                rc = -1;
                break;
            }
            int step = sqlite3_step(s);
            if (step != SQLITE_ROW) {
                finished = step == SQLITE_DONE;
                if (!finished)
                    rc = mpi_error(i);
                sqlite3_finalize(s);
                break;
            }
            int id = sqlite3_column_int(s, 0), phase = sqlite3_column_int(s, 1);
            if (batch_phase >= 0 && batch_phase != phase) {
                sqlite3_finalize(s);
                break;
            }
            batch_phase = phase;
            rc = apply_one(i, s, recovery);
            sqlite3_finalize(s);
            if (rc < 0 || (rc = mpi_exec(i, "UPDATE ops SET done=1 WHERE id=%d", id)) < 0)
                break;
        }
        if (rc < 0) {
            sqlite3_exec(i->db, "ROLLBACK", NULL, NULL, NULL);
            return -1;
        }
        if (mpi_exec(i, "COMMIT") < 0)
            return -1;
        if (finished)
            return 0;
    }
}
