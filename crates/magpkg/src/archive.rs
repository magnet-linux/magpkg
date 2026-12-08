use anyhow::{Context, Result, bail, ensure};
use std::{
    collections::BTreeMap,
    ffi::{CStr, CString, OsStr, c_char, c_int, c_void},
    fs::{self, File},
    io::{Write, empty},
    os::unix::{ffi::OsStrExt, fs::PermissionsExt},
    path::{Component, Path, PathBuf},
    process::Command,
};

unsafe extern "C" {
    fn archive_read_new() -> *mut c_void;
    fn archive_read_free(a: *mut c_void) -> c_int;
    fn archive_read_support_format_tar(a: *mut c_void) -> c_int;
    fn archive_read_support_filter_gzip(a: *mut c_void) -> c_int;
    fn archive_read_support_filter_xz(a: *mut c_void) -> c_int;
    fn archive_read_support_filter_zstd(a: *mut c_void) -> c_int;
    fn archive_read_support_filter_bzip2(a: *mut c_void) -> c_int;
    fn archive_read_open_filename(a: *mut c_void, path: *const c_char, block: usize) -> c_int;
    fn archive_read_next_header(a: *mut c_void, entry: *mut *mut c_void) -> c_int;
    fn archive_read_extract(a: *mut c_void, entry: *mut c_void, flags: c_int) -> c_int;
    fn archive_error_string(a: *mut c_void) -> *const c_char;
    fn archive_entry_pathname(entry: *mut c_void) -> *const c_char;
    fn archive_entry_hardlink(entry: *mut c_void) -> *const c_char;
    fn archive_entry_filetype(entry: *mut c_void) -> libc::mode_t;
    fn archive_entry_perm(entry: *mut c_void) -> libc::mode_t;
    fn archive_entry_set_perm(entry: *mut c_void, mode: libc::mode_t);
}
struct Reader(*mut c_void);
impl Drop for Reader {
    fn drop(&mut self) {
        unsafe {
            archive_read_free(self.0);
        }
    }
}
impl Reader {
    fn check(&self, rc: c_int) -> Result<()> {
        if rc != 0 {
            let msg = unsafe { archive_error_string(self.0) };
            bail!(
                "libarchive: {}",
                if msg.is_null() {
                    "archive error".into()
                } else {
                    unsafe { CStr::from_ptr(msg) }.to_string_lossy()
                }
            );
        }
        Ok(())
    }
}
pub fn unpack(archive: &Path, directory: &Path, build_root: bool) -> Result<()> {
    let mut cmd = Command::new(std::env::current_exe()?);
    cmd.arg("__unpack")
        .arg(archive.canonicalize()?)
        .current_dir(directory);
    if build_root {
        cmd.arg("--build-root");
    }
    ensure!(
        cmd.status()?.success(),
        "extract {} into {}",
        archive.display(),
        directory.display()
    );
    Ok(())
}
/// Called in a dedicated process whose cwd is the private extraction directory.
pub fn unpack_here(path: &Path, build_root: bool) -> Result<()> {
    let filename = CString::new(path.as_os_str().as_bytes())?;
    // libarchive owns the header, including its strings, until the next read.
    unsafe {
        libc::setlocale(libc::LC_CTYPE, c"C.UTF-8".as_ptr());
        let r = Reader(archive_read_new());
        ensure!(!r.0.is_null(), "allocate archive reader");
        r.check(archive_read_support_format_tar(r.0))?;
        for filter in [
            archive_read_support_filter_gzip,
            archive_read_support_filter_bzip2,
            archive_read_support_filter_xz,
            archive_read_support_filter_zstd,
        ] {
            r.check(filter(r.0))?;
        }
        r.check(archive_read_open_filename(r.0, filename.as_ptr(), 65536))?;
        loop {
            let mut e = std::ptr::null_mut();
            let rc = archive_read_next_header(r.0, &mut e);
            if rc == 1 {
                break;
            }
            r.check(rc)?;
            let path = archive_entry_pathname(e);
            ensure!(!path.is_null(), "archive entry missing path");
            let hard = archive_entry_hardlink(e);
            let kind = archive_entry_filetype(e);
            ensure!(
                !hard.is_null() || matches!(kind, libc::S_IFDIR | libc::S_IFREG | libc::S_IFLNK),
                "unsupported archive entry"
            );
            let mut skip = false;
            for raw in [path, hard].into_iter().filter(|p| !p.is_null()) {
                let path = Path::new(OsStr::from_bytes(CStr::from_ptr(raw).to_bytes()));
                ensure!(
                    path.components()
                        .all(|c| matches!(c, Component::Normal(_) | Component::CurDir)),
                    "invalid archive path {path:?}"
                );
                let first = path.components().find_map(|c| {
                    if let Component::Normal(n) = c {
                        Some(n)
                    } else {
                        None
                    }
                });
                if first.is_none() {
                    ensure!(
                        kind == libc::S_IFDIR && hard.is_null(),
                        "empty archive entry"
                    );
                    skip = true;
                }
                if build_root
                    && first.is_some_and(|n| {
                        ["out", "build", "fetch", "store", "tmp", "proc", "dev"]
                            .iter()
                            .any(|s| n == OsStr::new(s))
                    })
                {
                    ensure!(
                        kind == libc::S_IFDIR && hard.is_null(),
                        "reserved build path {path:?}"
                    );
                    skip = true;
                }
            }
            if !skip {
                // Preserve rwx and sticky permissions. Never install setuid/setgid bits from sources.
                archive_entry_set_perm(e, archive_entry_perm(e) & 0o1777);
                const SECURE_EXTRACT: c_int = 0x100 | 0x200 | 0x10000 | 0x2 | 0x4;
                r.check(archive_read_extract(r.0, e, SECURE_EXTRACT))?;
            }
        }
    }
    Ok(())
}

