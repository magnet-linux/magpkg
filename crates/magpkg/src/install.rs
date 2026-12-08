use crate::{
    archive, fetch,
    recipe::Recipe,
    store::{Store, lock, sync_dir},
};
use anyhow::{Context, Result, bail, ensure};
use rusqlite::{Connection, OptionalExtension, params};
use serde::{Deserialize, Serialize};
use std::{
    collections::{BTreeMap, BTreeSet},
    fs::{self, File, OpenOptions, Permissions},
    io::{self, Read, Write},
    os::unix::{
        ffi::OsStrExt,
        fs::{OpenOptionsExt, PermissionsExt, symlink},
        io::AsRawFd,
    },
    path::{Component, Path, PathBuf},
};
use tempfile::{Builder, TempDir};

#[derive(Clone, PartialEq, Eq, Debug, Serialize, Deserialize)]
enum Kind {
    File(String),
    Link(PathBuf),
    Dir,
}
#[derive(Clone, PartialEq, Eq, Debug, Serialize, Deserialize)]
struct Entry {
    kind: Kind,
    mode: u32,
}
fn inspect(path: &Path) -> Result<Option<Entry>> {
    let stat = match path.symlink_metadata() {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        r => r?,
    };
    let kind = if stat.is_dir() {
        Kind::Dir
    } else if stat.is_symlink() {
        Kind::Link(fs::read_link(path)?)
    } else if stat.is_file() {
        let f = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(path)?;
        ensure!(f.metadata()?.is_file(), "changed file {path:?}");
        Kind::File(fetch::digest(f)?)
    } else {
        bail!("unsupported filesystem entry {path:?}")
    };
    Ok(Some(Entry {
        kind,
        mode: stat.permissions().mode() & 0o7777,
    }))
}
#[derive(Clone, PartialEq, Serialize, Deserialize)]
struct Owned {
    entry: Entry,
    created: bool,
    owners: BTreeSet<String>,
}
#[derive(Default, PartialEq, Serialize, Deserialize)]
struct Manifest {
    paths: BTreeMap<PathBuf, Owned>,
    packages: BTreeMap<String, (String, bool)>,
}

