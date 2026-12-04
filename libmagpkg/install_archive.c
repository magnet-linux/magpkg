#include "install.h"
#include <archive.h>
#include <archive_entry.h>

static int body(Install *i, const char *path, int seq, const void *bytes, int size)
{
    sqlite3_stmt *s = mpi_query(i, "INSERT INTO chunks VALUES(%Q,%d,?)", path, seq);
    if (!s)
        return -1;
    int rc = sqlite3_bind_blob(s, 1, bytes, size, SQLITE_STATIC);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(s);
    sqlite3_finalize(s);
    return rc == SQLITE_DONE ? 0 : mpi_error(i);
}
static int record(Install *i, struct archive *a, struct archive_entry *e, Package *p)
{
    const char *path = archive_entry_pathname(e);
    if (!path)
        return mp_fail(i->err, "archive has no entry name");
    while (!strncmp(path, "./", 2))
        path += 2;
    char normal[PATH_MAX];
    size_t len = strlen(path);
    while (len && path[len - 1] == '/')
        len--;
    if (!len || (len == 1 && *path == '.'))
        return 0;
    if (len >= sizeof normal)
        return mp_fail(i->err, "archive path too long");
    memcpy(normal, path, len);
    normal[len] = 0;
    path = normal;
    if (!mpi_path_ok(path))
        return mp_fail(i->err, "invalid or reserved installation path: %s", path);
    mode_t type = archive_entry_filetype(e);
    int mode = archive_entry_perm(e) & (type == AE_IFDIR ? 01777 : 0777);
    Fingerprint fp = {.mode = mode};
    sqlite3_stmt *prior =
        mpi_query(i, "SELECT kind,mode,sig,first_owner FROM files WHERE path=%Q", path);
    if (!prior)
        return -1;
    int step = sqlite3_step(prior), rc = 0;
    bool seen = step == SQLITE_ROW;
    if (!seen && step != SQLITE_DONE) {
        rc = mpi_error(i);
        goto done;
    }
    if (archive_entry_hardlink(e)) {
        rc = mp_fail(i->err, "unexpected hardlink in packed artifact: %s", path);
        goto done;
    }
    sha256_ctx sha;
    rhash_sha256_init(&sha);
    if (type == AE_IFREG) {
        fp.kind = REGULAR;
        char bytes[65536];
        int seq = 0;
        la_ssize_t n;
        while ((n = archive_read_data(a, bytes, sizeof bytes)) > 0) {
            if (mpi_stop(i) < 0 || (!seen && body(i, path, seq++, bytes, (int)n) < 0)) {
                rc = -1;
                goto done;
            }
            rhash_sha256_update(&sha, (const unsigned char *)bytes, n);
        }
        if (n < 0) {
            rc = mp_fail(i->err, "%s: %s", path, archive_error_string(a));
            goto done;
        }
        mp_hash_hex(&sha, fp.sig);
    } else if (type == AE_IFLNK) {
        const char *to = archive_entry_symlink(e);
        if (!to || strlen(to) >= PATH_MAX) {
            rc = mp_fail(i->err, "invalid link %s", path);
            goto done;
        }
        fp.kind = LINK;
        fp.mode = 0777;
        rhash_sha256_update(&sha, (const unsigned char *)to, strlen(to));
        mp_hash_hex(&sha, fp.sig);
        if (!seen && body(i, path, 0, to, (int)strlen(to)) < 0) {
            rc = -1;
            goto done;
        }
    } else if (type == AE_IFDIR)
        fp.kind = DIRECTORY;
    else {
        rc = mp_fail(i->err, "unsupported artifact entry: %s", path);
        goto done;
    }
    if (seen) {
        Fingerprint other = mpi_columns(prior, 0);
        if (!mpi_equal(&fp, &other)) {
            rc = mp_fail(i->err, "package conflict at %s: %s and %s (%s)", path,
                         sqlite3_column_text(prior, 3), p->name, p->hash);
            goto done;
        }
    } else if (mpi_exec(i, "INSERT INTO files VALUES(%Q,%d,%d,%Q,1,%Q)", path, fp.kind, fp.mode,
                        fp.sig, p->name) < 0) {
        rc = -1;
        goto done;
    }
    rc = mpi_exec(i, "INSERT OR IGNORE INTO owners VALUES(%Q,%Q)", path, p->hash);
done:
    sqlite3_finalize(prior);
    return rc;
}
static int collect_one(Install *i, MpStore *store, Package *p, bool root, bool *seen)
{
    if (mpi_stop(i) < 0)
        return -1;
    if (seen[p->artifact_index])
        return root ? mpi_exec(i, "UPDATE packages SET root=1 WHERE hash=%Q", p->hash) : 0;
    seen[p->artifact_index] = true;
    if (mpi_exec(i, "INSERT INTO packages VALUES(%Q,%Q,%d)", p->hash, p->name, (int)root) < 0)
        return -1;
    for (size_t k = 0; k < p->run.len; k++)
        if (collect_one(i, store, p->run.items[k], false, seen) < 0)
            return -1;
    char file[PATH_MAX];
    if (mp_store_path(store, PACKAGE, p->hash, file, i->err) < 0)
        return -1;
    struct archive *a = archive_read_new();
    if (!a)
        return mp_fail(i->err, "allocate artifact reader");
    archive_read_support_format_tar(a);
    archive_read_support_filter_zstd(a);
    int rc = 0, status = archive_read_open_filename(a, file, 65536);
    struct archive_entry *e;
    if (status == ARCHIVE_OK) {
        while ((status = archive_read_next_header(a, &e)) == ARCHIVE_OK)
            if (mpi_stop(i) < 0 || record(i, a, e, p) < 0) {
                rc = -1;
                break;
            }
    }
    if (!rc && status != ARCHIVE_EOF)
        rc = mp_fail(i->err, "read %s: %s", file, archive_error_string(a));
    archive_read_free(a);
    return rc;
}
int mpi_collect(Install *i, MpStore *store, const MpRecipe *r)
{
    bool *seen = calloc(r->all.len, sizeof *seen);
    if (!seen && r->all.len)
        return mp_syserr(i->err, "allocate install closure");
    ArchiveLocale scope;
    if (mp_archive_locale(&scope, i->err) < 0) {
        free(seen);
        return -1;
    }
    int rc = mpi_exec(i, "BEGIN");
    for (size_t n = 0; n < r->roots.len && !rc; n++)
        rc = collect_one(i, store, r->roots.items[n], true, seen);
    mp_restore_locale(&scope);
    free(seen);
    return rc < 0 ? -1 : mpi_exec(i, "COMMIT");
}
