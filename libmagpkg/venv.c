#include "internal.h"
#include <linux/fs.h>
#include <sys/syscall.h>

static const char format[] = "{\"format\":\"magpkg-venv\",\"version\":1}\n";
static const char launcher[] =
    "#!/bin/sh\n"
    "dir=$(CDPATH= cd -P -- \"$(dirname -- \"$0\")\" && pwd -P) || exit 125\n"
    "exec magpkg venv-run \"$dir\" \"$@\"\n";

int mp_venv_check(const char *dir, MpError *err)
{
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return mp_syserr(err, dir);
    int marker = openat(fd, "venv.json", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    close(fd);
    struct stat st;
    char buf[sizeof format];
    bool valid = marker >= 0 && fstat(marker, &st) == 0 && S_ISREG(st.st_mode) &&
                 read(marker, buf, sizeof buf) == sizeof format - 1 &&
                 !memcmp(format, buf, sizeof format - 1);
    if (marker >= 0)
        close(marker);
    return valid ? 0 : mp_fail(err, "unrecognized environment: %s", dir);
}

static int write_file(const char *dir, const char *name, const char *text, mode_t mode,
                      MpError *err)
{
    char path[PATH_MAX];
    if (mp_pathf(path, err, "%s/%s", dir, name) < 0)
        return -1;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0)
        return mp_syserr(err, path);
    int rc = mp_write_all(fd, text, strlen(text));
    if (!rc)
        rc = fsync(fd);
    if (close(fd) < 0)
        rc = -1;
    return rc < 0 ? mp_syserr(err, path) : 0;
}

int mp_venv(MpStore *store, const MpRecipe *recipe, const char *directory,
            const MpInstallOptions *options, MpError *err)
{
    char dir[PATH_MAX], root[PATH_MAX], stage[PATH_MAX];
    if (!directory || !*directory || mp_pathf(dir, err, "%s", directory) < 0)
        return mp_fail(err, "invalid environment directory");
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/')
        dir[--n] = 0;
    struct stat st;
    if (lstat(dir, &st) == 0) {
        if (mp_venv_check(dir, err) < 0 || mp_pathf(root, err, "%s/rootfs", dir) < 0)
            return -1;
        return mp_install_root(store, recipe, root, options, true, err);
    }
    if (errno != ENOENT)
        return mp_syserr(err, dir);
    if (mp_pathf(stage, err, "%s.new.XXXXXX", dir) < 0)
        return -1;
    if (!mkdtemp(stage))
        return mp_syserr(err, "create environment staging directory");
    int rc = mp_pathf(root, err, "%s/rootfs", stage);
    if (!rc)
        rc = mp_install(store, recipe, root, options, err);
    if (!rc && !(options && options->dry_run)) {
        rc = write_file(stage, "venv.json", format, 0644, err);
        if (!rc)
            rc = write_file(stage, "run", launcher, 0755, err);
        if (!rc && syscall(SYS_renameat2, AT_FDCWD, stage, AT_FDCWD, dir, RENAME_NOREPLACE) == 0)
            return 0;
        if (!rc)
            rc = mp_syserr(err, "publish environment");
    }
    MpError cleanup;
    if (mp_remove_tree(stage, rc ? &cleanup : err) < 0)
        return -1;
    return rc;
}