pub struct Closure {
    _temp: TempDir,
    manifest: Manifest,
    pub files: BTreeMap<PathBuf, PathBuf>,
}
impl Closure {
    pub fn load(store: &Store, recipe: &Recipe) -> Result<Self> {
        // Each package gets a private extraction directory so overlap is compared before merging.
        let temp = tempfile::tempdir()?;
        let mut manifest = Manifest::default();
        let mut files = BTreeMap::new();
        let roots: BTreeSet<_> = recipe
            .roots
            .iter()
            .map(|&id| &recipe.packages[id].hash)
            .collect();
        for id in recipe.closure(&recipe.roots) {
            let p = &recipe.packages[id];
            if manifest.packages.contains_key(&p.hash) {
                continue;
            }
            manifest
                .packages
                .insert(p.hash.clone(), (p.name.clone(), roots.contains(&p.hash)));
            let dir = temp.path().join(&p.hash);
            fs::create_dir(&dir)?;
            archive::unpack(&store.archive(p), &dir, false)?;
            for (rel, path) in archive::entries(&dir)? {
                valid(&rel)?;
                let entry = inspect(&path)?.unwrap();
                let value = manifest.paths.entry(rel.clone()).or_insert_with(|| Owned {
                    entry: entry.clone(),
                    created: true,
                    owners: BTreeSet::new(),
                });
                ensure!(
                    value.entry == entry,
                    "package conflict at {} between {} and {}",
                    rel.display(),
                    value
                        .owners
                        .iter()
                        .map(|h| manifest.packages[h].0.as_str())
                        .collect::<Vec<_>>()
                        .join(", "),
                    p.name
                );
                value.owners.insert(p.hash.clone());
                files.insert(rel, path);
            }
        }
        Ok(Self {
            _temp: temp,
            manifest,
            files,
        })
    }
}
fn valid(rel: &Path) -> Result<()> {
    ensure!(!rel.as_os_str().is_empty() && !rel.starts_with(".magpkg") && rel.components().all(|part|matches!(part,Component::Normal(n) if !n.as_bytes().starts_with(b".magpkg-txn-"))),"reserved or invalid path {rel:?}");
    Ok(())
}
fn directory(path: &Path) -> io::Result<File> {
    OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
        .open(path)
}
// Pin each parent with O_NOFOLLOW. The final operation uses its fd even if a parent is renamed.
fn parent(root: &File, rel: &Path) -> Result<Option<(File, PathBuf)>> {
    valid(rel)?;
    let mut dir = root.try_clone()?;
    for part in rel.parent().unwrap().components() {
        let path = fd_path(&dir).join(part);
        dir = match directory(&path) {
            Ok(d) => d,
            Err(e) if matches!(e.raw_os_error(), Some(libc::ENOENT | libc::ENOTDIR)) => {
                if path.symlink_metadata().is_ok_and(|m| m.is_symlink()) {
                    bail!("parent symlink conflict at {rel:?}");
                }
                return Ok(None);
            }
            Err(e) => return Err(e.into()),
        };
    }
    let path = fd_path(&dir).join(rel.file_name().unwrap());
    Ok(Some((dir, path)))
}
fn fd_path(f: &File) -> PathBuf {
    PathBuf::from(format!("/proc/self/fd/{}", f.as_raw_fd()))
}
#[derive(Serialize, Deserialize)]
struct Op {
    path: PathBuf,
    before: Option<Entry>,
    after: Option<Entry>,
}
fn is_dir(entry: &Option<Entry>) -> bool {
    entry.as_ref().is_some_and(|e| e.kind == Kind::Dir)
}
fn plan(root: Option<&File>, old: &Manifest, new: &mut Manifest) -> Result<Vec<Op>> {
    let mut removes = Vec::new();
    let mut creates = Vec::new();
    let mut final_modes = Vec::new();
    let paths: BTreeSet<_> = old.paths.keys().chain(new.paths.keys()).cloned().collect();
    for rel in paths {
        let before = old.paths.get(&rel);
        let after = new.paths.get_mut(&rel);
        let current = match root.map(|r| parent(r, &rel)).transpose()?.flatten() {
            Some((_d, p)) => inspect(&p)?,
            None => None,
        };
        if let Some(want) = after {
            if let Some(prev) = before {
                want.created = prev.created;
                if prev.entry == want.entry && current.is_some() {
                    continue;
                }
                ensure!(
                    current.is_none() || current.as_ref() == Some(&prev.entry),
                    "locally modified {}",
                    rel.display()
                );
                if current.as_ref().is_some_and(|e| e.kind == Kind::Dir)
                    && want.entry.kind != Kind::Dir
                {
                    ensure!(prev.created, "unmanaged directory {rel:?}");
                    let (_d, path) = parent(root.unwrap(), &rel)?.unwrap();
                    for sub in archive::entries(&path)?.keys() {
                        ensure!(
                            old.paths.contains_key(&rel.join(sub)),
                            "unmanaged contents in {rel:?}"
                        );
                    }
                }
            } else if let Some(existing) = &current {
                ensure!(
                    existing.kind == Kind::Dir && want.entry.kind == Kind::Dir,
                    "unmanaged conflict at {rel:?}"
                );
                want.created = false;
                continue;
            }
            if !want.created && want.entry.kind == Kind::Dir && is_dir(&current) {
                continue;
            }
            let mut staged = want.entry.clone();
            if staged.kind == Kind::Dir && staged.mode & 0o700 != 0o700 {
                staged.mode |= 0o700;
                final_modes.push(Op {
                    path: rel.clone(),
                    before: Some(staged.clone()),
                    after: Some(want.entry.clone()),
                });
            }
            if is_dir(&current) != (want.entry.kind == Kind::Dir) && current.is_some() {
                removes.push(Op {
                    path: rel.clone(),
                    before: current,
                    after: None,
                });
                creates.push(Op {
                    path: rel,
                    before: None,
                    after: Some(staged),
                });
            } else {
                creates.push(Op {
                    path: rel,
                    before: current,
                    after: Some(staged),
                });
            }
        } else if let Some(prev) = before
            && prev.created
            && current.is_some()
        {
            ensure!(
                current.as_ref() == Some(&prev.entry),
                "locally modified {}",
                rel.display()
            );
            removes.push(Op {
                path: rel,
                before: current,
                after: None,
            });
        }
    }
    removes.reverse();
    removes.extend(creates);
    removes.extend(final_modes.into_iter().rev());
    Ok(removes)
}
const SCHEMA: &str = "
    PRAGMA auto_vacuum=FULL;
    CREATE TABLE manifest(data TEXT NOT NULL);
    CREATE TABLE journal(
        data TEXT NOT NULL,
        next_op INTEGER NOT NULL DEFAULT 0,
        token TEXT NOT NULL DEFAULT (lower(hex(randomblob(16))))
    );
    CREATE TABLE bodies(
        op INTEGER NOT NULL, sequence INTEGER NOT NULL, data BLOB NOT NULL,
        PRIMARY KEY (op, sequence)
    ) WITHOUT ROWID;
    PRAGMA user_version=2;
