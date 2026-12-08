//! Linux build containers. Only the fresh, single-threaded __sandbox process
//! changes namespaces. Its first child becomes PID 1 for the build.
use anyhow::{Context, Result, ensure};
use std::{
    env,
    ffi::{CStr, CString},
    fs::{self, File, Permissions},
    io,
    os::{
        fd::{AsRawFd, FromRawFd, OwnedFd},
        unix::{
            fs::{OpenOptionsExt, PermissionsExt, symlink},
            net::UnixStream,
            process::ExitStatusExt,
        },
    },
    path::Path,
    process::{Command, ExitStatus},
    ptr,
};

pub fn builder(root: &Path, interpreter: &str, jobs: usize) -> Command {
    let mut cmd = Command::new("/proc/self/exe");
    cmd.arg("__sandbox")
        .arg(root)
        .arg(interpreter)
        .arg(jobs.to_string())
        .arg(std::process::id().to_string())
        .env_clear();
    cmd
}

fn check(value: libc::c_int) -> io::Result<libc::c_int> {
    if value < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(value)
    }
}

fn mount(
    source: Option<&CStr>,
    target: &CStr,
    kind: Option<&CStr>,
    flags: libc::c_ulong,
    options: Option<&CStr>,
) -> Result<()> {
    let raw = |s: Option<&CStr>| s.map_or(ptr::null(), CStr::as_ptr);
    check(unsafe {
        libc::mount(
            raw(source),
            target.as_ptr(),
            raw(kind),
            flags,
            raw(options).cast(),
        )
    })
    .with_context(|| format!("mount {target:?}"))?;
    Ok(())
}

fn die_with_parent() -> Result<()> {
    check(unsafe { libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL, 0, 0, 0) })
        .context("arm parent death signal")?;
    Ok(())
}

fn close_inherited_fds() -> Result<()> {
    // No caller-supplied descriptors beyond stdin, stdout and stderr belong
    // in the container. Enumerating proc also works on kernels before close_range.
    let mut inherited = Vec::new();
    for entry in fs::read_dir("/proc/self/fd")? {
        let entry = entry?;
        let fd: i32 = entry.file_name().to_string_lossy().parse()?;
        if fd > 2 {
            inherited.push(fd);
        } else {
            ensure!(
                !fs::metadata(entry.path())?.is_dir(),
                "directory passed as standard descriptor {fd}"
            );
        }
    }
    for fd in inherited {
        unsafe { libc::close(fd) };
    }
    Ok(())
}

fn loopback_up() -> Result<()> {
    let fd =
        check(unsafe { libc::socket(libc::AF_INET, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0) })?;
    let socket = unsafe { OwnedFd::from_raw_fd(fd) };
    let mut req: libc::ifreq = unsafe { std::mem::zeroed() };
    req.ifr_name[..2].copy_from_slice(&[b'l' as _, b'o' as _]);
    unsafe {
        check(libc::ioctl(
            socket.as_raw_fd(),
            libc::SIOCGIFFLAGS as _,
            &mut req,
        ))?;
        req.ifr_ifru.ifru_flags |= libc::IFF_UP as libc::c_short;
        check(libc::ioctl(
            socket.as_raw_fd(),
            libc::SIOCSIFFLAGS as _,
            &req,
        ))?;
    }
    Ok(())
}

fn mount_point(path: &str) -> Result<File> {
    File::options()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
        .open(path)
        .with_context(|| format!("open container mount point {path}"))
}

fn fd_path(file: &File) -> CString {
    CString::new(format!("/proc/self/fd/{}", file.as_raw_fd())).unwrap()
}

