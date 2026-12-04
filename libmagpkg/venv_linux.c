#include "internal.h"
#include <linux/mount.h>
#include <linux/openat2.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>

typedef struct {
    char *path;
    bool writable, directory;
    int tree;
} Bind;

typedef struct {
    char env[PATH_MAX], cwd[PATH_MAX];
    int root;
    uid_t uid;
    gid_t gid;
    Bind *bind;
    size_t count;
    char *const *argv;
} Session;

static bool within(const char *path, const char *parent)
{
    size_t n = strlen(parent);
    return !strncmp(path, parent, n) && (path[n] == 0 || path[n] == '/');
}

static int add_bind(Session *s, const char *path, bool writable, bool resolver, MpError *err)
{
    char source[PATH_MAX];
    if (!path || path[0] != '/')
        return mp_fail(err, "mount requires an absolute host path");
    if (!realpath(path, source))
        return mp_syserr(err, path);
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/')
        len--;
    if (!resolver && (strlen(source) != len || strncmp(source, path, len))) {
        // Links below an already mounted host directory are visible inside the
        // guest. Mount their targets too (e.g. an agent socket under /home).
        bool visible_link = false;
        for (size_t i = 0; i < s->count; i++)
            if (s->bind[i].directory && within(path, s->bind[i].path))
                visible_link = true;
        if (!visible_link)
            return mp_fail(err, "use the resolved mount path: %s", source);
    }
    const char *reserved[] = {"/usr",   "/bin", "/sbin", "/lib",
                              "/lib64", "/dev", "/proc", "/.magpkg"};
    if (!strcmp(source, "/") || within(source, s->env) ||
        (!resolver && !strcmp(path, "/etc/resolv.conf") && writable))
        return mp_fail(err, "protected mount path: %s", path);
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; i++)
        if (within(path, reserved[i]) || (!resolver && within(source, reserved[i])))
            return mp_fail(err, "protected mount path: %s", path);
    if (!resolver)
        path = source;
    for (size_t i = 0; i < s->count; i++)
        if (!strcmp(path, s->bind[i].path)) {
            s->bind[i].writable = writable;
            return 0;
        }
    struct stat st;
    if (stat(source, &st) < 0)
        return mp_syserr(err, source);
    Bind *b = &s->bind[s->count++];
    b->path = strdup(path);
    b->writable = writable;
    b->directory = S_ISDIR(st.st_mode);
    b->tree = -1;
    return b->path ? 0 : mp_syserr(err, "allocate mount path");
}

static int bind_order(const void *a, const void *b)
{
    return strcmp(((const Bind *)a)->path, ((const Bind *)b)->path);
}

static int guest_fd(int root, const char *path)
{
    struct open_how how = {.flags = O_PATH | O_CLOEXEC,
                           .resolve = RESOLVE_IN_ROOT | RESOLVE_NO_SYMLINKS};
    return syscall(SYS_openat2, root, path, &how, sizeof how);
}