";
fn read_db(meta: &Path) -> Result<Option<Connection>> {
    match meta.symlink_metadata() {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(None),
        Ok(m) if m.is_dir() => {
            ensure!(
                meta.join("state")
                    .symlink_metadata()
                    .is_ok_and(|m| m.is_file()),
                "unmanaged .magpkg directory"
            );
            let db = Connection::open_with_flags(
                meta.canonicalize()?.join("state"),
                rusqlite::OpenFlags::SQLITE_OPEN_READ_WRITE
                    | rusqlite::OpenFlags::SQLITE_OPEN_NOFOLLOW,
            )?;
            ensure!(
                db.pragma_query_value(None, "user_version", |r| r.get::<_, i64>(0))? == 2,
                "unrecognized installer state"
            );
            Ok(Some(db))
        }
        _ => bail!("unmanaged .magpkg entry"),
    }
}

fn new_db(root: &File) -> Result<Connection> {
    let parent = fd_path(root);
    let tmp = Builder::new().prefix(".magpkg-txn-").tempdir_in(&parent)?;
    let db = Connection::open(tmp.path().join("state"))?;
    db.execute_batch(SCHEMA)?;
    db.close().map_err(|(_, e)| e)?;
    sync_dir(tmp.path())?;
    fs::rename(tmp.path(), parent.join(".magpkg"))?;
    root.sync_all()?;
    Ok(read_db(&parent.join(".magpkg"))?.unwrap())
}
fn save_journal(db: &mut Connection, closure: &Closure, ops: &[Op]) -> Result<()> {
    let tx = db.transaction()?;
    tx.execute(
        "INSERT INTO journal(data) VALUES(?)",
        [serde_json::to_string(&(&closure.manifest, ops))?],
    )?;
    {
        let mut insert = tx.prepare("INSERT INTO bodies VALUES(?,?,?)")?;
        let mut buf = vec![0u8; 256 * 1024];
        for (id, op) in ops.iter().enumerate() {
            if let Some(Entry {
                kind: Kind::File(_),
                ..
            }) = &op.after
            {
                let mut data = File::open(&closure.files[&op.path])?;
                for sequence in 0i64.. {
                    let n = data.read(&mut buf)?;
                    if n == 0 {
                        break;
                    }
                    insert.execute(params![id, sequence, &buf[..n]])?;
                }
            }
        }
    }
    tx.commit()?;
    Ok(())
}
fn replay(root: &File, db: &mut Connection) -> Result<()> {
    let Some(json) = db
        .query_row("SELECT data FROM journal", [], |r| r.get::<_, String>(0))
        .optional()?
    else {
        return Ok(());
    };
    let (manifest, ops): (Manifest, Vec<Op>) = serde_json::from_str(&json)?;
    let (done, token): (usize, String) =
        db.query_row("SELECT next_op, token FROM journal", [], |r| {
            Ok((r.get(0)?, r.get(1)?))
        })?;
    ensure!(
        token.len() == 32 && token.bytes().all(|b| b.is_ascii_hexdigit()),
        "invalid journal token"
    );
    for (i, op) in ops.iter().enumerate().skip(done) {
        let (dir, path) = parent(root, &op.path)?.context("missing install parent")?;
        let actual = inspect(&path)?;
        if actual != op.after {
            ensure!(
                actual == op.before,
                "filesystem changed during install at {:?}",
                op.path
            );
            let temp = fd_path(&dir).join(format!(".magpkg-txn-{token}-{i}"));
            // A hard kill before rename can leave this operation's private staging entry.
            if let Ok(m) = temp.symlink_metadata() {
                if m.is_dir() {
                    fs::remove_dir(&temp)?;
                } else {
                    fs::remove_file(&temp)?;
                }
            }
            match &op.after {
                None if is_dir(&actual) => match fs::remove_dir(&path) {
                    Err(e) if e.kind() == io::ErrorKind::DirectoryNotEmpty => {}
                    r => r?,
                },
                None => fs::remove_file(&path)?,
                Some(Entry {
                    kind: Kind::Dir,
                    mode,
                }) if actual.is_some() => {
                    let child = directory(&path)?;
                    child.set_permissions(Permissions::from_mode(*mode))?;
                    child.sync_all()?;
                }
                Some(entry) => {
                    match &entry.kind {
                        Kind::File(_) => {
                            let mut file = File::create_new(&temp)?;
                            let mut query =
                                db.prepare("SELECT data FROM bodies WHERE op=? ORDER BY sequence")?;
                            let mut chunks = query.query([i])?;
                            while let Some(chunk) = chunks.next()? {
                                file.write_all(chunk.get_ref(0)?.as_blob()?)?;
                            }
                            file.set_permissions(Permissions::from_mode(entry.mode))?;
                            file.sync_all()?;
                        }
                        Kind::Dir => {
                            fs::create_dir(&temp)?;
                            let child = directory(&temp)?;
                            child.set_permissions(Permissions::from_mode(entry.mode))?;
                            child.sync_all()?;
                        }
                        Kind::Link(target) => symlink(target, &temp)?,
                    }
                    fs::rename(&temp, &path)?;
                }
            }
        }
        dir.sync_all()?;
        db.execute("UPDATE journal SET next_op=?", [i + 1])?;
    }
    let tx = db.transaction()?;
    tx.execute("DELETE FROM manifest", [])?;
    tx.execute(
        "INSERT INTO manifest VALUES(?)",
        [serde_json::to_string(&manifest)?],
    )?;
    tx.execute_batch("DELETE FROM journal; DELETE FROM bodies;")?;
    tx.commit()?;
    Ok(())
}
pub fn install(path: &Path, mut closure: Closure, dry: bool) -> Result<()> {
    if !dry {
        fs::create_dir_all(path)?;
    }
    let root = match directory(path) {
        Err(e) if dry && e.kind() == io::ErrorKind::NotFound => None,
        r => Some(r?),
    };
    if let Some(r) = &root {
        lock(r, libc::LOCK_EX).context("root in use")?;
    }
    let mut db = root
        .as_ref()
        .map(|r| read_db(&fd_path(r).join(".magpkg")))
        .transpose()?
        .flatten();
    let mut old = Manifest::default();
    if let Some(db) = &mut db {
        let pending: bool =
            db.query_row("SELECT EXISTS(SELECT 1 FROM journal)", [], |r| r.get(0))?;
        if pending {
            ensure!(!dry, "interrupted install requires recovery");
            replay(root.as_ref().unwrap(), db)?;
        }
        if let Some(json) = db
            .query_row("SELECT data FROM manifest", [], |r| r.get::<_, String>(0))
            .optional()?
        {
            old = serde_json::from_str(&json)?;
        }
    }
    let ops = plan(root.as_ref(), &old, &mut closure.manifest)?;
    for op in &ops {
        println!(
            "{}\t{}",
            if op.after.is_none() {
                "remove"
            } else if op.before.is_none() {
                "add"
            } else {
                "replace"
            },
            op.path.display()
        );
    }
    if dry || (ops.is_empty() && old == closure.manifest) {
        return Ok(());
    }
    let root = root.unwrap();
    let mut db = match db {
        Some(db) => db,
        None => new_db(&root)?,
    };
    save_journal(&mut db, &closure, &ops)?;
    replay(&root, &mut db)
}
