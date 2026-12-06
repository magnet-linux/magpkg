#include "internal.h"
#include <sched.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <linux/capability.h>
#include <linux/securebits.h>

typedef struct {
    const char *root;
    const char *interpreter;
    int child_socket;
    uid_t uid;
    gid_t gid;
    unsigned parallelism;
    bool stdout_to_stderr;
} Runner;
static int child_error(const char *action)
{
    int e = errno;
    char msg[400];
    snprintf(msg, sizeof msg, "%s: %s", action, strerror(e));
    send(3, msg, strlen(msg), MSG_NOSIGNAL);
    return 125;
}
static int proc_write(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    int rc = mp_write_all(fd, text, strlen(text));
    int saved = errno;
    close(fd);
    errno = saved;
    return rc;
}
int mp_namespace_ids(uid_t uid, gid_t gid, bool root_user)
{
    char text[80];
    snprintf(text, sizeof text, "%u %u 1\n", root_user ? 0 : (unsigned)uid, (unsigned)uid);
    if (proc_write("/proc/self/uid_map", text) < 0)
        return -1;
    if (proc_write("/proc/self/setgroups", "deny") < 0)
        return -1;
    snprintf(text, sizeof text, "%u %u 1\n", root_user ? 0 : (unsigned)gid, (unsigned)gid);
    return proc_write("/proc/self/gid_map", text) < 0 ? child_error("write gid_map") : 0;
}
int mp_drop_capabilities(void)
{
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
        return -1;
    struct __user_cap_header_struct hdr = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct caps[2] = {{0}};
    /* UID 0 in this namespace must not regain capabilities on exec. */
    if (prctl(PR_SET_SECUREBITS, SECBIT_NOROOT | SECBIT_NOROOT_LOCKED) < 0 ||
        syscall(SYS_capset, &hdr, caps) < 0)
        return -1;
    return 0;
}
static int setup_root(const char *root)
{
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
        return child_error("make mounts private");
    if (mount(root, root, NULL, MS_BIND, NULL) < 0 || chdir(root) < 0)
        return child_error("mount build root");
    if (mount("tmpfs", "dev", "tmpfs", MS_NOSUID | MS_NOEXEC, "mode=0755") < 0)
        return child_error("mount /dev");
    const char *devices[] = {"null", "zero", "urandom", "random", "full"};
    for (size_t i = 0; i < sizeof devices / sizeof *devices; i++) {
        char name[32];
        snprintf(name, sizeof name, "/dev/%s", devices[i]);
        int fd = open(name + 1, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        if (fd < 0)
            return child_error("create device mountpoint");
        close(fd);
        if (mount(name, name + 1, NULL, MS_BIND, NULL) < 0)
            return child_error(name);
    }
    if (symlink("/proc/self/fd", "dev/fd") < 0 || symlink("fd/0", "dev/stdin") < 0 ||
        symlink("fd/1", "dev/stdout") < 0 || symlink("fd/2", "dev/stderr") < 0)
        return child_error("create /dev links");
    if (mount("proc", "proc", "proc", MS_RDONLY | MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL) < 0)
        return child_error("mount /proc");
    if (syscall(SYS_pivot_root, ".", ".") < 0 || umount2(".", MNT_DETACH) < 0 ||
        chdir("/build") < 0)
        return child_error("switch to build root");
    return 0;
}
static int child(void *arg)
{
    Runner *r = arg;
    if (r->child_socket != 3 && dup3(r->child_socket, 3, O_CLOEXEC) < 0)
        return 125;
    if (syscall(SYS_close_range, 4U, UINT_MAX, 0) < 0)
        return child_error("close inherited descriptors");
    if (r->stdout_to_stderr && dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
        return child_error("redirect recipe output");
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0)
        return child_error("set parent death signal");
    char go;
    if (send(3, "R", 1, MSG_NOSIGNAL) != 1 || recv(3, &go, 1, 0) != 1)
        return 125;
    if (setsid() < 0)
        return child_error("create runner session");
    umask(022);
    if (mp_namespace_ids(r->uid, r->gid, true) < 0)
        return child_error("map namespace ids");
    if (setup_root(r->root))
        return 125;
    if (mp_drop_capabilities() < 0)
        return child_error("drop capabilities");
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    char jobs[64];
    snprintf(jobs, sizeof jobs, "BUILD_PARALLELISM=%u", r->parallelism);
    char *env[] = {"HOME=/build",
                   "SHELL=/bin/sh",
                   "CONFIG_SHELL=/bin/sh",
                   "PATH=/usr/bin:/bin:/store/bin:/store/sbin:/usr/sbin:/sbin",
                   jobs,
                   NULL};
    /* Zero has argv access before a shell or environment library exists. */
    char *argv[] = {(char *)r->interpreter, "/tmp/.magpkg-build-script",
                    !strcmp(r->interpreter, "/bin/zero") ? strchr(jobs, '=') + 1 : NULL, NULL};
    execve(argv[0], argv, env);
    return child_error(r->interpreter);
}
int mp_run_script(const char *root, const char *script, Build *b)
{
    char path[PATH_MAX];
    if (mp_pathf(path, b->err, "%s/tmp/.magpkg-build-script", root) < 0)
        return -1;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0500);
    if (fd < 0)
        return mp_syserr(b->err, path);
    const char *interpreter = "/bin/sh";
    if (!strncmp(script, "#!/bin/zero\n", 12)) {
        interpreter = "/bin/zero";
        script += 12; /* The Zero reader accepts semicolon comments only. */
    } else if (!strncmp(script, "#!/bin/lisp\n", 12))
        interpreter = "/bin/lisp";
    int rc = mp_write_all(fd, script, strlen(script));
    if (close(fd) < 0 || rc < 0)
        return mp_syserr(b->err, path);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) < 0)
        return mp_syserr(b->err, "runner socketpair");
    size_t size = 1024 * 1024;
    char *stack = malloc(size);
    if (!stack) {
        close(pair[0]);
        close(pair[1]);
        return mp_syserr(b->err, "runner stack");
    }
    Runner r = {root, interpreter, pair[1], getuid(), getgid(),
                b->options->parallelism ? b->options->parallelism : 1, b->options->recipe_stdout_to_stderr};
    pid_t pid = clone(child, stack + size,
                      CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET | CLONE_NEWIPC |
                          CLONE_NEWUTS | SIGCHLD,
                      &r);
    close(pair[1]);
    free(stack);
    if (pid < 0) {
        close(pair[0]);
        return mp_syserr(b->err, "create build namespaces");
    }
    char msg[400];
    ssize_t n;
    do {
        n = recv(pair[0], msg, sizeof msg - 1, 0);
    } while (n < 0 && errno == EINTR && !mp_cancelled(b));
    if (n == 1 && *msg == 'R') {
        if (send(pair[0], "G", 1, MSG_NOSIGNAL) != 1)
            kill(pid, SIGKILL);
        n = 0;
    } else
        kill(pid, SIGKILL);
    rc = mp_wait_for(pid, b, "build script");
    if (n <= 0)
        n = recv(pair[0], msg, sizeof msg - 1, MSG_DONTWAIT);
    if (n > 0 && !mp_cancelled(b)) {
        msg[n] = 0;
        rc = mp_fail(b->err, "runner: %s", msg);
    }
    close(pair[0]);
    return rc;
}
