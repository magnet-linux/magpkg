use crate::{
    archive::{self, Format},
    fetch,
    recipe::{Package, Recipe},
};
use anyhow::{Context, Result, bail, ensure};
use std::{
    collections::HashSet,
    fs::{self, File, OpenOptions, Permissions},
    io,
    os::unix::{
        fs::{OpenOptionsExt, PermissionsExt},
        io::{AsFd, AsRawFd},
    },
    path::{Path, PathBuf},
    process::Stdio,
};
use tempfile::{Builder, NamedTempFile};

const DIRECTORIES: [&str; 5] = ["pkgs", "fetch", "locks/pkg", "locks/fetch", "tmp"];
pub fn lock(file: &File, flags: i32) -> io::Result<()> {
    if unsafe { libc::flock(file.as_raw_fd(), flags) } < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}
pub fn sync_dir(path: &Path) -> Result<()> {
    File::open(path)?.sync_all()?;
    Ok(())
}
pub struct Store {
    pub root: PathBuf,
}
impl Store {
    pub fn open(path: &Path, init: bool) -> Result<Self> {
        for dir in DIRECTORIES {
            let p = path.join(dir);
            if init {
                fs::create_dir_all(&p)?;
            }
            ensure!(p.is_dir(), "initialize store at {}", path.display());
        }
        Ok(Self {
            root: path.canonicalize()?,
        })
    }
    pub fn archive(&self, p: &Package) -> PathBuf {
        self.root.join("pkgs").join(format!("{}.tar.zst", p.hash))
    }
    fn claim(&self, kind: &str, key: &str, waiting: &str) -> Result<File> {
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .custom_flags(libc::O_NOFOLLOW)
            .open(self.root.join("locks").join(kind).join(key))?;
        match lock(&file, libc::LOCK_EX | libc::LOCK_NB) {
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => {
                eprintln!("magpkg: {waiting}");
                lock(&file, libc::LOCK_EX)?;
            }
            result => result?,
        }
        Ok(file)
    }
    fn produce(
        &self,
        kind: &str,
        key: &str,
        dest: &Path,
        waiting: &str,
        write: impl FnOnce(&mut File) -> Result<()>,
    ) -> Result<bool> {
        if dest.is_file() {
            return Ok(false);
        }
        let _lock = self.claim(kind, key, waiting)?;
        if dest.is_file() {
            return Ok(false);
        }
        let dir = dest.parent().unwrap();
        let mut temp = Builder::new()
            .prefix(&format!(".{key}-"))
            .tempfile_in(dir)?;
        write(temp.as_file_mut())?;
        temp.as_file().sync_all()?;
        temp.persist(dest)?;
        sync_dir(dir)?;
        Ok(true)
    }
    pub fn clean(&self, dry: bool) -> Result<()> {
        for (dir, kind, prefix) in [
            ("tmp", "pkg", "build-"),
            ("pkgs", "pkg", "."),
            ("fetch", "fetch", "."),
        ] {
            for entry in fs::read_dir(self.root.join(dir))? {
                let entry = entry?;
                let name = entry.file_name();
                let Some((key, _)) = name
                    .to_str()
                    .and_then(|s| s.strip_prefix(prefix))
                    .and_then(|s| s.split_once('-'))
                else {
                    continue;
                };
                if key.len() != 64 || !key.bytes().all(|c| c.is_ascii_hexdigit()) {
                    continue;
                }
                let f = File::open(self.root.join("locks").join(kind).join(key))?;
                match lock(&f, libc::LOCK_EX | libc::LOCK_NB) {
                    Err(e) if e.kind() == io::ErrorKind::WouldBlock => continue,
                    res => res?,
                }
                let metadata = match entry.path().symlink_metadata() {
                    Ok(m) => m,
                    Err(e) if e.kind() == io::ErrorKind::NotFound => continue,
                    Err(e) => return Err(e.into()),
                };
                if (dir == "tmp" && !metadata.is_dir()) || (dir != "tmp" && !metadata.is_file()) {
                    continue;
                }
                println!("{}", entry.path().display());
                if !dry {
                    if entry.file_type()?.is_dir() {
                        fs::remove_dir_all(entry.path())?;
                    } else {
                        fs::remove_file(entry.path())?;
                    }
                }
            }
        }
        Ok(())
    }
    pub fn build(&self, recipe: &Recipe, jobs: usize, verbose: bool, report: bool) -> Result<()> {
        let mut session = Session {
            store: self,
            recipe,
            jobs,
            verbose,
            report,
            done: HashSet::new(),
            built: 0,
        };
        for &id in &recipe.roots {
            session.realize(id)?;
        }
        eprintln!(
            "magpkg: build complete: {} built, {} cached",
            session.built,
            session.done.len() - session.built
        );
        Ok(())
    }
}
struct Session<'a> {
    store: &'a Store,
    recipe: &'a Recipe,
    jobs: usize,
    verbose: bool,
    report: bool,
    done: HashSet<String>,
    built: usize,
}
impl Session<'_> {
    fn realize(&mut self, id: usize) -> Result<()> {
        let p = &self.recipe.packages[id];
        if self.done.contains(&p.hash) {
            return Ok(());
        }
        let archive = self.store.archive(p);
        for &id in &p.run {
            self.realize(id)?;
        }
        let mut built = false;
        if !archive.is_file() {
            for &id in &p.build {
                self.realize(id)?;
            }
            for f in &p.fetch {
                let dest = self.store.root.join("fetch").join(&f.sha256);
                let new = self.store.produce(
                    "fetch",
                    &f.sha256,
                    &dest,
                    &format!("{}: waiting for source lock {}", p.name, f.filename),
                    |file| {
                        eprintln!("magpkg: {}: fetching {}", p.name, f.filename);
                        fetch::fetch(f, file)
                    },
                )?;
                if !new && self.verbose {
                    eprintln!("magpkg: {}: cached source {}", p.name, f.filename);
                }
            }
            built = self
                .store
                .produce(
                    "pkg",
                    &p.hash,
                    &archive,
                    &format!("{}: waiting for package lock", p.name),
                    |out| self.build_package(p, out),
                )
                .with_context(|| format!("building {}", p.name))?;
        }
        self.done.insert(p.hash.clone());
        self.built += usize::from(built);
        if self.verbose || built {
            eprintln!(
                "magpkg: {} [{}]: {}",
                p.name,
                &p.hash[..12],
                if built { "built" } else { "cached" }
            );
        }
        if self.report {
            println!(
                "{}\t{}-{}\t{}",
                if built { "built" } else { "local" },
                p.name,
                p.hash,
                archive.display()
            );
        }
        Ok(())
    }
    fn build_package(&self, p: &Package, out: &mut File) -> Result<()> {
        eprintln!("magpkg: {}: preparing build root", p.name);
        let work = Builder::new()
            .prefix(&format!("build-{}-", p.hash))
            .tempdir_in(self.store.root.join("tmp"))?;
        let root = work.path().join("root");
        fs::create_dir(&root)?;
        for dir in ["dev", "proc", "tmp", "build", "fetch", "out", "store"] {
            fs::create_dir(root.join(dir))?;
        }
        fs::set_permissions(root.join("tmp"), Permissions::from_mode(0o1777))?;
        let mut deps = p.build.clone();
        deps.extend(&p.run);
        let mut seen = HashSet::new();
        for id in self.recipe.closure(&deps) {
            let dep = &self.recipe.packages[id];
            if seen.insert(&dep.hash) {
                archive::unpack(&self.store.archive(dep), &root, true)?;
            }
        }
        for id in self.recipe.closure(&p.build) {
            let dep = &self.recipe.packages[id];
            let named = root
                .join("store")
                .join(format!("{}-{}", dep.name, dep.hash));
            if !named.exists() {
                fs::create_dir(&named)?;
                archive::unpack(&self.store.archive(dep), &named, false)?;
            }
        }
        let output = root.join("out");
        for f in &p.fetch {
            let dest = root.join("fetch").join(&f.filename);
            fs::copy(self.store.root.join("fetch").join(&f.sha256), &dest)?;
            ensure!(
                fetch::digest(File::open(&dest)?)? == f.sha256,
                "cached source {} failed verification",
                f.filename
            );
        }
        match p.script.as_str() {
            "untar" => {
                ensure!(!p.fetch.is_empty(), "untar requires fetch");
                for f in &p.fetch {
                    archive::unpack(&root.join("fetch").join(&f.filename), &output, false)?;
                }
            }
            "install-executable" => {
                let [f] = p.fetch.as_slice() else {
                    bail!("install-executable needs one fetch")
                };
                let bin = output.join("bin");
                fs::create_dir(&bin)?;
                let dest = bin.join(&f.filename);
                fs::rename(root.join("fetch").join(&f.filename), &dest)?;
                fs::set_permissions(dest, Permissions::from_mode(0o755))?;
            }
            script if !script.trim().is_empty() => {
                let (interpreter, body) = if let Some(s) = script.strip_prefix("#!/bin/zero\n") {
                    ("/bin/zero", s)
                } else if let Some(s) = script.strip_prefix("#!/bin/lisp\n") {
                    ("/bin/lisp", s)
                } else {
                    ("/bin/sh", script)
                };
                fs::write(root.join("tmp/.magpkg-build-script"), body)?;
                eprintln!("magpkg: {}: running recipe ({} jobs)", p.name, self.jobs);
                let mut cmd = crate::sandbox::builder(&root, interpreter, self.jobs);
                if !self.report {
                    cmd.stdout(Stdio::from(std::io::stderr().as_fd().try_clone_to_owned()?));
                }
                let status = cmd.status()?;
                ensure!(status.success(), "recipe exited with {status}");
            }
            _ => {}
        }
        eprintln!("magpkg: {}: packing archive", p.name);
        let output_dir = File::options()
            .read(true)
            .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
            .open(&output)
            .context("open package output directory")?;
        let pinned = PathBuf::from(format!("/proc/self/fd/{}", output_dir.as_raw_fd()));
        archive::pack(out, &archive::entries(&pinned)?, Format::Zstd)
    }
}

pub fn publish(file: NamedTempFile, path: &Path) -> Result<()> {
    file.as_file().sync_all()?;
    file.persist_noclobber(path).with_context(|| {
        format!(
            "output {} already exists or cannot be published",
            path.display()
        )
    })?;
    sync_dir(
        path.parent()
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or(Path::new(".")),
    )
}