fn setup_root(root: &Path) -> Result<()> {
    mount(None, c"/", None, libc::MS_REC | libc::MS_PRIVATE, None)?;
    let new_root = CString::new(root.as_os_str().as_encoded_bytes())?;
    mount(Some(&new_root), &new_root, None, libc::MS_BIND, None)?;
    env::set_current_dir(root)?;
    // Linux checks visibility of an existing proc mount before allowing a new
    // one in a user namespace. Mount it while the host root is still attached.
    let restricted = libc::MS_NOSUID | libc::MS_NOEXEC | libc::MS_NODEV;
    mount(
        Some(c"proc"),
        &fd_path(&mount_point("proc")?),
        Some(c"proc"),
        restricted | libc::MS_RDONLY,
        None,
    )?;
    setup_devices()?;

    // pivot_root(".", ".") stacks the old root on this private bind mount.
    // Detach it before running any package code, then leave the old cwd.
    check(unsafe { libc::syscall(libc::SYS_pivot_root, c".".as_ptr(), c".".as_ptr()) as i32 })
        .context("pivot build root")?;
    check(unsafe { libc::umount2(c".".as_ptr(), libc::MNT_DETACH) }).context("detach host root")?;
    env::set_current_dir("/build")?;
    Ok(())
}

fn setup_devices() -> Result<()> {
    // Pin the reserved directory without following symlinks. After mounting,
    // address its contents through a descriptor for the fresh tmpfs.
    mount(
        Some(c"tmpfs"),
        &fd_path(&mount_point("dev")?),
        Some(c"tmpfs"),
        libc::MS_NOSUID | libc::MS_NOEXEC,
        Some(c"mode=755"),
    )?;
    let dev = mount_point("dev")?;
    let path = std::path::PathBuf::from(format!("/proc/self/fd/{}", dev.as_raw_fd()));
    for name in ["null", "zero", "full", "random", "urandom", "tty"] {
        let dest = path.join(name);
        File::create_new(&dest)?;
        let source = CString::new(format!("/dev/{name}"))?;
        mount(
            Some(&source),
            &CString::new(dest.as_os_str().as_encoded_bytes())?,
            None,
            libc::MS_BIND,
            None,
        )?;
    }
    let pts = path.join("pts");
    fs::create_dir(&pts)?;
    mount(
        Some(c"devpts"),
        &CString::new(pts.as_os_str().as_encoded_bytes())?,
        Some(c"devpts"),
        libc::MS_NOSUID | libc::MS_NOEXEC,
        Some(c"newinstance,ptmxmode=0666,mode=0620"),
    )?;
    for (name, target) in [
        ("ptmx", "pts/ptmx"),
        ("fd", "/proc/self/fd"),
        ("stdin", "fd/0"),
        ("stdout", "fd/1"),
        ("stderr", "fd/2"),
    ] {
        symlink(target, path.join(name))?;
    }
    fs::create_dir(path.join("shm"))?;
    fs::set_permissions(path.join("shm"), Permissions::from_mode(0o1777))?;
    Ok(())
}

fn drop_capabilities() -> Result<()> {
    // UID 0 is local to the user namespace. Empty the bounding set before
    // capset so an exec as namespace root cannot reacquire capabilities.
    for cap in 0.. {
        match check(unsafe { libc::prctl(libc::PR_CAPBSET_DROP, cap, 0, 0, 0) }) {
            Ok(_) => {}
            Err(e) if e.raw_os_error() == Some(libc::EINVAL) => break,
            Err(e) => return Err(e.into()),
        }
    }
    check(unsafe { libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) })?;
    // Linux capability ABI v3: header { version, pid }, then two triples
    // { effective, permitted, inheritable } covering capabilities 0..63.
    let header = [0x20080522u32, 0];
    let empty = [0u32; 6];
    check(unsafe { libc::syscall(libc::SYS_capset, header.as_ptr(), empty.as_ptr()) as i32 })?;
    Ok(())
}

fn wait(pid: libc::pid_t) -> Result<(libc::pid_t, ExitStatus)> {
    let mut status = 0;
    loop {
        match check(unsafe { libc::waitpid(pid, &mut status, 0) }) {
            Ok(child) => return Ok((child, ExitStatus::from_raw(status))),
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(e.into()),
        }
    }
}

fn exit_code(status: ExitStatus) -> i32 {
    status
        .code()
        .unwrap_or_else(|| 128 + status.signal().unwrap())
}