pub fn entries(root: &Path) -> Result<BTreeMap<PathBuf, PathBuf>> {
    let mut entries = BTreeMap::new();
    let mut dirs = vec![PathBuf::new()];
    while let Some(parent) = dirs.pop() {
        for item in fs::read_dir(root.join(&parent))? {
            let item = item?;
            let rel = parent.join(item.file_name());
            let ty = item.file_type()?;
            if ty.is_dir() {
                dirs.push(rel.clone());
            } else {
                ensure!(
                    ty.is_file() || ty.is_symlink(),
                    "unsupported output type {rel:?}"
                );
            }
            entries.insert(rel, item.path());
        }
    }
    Ok(entries)
}
#[derive(Copy, Clone, Debug, PartialEq)]
pub enum Format {
    Tar,
    Gzip,
    Zstd,
}
fn tar<W: Write>(out: W, entries: &BTreeMap<PathBuf, PathBuf>) -> Result<W> {
    let mut builder = tar::Builder::new(out);
    for (rel, path) in entries {
        let stat = path
            .symlink_metadata()
            .with_context(|| format!("inspect {path:?}"))?;
        let mut h = tar::Header::new_gnu();
        h.set_uid(0);
        h.set_gid(0);
        h.set_mtime(0);
        h.set_mode(stat.permissions().mode() & 0o1777);
        h.set_size(0);
        if stat.is_dir() {
            h.set_entry_type(tar::EntryType::Directory);
            builder.append_data(&mut h, rel, empty())?;
        } else if stat.is_symlink() {
            h.set_entry_type(tar::EntryType::Symlink);
            builder.append_link(&mut h, rel, fs::read_link(path)?)?;
        } else {
            ensure!(stat.is_file(), "unsupported output {rel:?}");
            h.set_size(stat.len());
            builder.append_data(&mut h, rel, File::open(path)?)?;
        }
    }
    Ok(builder.into_inner()?)
}
pub fn pack(out: impl Write, files: &BTreeMap<PathBuf, PathBuf>, format: Format) -> Result<()> {
    match format {
        Format::Tar => {
            tar(out, files)?.flush()?;
        }
        Format::Zstd => {
            tar(zstd::stream::write::Encoder::new(out, 3)?, files)?
                .finish()?
                .flush()?;
        }
        Format::Gzip => {
            tar(
                flate2::write::GzEncoder::new(out, flate2::Compression::default()),
                files,
            )?
            .finish()?
            .flush()?;
        }
    }
    Ok(())
}