/* Make mountpoints in the disposable overlay, before attaching any host paths. */
static int mountpoint(int root, const char *path, bool directory)
{
    char name[PATH_MAX];
    strcpy(name, path + 1);
    int dir = dup(root);
    if (dir < 0)
        return -1;
    char *part = name, *slash;
    int rc = 0;
    while ((slash = strchr(part, '/')) != NULL) {
        *slash = 0;
        if (mkdirat(dir, part, 0755) < 0 && errno != EEXIST) {
            rc = -1;
            break;
        }
        int next = openat(dir, part, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(dir);
        dir = next;
        if (dir < 0)
            return -1;
        part = slash + 1;
    }
    if (!rc) {
        struct stat st;
        int found = fstatat(dir, part, &st, AT_SYMLINK_NOFOLLOW);
        if (found == 0 && S_ISLNK(st.st_mode) && !strcmp(path, "/etc/resolv.conf")) {
            // Packages may point this at a resolver service outside the guest.
            // Replace only its transient overlay entry with the host file.
            if (unlinkat(dir, part, 0) < 0) {
                close(dir);
                return -1;
            }
            found = -1;
            errno = ENOENT;
        }
        if (found == 0) {
            if (S_ISLNK(st.st_mode) || directory != S_ISDIR(st.st_mode)) {
                errno = EINVAL;
                rc = -1;
            }
        } else if (errno != ENOENT)
            rc = -1;
        else if (directory)
            rc = mkdirat(dir, part, 0755);
        else {
            int fd = openat(dir, part, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
            rc = fd < 0 ? -1 : close(fd);
        }
    }
    close(dir);
    return rc;
}

static int set_readonly(int fd, bool recursive)
{
    struct mount_attr attr = {.attr_set = MOUNT_ATTR_RDONLY};
    return syscall(SYS_mount_setattr, fd, "", AT_EMPTY_PATH | (recursive ? AT_RECURSIVE : 0), &attr,
                   sizeof attr);
}

static int setup(Session *s, MpError *err)
{
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
        return mp_syserr(err, "make session mounts private");
    for (size_t i = 0; i < s->count; i++) {
        Bind *b = &s->bind[i];
        struct open_how how = {.flags = O_PATH | O_CLOEXEC, .resolve = RESOLVE_NO_MAGICLINKS};
        if (strcmp(b->path, "/etc/resolv.conf"))
            how.resolve |= RESOLVE_NO_SYMLINKS;
        int source = syscall(SYS_openat2, AT_FDCWD, b->path, &how, sizeof how);
        if (source < 0)
            return mp_syserr(err, b->path);
        b->tree = syscall(SYS_open_tree, source, "",
                          AT_EMPTY_PATH | OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC |
                              (b->directory ? AT_RECURSIVE : 0));
        close(source);
        if (b->tree < 0 || (!b->writable && set_readonly(b->tree, b->directory) < 0))
            return mp_syserr(err, b->path);
    }
    char installed[PATH_MAX];
    struct stat leased, current;
    if (mp_pathf(installed, err, "%s/rootfs", s->env) < 0)
        return -1;
    int local = open(installed, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (local < 0 || fstat(local, &current) < 0 || fstat(s->root, &leased) < 0)
        return mp_syserr(err, installed);
    if (current.st_dev != leased.st_dev || current.st_ino != leased.st_ino)
        return mp_fail(err, "environment root was replaced");
    // Cover the host environment directory only in this private namespace.
    if (mount("tmpfs", s->env, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0700") < 0 ||
        chdir(s->env) < 0 || mkdir("upper", 0700) < 0 || mkdir("work", 0700) < 0 ||
        mkdir("guest", 0700) < 0)
        return mp_syserr(err, "prepare session mountpoints");
    char opts[160];
    snprintf(opts, sizeof opts, "userxattr,lowerdir=/proc/self/fd/%d,upperdir=upper,workdir=work",
             local);
    if (mount("overlay", "guest", "overlay", MS_NOSUID | MS_NODEV, opts) < 0 || chdir("guest") < 0)
        return mp_syserr(err, "mount environment overlay");
    close(local);
    int root = open(".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (root < 0)
        return mp_syserr(err, "open guest root");
    for (size_t i = 0; i < s->count; i++)
        if (mountpoint(root, s->bind[i].path, s->bind[i].directory) < 0)
            return mp_syserr(err, s->bind[i].path);
    if (mountpoint(root, "/dev", true) < 0 || mountpoint(root, "/proc", true) < 0 ||
        mount("tmpfs", "dev", "tmpfs", MS_NOSUID | MS_NOEXEC, "mode=0755") < 0)
        return mp_syserr(err, "prepare guest devices");
    const char *devices[] = {"null", "zero", "random", "urandom", "full", "tty"};
    for (size_t i = 0; i < sizeof devices / sizeof *devices; i++) {
        char path[48];
        snprintf(path, sizeof path, "/dev/%s", devices[i]);
        if (mountpoint(root, path, false) < 0 || mount(path, path + 1, NULL, MS_BIND, NULL) < 0)
            return mp_syserr(err, path);
    }
    if (mkdir("dev/pts", 0755) < 0 ||
        mount("devpts", "dev/pts", "devpts", MS_NOSUID | MS_NOEXEC,
              "newinstance,ptmxmode=0666,mode=0620") < 0 ||
        symlink("pts/ptmx", "dev/ptmx") < 0 || symlink("/proc/self/fd", "dev/fd") < 0 ||
        symlink("fd/0", "dev/stdin") < 0 || symlink("fd/1", "dev/stdout") < 0 ||
        symlink("fd/2", "dev/stderr") < 0 ||
        mount("proc", "proc", "proc", MS_RDONLY | MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL) < 0)
        return mp_syserr(err, "mount guest terminal or proc");
    bool mask = false;
    for (size_t i = 0; i < s->count; i++) {
        Bind *b = &s->bind[i];
        int target = guest_fd(root, b->path);
        if (target < 0 || syscall(SYS_move_mount, b->tree, "", target, "",
                                  MOVE_MOUNT_F_EMPTY_PATH | MOVE_MOUNT_T_EMPTY_PATH) < 0)
            return mp_syserr(err, b->path);
        close(target);
        close(b->tree);
        if (b->directory && within(s->env, b->path))
            mask = true;
    }
    if (mask) {
        int target = guest_fd(root, s->env);
        char path[64];
        snprintf(path, sizeof path, "/proc/self/fd/%d", target);
        if (target < 0 || mount("tmpfs", path, "tmpfs",
                                MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, "mode=000") < 0)
            return mp_syserr(err, "mask host environment");
        close(target);
    }
    if (set_readonly(root, false) < 0 || syscall(SYS_pivot_root, ".", ".") < 0 ||
        umount2(".", MNT_DETACH) < 0 || chdir(s->cwd) < 0)
        return mp_syserr(err, "enter guest filesystem");
    close(root);
    return 0;
}

/* Forward signals delivered directly to the launcher. A separate PID 1 keeps
   the command's normal signal semantics and reaps any orphaned descendants. */
static const int monitored[] = {SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGCHLD};
static void caught(int signo) { (void)signo; }

static int supervise(pid_t child, const sigset_t *signals, bool reap_orphans)
{
    for (;;) {
        int status;
        pid_t got;
        while ((got = waitpid(reap_orphans ? -1 : child, &status, WNOHANG)) > 0)
            if (got == child)
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        if (got < 0 && errno != EINTR)
            return 125;
        int sig = sigwaitinfo(signals, NULL);
        if (sig > 0 && sig != SIGCHLD)
            kill(child, sig);
        else if (sig < 0 && errno != EINTR)
            return 125;
    }
}

typedef struct {
    Session *session;
    sigset_t signals, original;
} Child;

static int enter(void *argument)
{
    Child *c = argument;
    Session *s = c->session;
    MpError err = {0};
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0 || mp_namespace_ids(s->uid, s->gid, false) < 0 ||
        setup(s, &err) < 0) {
        fprintf(stderr, "magpkg: %s\n", err.message[0] ? err.message : strerror(errno));
        return 125;
    }
    if (syscall(SYS_close_range, 3U, ~0U, 0) < 0 || mp_drop_capabilities() < 0) {
        perror("magpkg: isolate session");
        return 125;
    }
    pid_t pid = fork();
    if (pid < 0) {
        perror("magpkg: fork command");
        return 125;
    }
    if (pid)
        return supervise(pid, &c->signals, true);
    for (size_t i = 0; i < sizeof monitored / sizeof *monitored; i++)
        signal(monitored[i], SIG_DFL);
    sigprocmask(SIG_SETMASK, &c->original, NULL);
    if (setenv("PATH", "/usr/bin:/bin:/usr/sbin:/sbin", 1) < 0 || setenv("SHELL", "/bin/sh", 1) < 0)
        return 125;
    char *shell[] = {"/bin/sh", "-i", NULL};
    char *const *argv = s->argv && s->argv[0] ? s->argv : shell;
    execvp(argv[0], argv);
    int status = errno == ENOENT ? 127 : 126;
    perror(argv[0]);
    return status;
}

static int launch(Session *session, MpError *err)
{
    Child c = {.session = session};
    sigemptyset(&c.signals);
    struct sigaction old[sizeof monitored / sizeof *monitored], action = {.sa_handler = caught};
    for (size_t i = 0; i < sizeof monitored / sizeof *monitored; i++)
        sigaddset(&c.signals, monitored[i]);
    sigprocmask(SIG_BLOCK, &c.signals, &c.original);
    for (size_t i = 0; i < sizeof monitored / sizeof *monitored; i++)
        sigaction(monitored[i], &action, &old[i]);
    size_t size = 1024 * 1024;
    void *stack = malloc(size);
    pid_t pid = stack ? clone(enter, (char *)stack + size,
                              CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | SIGCHLD, &c)
                      : -1;
    int rc = pid < 0 ? mp_syserr(err, "create venv namespaces") : supervise(pid, &c.signals, false);
    free(stack);
    for (size_t i = 0; i < sizeof monitored / sizeof *monitored; i++)
        sigaction(monitored[i], &old[i], NULL);
    sigprocmask(SIG_SETMASK, &c.original, NULL);
    return rc;
}

int mp_venv_run(const char *directory, const MpVenvMount *mounts, size_t count, char *const argv[],
                MpError *err)
{
    Session s = {.argv = argv, .root = -1, .uid = getuid(), .gid = getgid()};
    char root[PATH_MAX];
    if (mp_venv_check(directory, err) < 0)
        return -1;
    if (!realpath(directory, s.env) || !getcwd(s.cwd, sizeof s.cwd))
        return mp_syserr(err, "resolve environment or working directory");
    if (mp_pathf(root, err, "%s/rootfs", s.env) < 0)
        return -1;
    s.root = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (s.root < 0)
        return mp_syserr(err, root);
    int rc = -1;
    if (flock(s.root, LOCK_SH | LOCK_NB) < 0) {
        mp_fail(err, "environment is being updated: %s", directory);
        goto done;
    }
    struct stat st;
    if (fstatat(s.root, ".magpkg/journal", &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
        mp_fail(err, "interrupted install: rerun magpkg venv to recover");
        goto done;
    }
    if ((count && !mounts) || count > SIZE_MAX / sizeof *s.bind - 3) {
        mp_fail(err, "invalid venv mount list");
        goto done;
    }
    s.bind = calloc(count + 3, sizeof *s.bind);
    if (!s.bind) {
        mp_syserr(err, "allocate mount list");
        goto done;
    }
    if (add_bind(&s, "/home", true, false, err) < 0 || add_bind(&s, "/tmp", true, false, err) < 0)
        goto done;
    for (size_t i = 0; i < count; i++)
        if (add_bind(&s, mounts[i].path, mounts[i].writable, false, err) < 0)
            goto done;
    char resolver[PATH_MAX];
    if (realpath("/etc/resolv.conf", resolver)) {
        const char *dest = "/etc/resolv.conf";
        for (size_t i = 0; i < s.count; i++)
            if (!strcmp(s.bind[i].path, "/etc"))
                dest = resolver;
        if (add_bind(&s, dest, false, true, err) < 0)
            goto done;
    } else if (errno != ENOENT) {
        mp_syserr(err, "/etc/resolv.conf");
        goto done;
    }
    bool visible = false;
    for (size_t i = 0; i < s.count; i++)
        if (s.bind[i].directory && within(s.cwd, s.bind[i].path))
            visible = true;
    if (!visible || within(s.cwd, s.env)) {
        if (within(s.cwd, s.env))
            mp_fail(err, "the environment directory is masked: %s", s.cwd);
        else
            mp_fail(err, "current directory is outside the venv; use --ro or --rw %s", s.cwd);
        goto done;
    }
    qsort(s.bind, s.count, sizeof *s.bind, bind_order);
    rc = launch(&s, err);
done:
    for (size_t i = 0; i < s.count; i++)
        free(s.bind[i].path);
    free(s.bind);
    close(s.root);
    return rc;
}
