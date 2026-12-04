#include "internal.h"
#include <archive.h>
#include <archive_entry.h>
#include <fts.h>

/* PAX paths are UTF-8. Keep libarchive's conversions independent of the
   embedding application's locale, including when its locale is plain C. */
int mp_archive_locale(ArchiveLocale *scope, MpError *err)
{
    scope->utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    if (!scope->utf8) {
        /* A minimal system can still process ASCII archives in its own locale. */
        return errno == ENOENT ? 0 : mp_syserr(err, "create archive locale");
    }
    scope->previous = uselocale(scope->utf8);
    if (!scope->previous) {
        freelocale(scope->utf8);
        return mp_syserr(err, "select archive locale");
    }
    return 0;
}
void mp_restore_locale(ArchiveLocale *scope)
{
    if (scope->utf8) {
        uselocale(scope->previous);
        freelocale(scope->utf8);
    }
}
static int archive_err(MpError *err, struct archive *a, const char *path)
{
    const char *s = archive_error_string(a);
    return mp_fail(err, "%s: %s", path, s ? s : "archive error");
}
/* Validate the same path spelling that will be passed to the disk writer. */
static int archive_path(const char *raw, char path[PATH_MAX], MpError *err)
{
    if (!raw || raw[0] == '/')
        return mp_fail(err, "expected a relative archive path");
    size_t used = 0;
    while (*raw) {
        raw += strspn(raw, "/");
        size_t n = strcspn(raw, "/");
        if (!n)
            break;
        if (n == 2 && !memcmp(raw, "..", 2))
            return mp_fail(err, "parent component in archive path");
        if (n != 1 || *raw != '.') {
            if (used + n + 1 >= PATH_MAX)
                return mp_fail(err, "archive path too long");
            if (used)
                path[used++] = '/';
            memcpy(path + used, raw, n);
            used += n;
        }
        raw += n;
    }
    path[used] = 0;
    return 0;
}
static bool reserved(const char *name)
{
    size_t n = strcspn(name, "/");
    const char *names[] = {"out", "fetch", "store", "build", "dev", "proc", "tmp"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (strlen(names[i]) == n && !strncmp(names[i], name, n))
            return true;
    return false;
}
/* libarchive's secure extraction flags apply to paths relative to cwd.
   The library is single-threaded. Restore the caller's cwd on every exit. */
int mp_unpack(const char *file, const char *dest, bool build_root, Build *b)
{
    int cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (cwd < 0)
        return mp_syserr(b->err, "save cwd");
    int dir = open(dest, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) {
        close(cwd);
        return mp_syserr(b->err, dest);
    }
    ArchiveLocale scope;
    if (mp_archive_locale(&scope, b->err) < 0) {
        close(cwd);
        close(dir);
        return -1;
    }
    struct archive *a = archive_read_new(), *disk = archive_write_disk_new();
    int rc = -1;
    if (!a || !disk) {
        mp_fail(b->err, "allocate archive reader");
        goto done;
    }
    archive_read_support_format_tar(a);
    archive_read_support_filter_bzip2(a);
    archive_read_support_filter_gzip(a);
    archive_read_support_filter_xz(a);
    archive_read_support_filter_zstd(a);
    if (archive_read_open_filename(a, file, 65536) != ARCHIVE_OK) {
        archive_err(b->err, a, file);
        goto done;
    }
    if (fchdir(dir) < 0) {
        mp_syserr(b->err, dest);
        goto done;
    }
    archive_write_disk_set_options(
        disk, ARCHIVE_EXTRACT_SECURE_SYMLINKS | ARCHIVE_EXTRACT_SECURE_NODOTDOT |
                  ARCHIVE_EXTRACT_SECURE_NOABSOLUTEPATHS | ARCHIVE_EXTRACT_PERM | ARCHIVE_EXTRACT_TIME);
    struct archive_entry *e;
    int result;
    while ((result = archive_read_next_header(a, &e)) == ARCHIVE_OK) {
        if (mp_cancelled(b) < 0)
            goto done;
        char path[PATH_MAX], target[PATH_MAX];
        const char *link = archive_entry_hardlink(e);
        mode_t type = archive_entry_filetype(e);
        if (archive_path(archive_entry_pathname(e), path, b->err) < 0)
            goto done;
        if (!*path)
            continue;
        archive_entry_copy_pathname(e, path);
        if (link) {
            if (archive_path(link, target, b->err) < 0)
                goto done;
            if (!*target) {
                mp_fail(b->err, "empty hardlink target");
                goto done;
            }
            archive_entry_copy_hardlink(e, target);
            link = target;
        }
        if (build_root && (reserved(path) || (link && reserved(link)))) {
            if (type == AE_IFDIR && !link)
                continue;
            mp_fail(b->err, "dependency occupies reserved build path %s", path);
            goto done;
        }
        if (!link && type != AE_IFDIR && type != AE_IFREG && type != AE_IFLNK) {
            mp_fail(b->err, "unsupported archive entry %s", path);
            goto done;
        }
        mode_t mode = archive_entry_perm(e) & (type == AE_IFDIR ? 01777 : 0777);
        archive_entry_set_perm(e, type == AE_IFDIR ? mode | 0700 : mode);
        if (archive_write_header(disk, e) != ARCHIVE_OK) {
            archive_err(b->err, disk, path);
            goto done;
        }
        const void *buf;
        size_t n;
        la_int64_t offset;
        while ((result = archive_read_data_block(a, &buf, &n, &offset)) == ARCHIVE_OK) {
            if (mp_cancelled(b) < 0)
                goto done;
            if (archive_write_data_block(disk, buf, n, offset) != ARCHIVE_OK) {
                archive_err(b->err, disk, path);
                goto done;
            }
        }
        if (result != ARCHIVE_EOF) {
            archive_err(b->err, a, file);
            goto done;
        }
        if (archive_write_finish_entry(disk) != ARCHIVE_OK) {
            archive_err(b->err, disk, path);
            goto done;
        }
    }
    if (result != ARCHIVE_EOF) {
        archive_err(b->err, a, file);
        goto done;
    }
    if (archive_write_close(disk) != ARCHIVE_OK) {
        archive_err(b->err, disk, dest);
        goto done;
    }
    rc = 0;
done:
    archive_write_free(disk);
    archive_read_free(a);
    mp_restore_locale(&scope);
    if (fchdir(cwd) < 0)
        rc = mp_syserr(b->err, "restore cwd");
    close(dir);
    close(cwd);
    return rc;
}
static int by_name(const FTSENT **a, const FTSENT **b)
{
    return strcmp((*a)->fts_name, (*b)->fts_name);
}
static int write_entry(struct archive *a, FTSENT *ent, const char *relative, Build *b)
{
    if (ent->fts_info != FTS_D && ent->fts_info != FTS_F && ent->fts_info != FTS_SL &&
        ent->fts_info != FTS_SLNONE)
        return mp_fail(b->err, "unsupported output entry %s", relative);
    struct archive_entry *e = archive_entry_new();
    if (!e)
        return mp_fail(b->err, "allocate archive entry");
    char target[PATH_MAX];
    int fd = -1, rc = -1;
    archive_entry_set_pathname(e, relative);
    mode_t permissions = ent->fts_info == FTS_D ? 01777 : 0777;
    archive_entry_set_mode(e, ent->fts_statp->st_mode & (S_IFMT | permissions));
    archive_entry_set_mtime(e, 0, 0);
    if (ent->fts_info == FTS_F) {
        fd = open(ent->fts_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            mp_syserr(b->err, ent->fts_path);
            goto done;
        }
        archive_entry_set_size(e, ent->fts_statp->st_size);
    } else if (S_ISLNK(ent->fts_statp->st_mode)) {
        ssize_t n = readlink(ent->fts_path, target, sizeof target);
        if (n < 0 || n == (ssize_t)sizeof target) {
            mp_fail(b->err, "read symlink %s", relative);
            goto done;
        }
        target[n] = 0;
        archive_entry_set_symlink(e, target);
    }
    if (archive_write_header(a, e) != ARCHIVE_OK) {
        archive_err(b->err, a, relative);
        goto done;
    }
    if (fd >= 0) {
        char buf[65536];
        ssize_t n;
        while ((n = read(fd, buf, sizeof buf)) > 0) {
            if (mp_cancelled(b) < 0)
                goto done;
            if (archive_write_data(a, buf, (size_t)n) != n) {
                archive_err(b->err, a, relative);
                goto done;
            }
        }
        if (n < 0) {
            mp_syserr(b->err, relative);
            goto done;
        }
    }
    rc = 0;
done:
    if (fd >= 0)
        close(fd);
    archive_entry_free(e);
    return rc;
}
int mp_pack(const char *dir, int fd, Build *b)
{
    char *paths[] = {(char *)dir, NULL};
    FTS *tree = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, by_name);
    if (!tree)
        return mp_syserr(b->err, dir);
    int rc = -1;
    ArchiveLocale scope;
    if (mp_archive_locale(&scope, b->err) < 0) {
        fts_close(tree);
        return -1;
    }
    struct archive *a = archive_write_new();
    if (!a) {
        mp_fail(b->err, "allocate archive writer");
        goto done;
    }
    if (archive_write_set_format_pax_restricted(a) != ARCHIVE_OK ||
        archive_write_add_filter_zstd(a) != ARCHIVE_OK ||
        archive_write_open_fd(a, fd) != ARCHIVE_OK) {
        archive_err(b->err, a, dir);
        goto done;
    }
    for (;;) {
        errno = 0;
        FTSENT *ent = fts_read(tree);
        if (!ent) {
            if (errno) {
                mp_syserr(b->err, dir);
                goto done;
            }
            break;
        }
        if (mp_cancelled(b) < 0)
            goto done;
        if (ent->fts_info == FTS_DP)
            continue;
        if (ent->fts_level == 0) {
            if (ent->fts_info != FTS_D) {
                mp_fail(b->err, "build output must be a directory");
                goto done;
            }
            continue;
        }
        if (write_entry(a, ent, ent->fts_path + strlen(dir) + 1, b) < 0)
            goto done;
    }
    if (archive_write_close(a) != ARCHIVE_OK) {
        archive_err(b->err, a, dir);
        goto done;
    }
    rc = 0;
done:
    archive_write_free(a);
    mp_restore_locale(&scope);
    fts_close(tree);
    return rc;
}
