#include "internal.h"
#include <dirent.h>
#include <sys/file.h>

static const char hex[] = "0123456789abcdef";
static const char suffix_chars[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

static bool temp_suffix(const char *s)
{
    return strlen(s) == 6 && strspn(s, suffix_chars) == 6;
}

/* 1 means available, 0 means owned, -1 means error. Missing lock files
   are possible in an old or manually recovered store. Writers always create
   their digest lock before creating a unique temporary path. */
static int try_digest_lock(int dir, const char *hash, int *held, MpError *err)
{
    *held = openat(dir, hash, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (*held < 0)
        return errno == ENOENT ? 1 : mp_syserr(err, hash);
    if (flock(*held, LOCK_EX | LOCK_NB) == 0)
        return 1;
    int rc = errno == EWOULDBLOCK ? 0 : mp_syserr(err, hash);
    close(*held);
    *held = -1;
    return rc;
}

static int stopped(const MpCleanOptions *options, MpError *err)
{
    return options->cancel && *options->cancel ? mp_fail(err, "clean cancelled") : 0;
}

/* Older builds used tmp/build-XXXXXX, with no owner in the name. An owner
   holds its package lock from before mkdtemp until after removing the tree.
   Open the candidate first, check for active package locks, then confirm its
   inode. This also covers a writer which finishes while the scan is running. */
static int legacy_idle(int lockdir, const MpCleanOptions *options, MpError *err)
{
    int fd = openat(lockdir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return mp_syserr(err, "open package locks");
    DIR *locks = fdopendir(fd);
    if (!locks) {
        close(fd);
        return mp_syserr(err, "scan package locks");
    }
    int idle = 1;
    while (idle == 1) {
        if (stopped(options, err) < 0) {
            idle = -1;
            break;
        }
        errno = 0;
        struct dirent *e = readdir(locks);
        if (!e) {
            if (errno)
                idle = mp_syserr(err, "scan package locks");
            break;
        }
        if (strlen(e->d_name) != 64 || strspn(e->d_name, hex) != 64)
            continue;
        int held;
        idle = try_digest_lock(fd, e->d_name, &held, err);
        if (held >= 0)
            close(held);
    }
    closedir(locks);
    return idle;
}

static int clean_entry(int dir, int lockdir, const char *path, const char *name, bool tree,
                       const MpCleanOptions *options, MpError *err)
{
    const char *key;
    if (tree) {
        if (strncmp(name, "build-", 6))
            return 0;
        key = name + 6;
    } else {
        if (*name != '.')
            return 0;
        key = name + 1;
    }
    bool legacy = tree && temp_suffix(key);
    int held = -1, pinned = -1, rc = 0;
    struct stat st;
    if (legacy) {
        pinned = openat(dir, name, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (pinned < 0)
            return errno == ENOENT || errno == ENOTDIR ? 0 : mp_syserr(err, path);
        int idle = legacy_idle(lockdir, options, err);
        if (idle <= 0) {
            rc = idle;
            goto done;
        }
    } else {
        if (strspn(key, hex) != 64 || key[64] != (tree ? '-' : '.') || !temp_suffix(key + 65))
            return 0;
        char hash[65];
        memcpy(hash, key, 64);
        hash[64] = 0;
        int available = try_digest_lock(lockdir, hash, &held, err);
        if (available <= 0)
            return available;
    }
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
        if (errno != ENOENT)
            rc = mp_syserr(err, path);
        goto done;
    }
    if (tree ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))
        goto done;
    if (legacy) {
        struct stat original;
        if (fstat(pinned, &original) < 0) {
            rc = mp_syserr(err, path);
            goto done;
        }
        if (original.st_dev != st.st_dev || original.st_ino != st.st_ino)
            goto done;
    }
    if (!options->dry_run) {
        if (tree)
            rc = mp_remove_tree(path, err);
        else if (unlinkat(dir, name, 0) < 0)
            rc = mp_syserr(err, path);
    }
    if (!rc && options->entry)
        options->entry(options->data, path);
done:
    if (held >= 0)
        close(held);
    if (pinned >= 0)
        close(pinned);
    return rc;
}

static int scan(MpStore *store, int root, const char *subdir, const char *locks, bool tree,
                const MpCleanOptions *options, MpError *err)
{
    int lockdir = openat(root, locks, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (lockdir < 0)
        return mp_syserr(err, locks);
    int fd = openat(root, subdir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *dir = fd < 0 ? NULL : fdopendir(fd);
    if (!dir) {
        int rc = mp_syserr(err, subdir);
        if (fd >= 0)
            close(fd);
        close(lockdir);
        return rc;
    }
    int rc = 0;
    while (!rc) {
        if (stopped(options, err) < 0) {
            rc = -1;
            break;
        }
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) {
            if (errno)
                rc = mp_syserr(err, subdir);
            break;
        }
        char path[PATH_MAX];
        rc = mp_pathf(path, err, "%s/%s/%s", store->root, subdir, e->d_name);
        if (!rc)
            rc = clean_entry(fd, lockdir, path, e->d_name, tree, options, err);
    }
    closedir(dir);
    close(lockdir);
    return rc;
}

int mp_store_clean(MpStore *store, const MpCleanOptions *options, MpError *err)
{
    const MpCleanOptions defaults = {0};
    if (!options)
        options = &defaults;
    int root = open(store->root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (root < 0)
        return mp_syserr(err, store->root);
    /* Serialize cleaners, including legacy directory scans. Builders continue
       to coordinate exclusively through the existing per-object locks. */
    int rc;
    if (flock(root, LOCK_EX | LOCK_NB) < 0)
        rc = errno == EWOULDBLOCK ? mp_fail(err, "another clean is in progress")
                                  : mp_syserr(err, store->root);
    else {
        rc = scan(store, root, "tmp", "locks/pkg", true, options, err);
        if (!rc)
            rc = scan(store, root, "pkgs", "locks/pkg", false, options, err);
        if (!rc)
            rc = scan(store, root, "fetch", "locks/fetch", false, options, err);
    }
    close(root);
    return rc;
}
