#include "install.h"
#include <archive.h>
#include <archive_entry.h>
#include <inttypes.h>
#include <linux/fs.h>
#include <sys/syscall.h>

static int archive_error(Install *i, struct archive *a, const char *path)
{
    const char *message = archive_error_string(a);
    return mp_fail(i->err, "export %s: %s", path, message ? message : "archive write failed");
}

static int write_body(Install *i, struct archive *a, sqlite3_stmt *chunks, const char *path)
{
    if (sqlite3_bind_text(chunks, 1, path, -1, SQLITE_TRANSIENT) != SQLITE_OK)
        return mpi_error(i);
    int step;
    while ((step = sqlite3_step(chunks)) == SQLITE_ROW) {
        if (mpi_stop(i) < 0)
            return -1;
        const void *data = sqlite3_column_blob(chunks, 0);
        int size = sqlite3_column_bytes(chunks, 0);
        if (archive_write_data(a, data, size) != size)
            return archive_error(i, a, path);
    }
    if (step != SQLITE_DONE)
        return mpi_error(i);
    sqlite3_reset(chunks);
    return 0;
}

static int write_entries(Install *i, struct archive *a)
{
    sqlite3_stmt *files = mpi_query(i,
        "SELECT path,kind,mode,"
        "CASE WHEN kind=%d THEN (SELECT sum(length(data)) FROM chunks WHERE path=files.path) END,"
        "CASE WHEN kind=%d THEN (SELECT data FROM chunks WHERE path=files.path AND seq=0) END "
        "FROM files ORDER BY path", REGULAR, LINK);
    sqlite3_stmt *chunks = mpi_query(i, "SELECT data FROM chunks WHERE path=?1 ORDER BY seq");
    struct archive_entry *entry = archive_entry_new();
    int rc = 0, step;
    if (!files || !chunks || !entry) {
        rc = entry ? -1 : mp_fail(i->err, "allocate export entry");
        goto done;
    }
    while ((step = sqlite3_step(files)) == SQLITE_ROW) {
        if ((rc = mpi_stop(i)) < 0)
            break;
        const char *path = (const char *)sqlite3_column_text(files, 0);
        int kind = sqlite3_column_int(files, 1);
        archive_entry_clear(entry);
        archive_entry_set_pathname(entry, path);
        archive_entry_set_filetype(entry, kind == DIRECTORY ? AE_IFDIR : kind == LINK ? AE_IFLNK : AE_IFREG);
        archive_entry_set_perm(entry, sqlite3_column_int(files, 2));
        archive_entry_set_size(entry, sqlite3_column_int64(files, 3));
        archive_entry_set_mtime(entry, 0, 0);
        if (kind == LINK)
            archive_entry_set_symlink(entry, (const char *)sqlite3_column_text(files, 4));
        if (archive_write_header(a, entry) != ARCHIVE_OK) {
            rc = archive_error(i, a, path);
            break;
        }
        if (kind == REGULAR && (rc = write_body(i, a, chunks, path)) < 0)
            break;
    }
    if (!rc && step != SQLITE_DONE)
        rc = mpi_error(i);
done:
    archive_entry_free(entry);
    sqlite3_finalize(chunks);
    sqlite3_finalize(files);
    return rc;
}

static int write_tar(Install *i, MpExportFormat format, int fd)
{
    ArchiveLocale scope;
    if (mp_archive_locale(&scope, i->err) < 0)
        return -1;
    struct archive *a = archive_write_new();
    int rc = -1;
    if (!a)
        mp_fail(i->err, "allocate export writer");
    else if (archive_write_set_format_pax_restricted(a) != ARCHIVE_OK ||
             (format == MP_EXPORT_ZSTD && archive_write_add_filter_zstd(a) != ARCHIVE_OK) ||
             (format == MP_EXPORT_GZIP && (archive_write_add_filter_gzip(a) != ARCHIVE_OK ||
                 archive_write_set_filter_option(a, "gzip", "timestamp", NULL) != ARCHIVE_OK)) ||
             archive_write_set_bytes_in_last_block(a, 1) != ARCHIVE_OK ||
             archive_write_open_fd(a, fd) != ARCHIVE_OK)
        archive_error(i, a, "archive");
    else if (write_entries(i, a) == 0 && mpi_stop(i) == 0)
        rc = archive_write_close(a) == ARCHIVE_OK ? 0 : archive_error(i, a, "archive");
    if (a && rc < 0)
        archive_write_fail(a);
    archive_write_free(a);
    mp_restore_locale(&scope);
    return rc;
}

int mp_export(MpStore *store, const MpRecipe *recipe, const char *output, MpExportFormat format,
              const MpBuildOptions *options, MpError *err)
{
    if (!output || !*output || format < MP_EXPORT_TAR || format > MP_EXPORT_ZSTD)
        return mp_fail(err, "invalid export destination or format");
    MpInstallOptions io = {.build.parallelism = 1};
    if (options)
        io.build = *options;
    io.build.recipe_stdout_to_stderr = 1;
    Install i = {.options = &io, .err = err, .root = -1, .meta = -1};
    int dir = -1, fd = -1, rc = -1;
    const char *name = output;
    char temporary[48] = "";
    if (strcmp(output, "-")) {
        const char *slash = strrchr(output, '/');
        char parent[PATH_MAX];
        if (slash) {
            if (mp_pathf(parent, err, "%.*s", (int)(slash - output + 1), output) < 0)
                return -1;
            name = slash + 1;
        }
        if (!*name)
            return mp_fail(err, "export requires an output filename");
        dir = open(slash ? parent : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir < 0)
            return mp_syserr(err, output);
        struct stat st;
        if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            mp_fail(err, "export destination already exists: %s", output);
            goto done;
        }
        if (errno != ENOENT) {
            mp_syserr(err, output);
            goto done;
        }
    }
    if (mpi_prepare_closure(&i, store, recipe) < 0)
        goto done;
    if (dir < 0) {
        rc = write_tar(&i, format, STDOUT_FILENO);
        goto done;
    }
    uint64_t nonce;
    sqlite3_randomness(sizeof nonce, &nonce);
    snprintf(temporary, sizeof temporary, ".magpkg-export-%016" PRIx64, nonce);
    fd = openat(dir, temporary, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0666);
    if (fd < 0) {
        temporary[0] = 0;
        mp_syserr(err, output);
        goto done;
    }
    if (write_tar(&i, format, fd) < 0)
        goto done;
    if (fsync(fd) < 0) {
        mp_syserr(err, output);
        goto done;
    }
    int closed = close(fd);
    fd = -1;
    if (closed < 0) {
        mp_syserr(err, output);
        goto done;
    }
    if (mpi_stop(&i) < 0)
        goto done;
    if (syscall(SYS_renameat2, dir, temporary, dir, name, RENAME_NOREPLACE) < 0) {
        mp_syserr(err, output);
        goto done;
    }
    temporary[0] = 0;
    rc = fsync(dir) == 0 ? 0 : mp_syserr(err, "sync export directory");
done:
    if (fd >= 0)
        close(fd);
    if (*temporary)
        unlinkat(dir, temporary, 0);
    if (dir >= 0)
        close(dir);
    sqlite3_close(i.db);
    return rc;
}