fn init(root: &Path, interpreter: &str, jobs: usize, lifetime: UnixStream) -> Result<i32> {
    die_with_parent()?;
    // Parent PID is invisible from the new PID namespace. Check for an
    // already-closed peer to cover death between fork and prctl.
    let mut poll = libc::pollfd {
        fd: lifetime.as_raw_fd(),
        events: libc::POLLIN,
        revents: 0,
    };
    ensure!(
        check(unsafe { libc::poll(&mut poll, 1, 0) })? == 0,
        "sandbox parent exited"
    );
    drop(lifetime);
    setup_root(root)?;
    drop_capabilities().context("drop container capabilities")?;
    check(unsafe { libc::prctl(libc::PR_SET_DUMPABLE, 0, 0, 0, 0) })?;
    let mut cmd = Command::new(interpreter);
    cmd.env_clear()
        .env(
            "PATH",
            "/usr/bin:/bin:/store/bin:/store/sbin:/usr/sbin:/sbin",
        )
        .env("HOME", "/build")
        .env("SHELL", "/bin/sh")
        .env("CONFIG_SHELL", "/bin/sh")
        .env("BUILD_PARALLELISM", jobs.to_string())
        .arg("/tmp/.magpkg-build-script");
    if interpreter == "/bin/zero" {
        cmd.arg(jobs.to_string());
    }
    let main = cmd
        .spawn()
        .with_context(|| format!("start {interpreter}"))?
        .id() as libc::pid_t;
    loop {
        let (child, status) = wait(-1)?;
        if child == main {
            // Exiting namespace PID 1 also terminates leftover recipe descendants.
            return Ok(exit_code(status));
        }
    }
}

pub fn run(root: &Path, interpreter: &str, jobs: usize, parent: libc::pid_t) -> Result<i32> {
    ensure!(
        jobs > 0 && matches!(interpreter, "/bin/sh" | "/bin/zero" | "/bin/lisp"),
        "invalid build runner arguments"
    );
    die_with_parent()?;
    ensure!(
        unsafe { libc::getppid() } == parent,
        "build coordinator exited"
    );
    close_inherited_fds()?;
    check(unsafe { libc::setsid() }).context("create build session")?;
    // An inherited SIG_IGN for SIGCHLD would make waitpid lose the recipe status.
    ensure!(
        unsafe { libc::signal(libc::SIGCHLD, libc::SIG_DFL) } != libc::SIG_ERR,
        "reset SIGCHLD"
    );
    let (uid, gid) = unsafe { (libc::geteuid(), libc::getegid()) };
    check(unsafe { libc::unshare(libc::CLONE_NEWUSER) }).context("create build user namespace")?;
    die_with_parent()?;
    ensure!(
        unsafe { libc::getppid() } == parent,
        "build coordinator exited"
    );
    fs::write("/proc/self/uid_map", format!("0 {uid} 1\n")).context("map build UID")?;
    fs::write("/proc/self/setgroups", "deny\n").context("disable setgroups")?;
    fs::write("/proc/self/gid_map", format!("0 {gid} 1\n")).context("map build GID")?;
    check(unsafe {
        libc::unshare(
            libc::CLONE_NEWNS
                | libc::CLONE_NEWNET
                | libc::CLONE_NEWIPC
                | libc::CLONE_NEWUTS
                | libc::CLONE_NEWPID,
        )
    })
    .context("create build namespaces")?;
    loopback_up().context("configure private loopback")?;
    let (parent_end, child_end) = UnixStream::pair()?;
    // This hidden entry point starts no threads and runs before opening a store.
    let pid = check(unsafe { libc::fork() }).context("start container init")?;
    if pid == 0 {
        drop(parent_end);
        let status = init(root, interpreter, jobs, child_end).unwrap_or_else(|e| {
            eprintln!("magpkg: build container: {e:#}");
            1
        });
        unsafe { libc::_exit(status) };
    }
    drop(child_end);
    let (_, status) = wait(pid)?;
    drop(parent_end);
    Ok(exit_code(status))
}
