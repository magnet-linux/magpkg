use crate::recipe::Fetch;
use anyhow::{Context, Result, anyhow, bail, ensure};
use curl::easy::Easy;
use magpkg_jsonnet::evaluation::{Importer, Source};
use sha2::{Digest, Sha256};
use std::{
    collections::HashMap,
    env,
    fs::{self, File},
    io::{self, Seek, Write},
    os::unix::fs::OpenOptionsExt,
    path::Path,
    time::Duration,
};
use url::Url;

fn http(url: &Url) -> bool {
    matches!(url.scheme(), "http" | "https")
}
fn request(url: &Url, mut dest: impl Write) -> Result<Option<Url>> {
    ensure!(http(url), "unsupported import URL: {url}");
    let mut easy = Easy::new();
    easy.url(url.as_str())?;
    easy.connect_timeout(Duration::from_secs(30))?;
    let mut write_error = None;
    {
        let mut transfer = easy.transfer();
        transfer.write_function(|data| match dest.write_all(data) {
            Ok(()) => Ok(data.len()),
            Err(e) => {
                write_error = Some(e);
                Ok(0)
            }
        })?;
        let result = transfer.perform();
        drop(transfer);
        if let Some(e) = write_error {
            return Err(e.into());
        }
        result.with_context(|| format!("fetching {url}"))?;
    }
    match easy.response_code()? {
        200..=299 => Ok(None),
        300..=399 => Ok(Some(
            url.join(easy.redirect_url()?.context("redirect has no location")?)?,
        )),
        status => bail!("{url}: HTTP status {status}"),
    }
}
pub fn digest(mut input: impl io::Read) -> Result<String> {
    let mut hash = Sha256::new();
    io::copy(&mut input, &mut hash)?;
    Ok(format!("{:x}", hash.finalize()))
}
struct Download<'a> {
    file: &'a mut File,
    sha: Sha256,
}

impl Write for Download<'_> {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        let n = self.file.write(bytes)?;
        self.sha.update(&bytes[..n]);
        Ok(n)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.file.flush()
    }
}

fn download(mirror: &str, file: &mut File) -> Result<String> {
    let mut dest = Download {
        file,
        sha: Sha256::new(),
    };
    dest.file.set_len(0)?;
    dest.file.rewind()?;
    if let Some(path) = mirror.strip_prefix("~/") {
        let home = env::var_os("HOME").context("HOME unset")?;
        let mut src = File::options()
            .read(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(Path::new(&home).join(path))?;
        ensure!(src.metadata()?.is_file(), "expected regular file");
        io::copy(&mut src, &mut dest)?;
    } else {
        let mut url = Url::parse(mirror)?;
        for hop in 0..=10 {
            let Some(next) = request(&url, &mut dest)? else {
                break;
            };
            ensure!(hop < 10, "too many redirects");
            dest.file.set_len(0)?;
            dest.file.rewind()?;
            dest.sha = Sha256::new();
            url = next;
        }
    }
    Ok(format!("{:x}", dest.sha.finalize()))
}

pub fn fetch(resource: &Fetch, file: &mut File) -> Result<()> {
    let mut last = anyhow!("no mirrors");
    for mirror in &resource.urls {
        match download(mirror, file) {
            Ok(hash) if hash == resource.sha256 => return Ok(()),
            Ok(hash) => last = anyhow!("SHA-256 mismatch (got {hash})"),
            Err(err) => last = err,
        }
    }
    Err(last).with_context(|| format!("fetch {}", resource.filename))
}
#[derive(Default)]
pub struct Imports {
    files: HashMap<String, Vec<u8>>,
    redirects: HashMap<String, String>,
}
impl Imports {
    pub fn read(&mut self, from: &str, path: &str) -> Result<Source> {
        let remote = Url::parse(path)
            .ok()
            .or_else(|| Url::parse(from).ok().and_then(|u| u.join(path).ok()));
        let name = if let Some(mut url) = remote {
            url.set_fragment(None);
            for hop in 0..=10 {
                let key = url.as_str().to_owned();
                if self.files.contains_key(&key) {
                    break;
                }
                let next = if let Some(next) = self.redirects.get(&key) {
                    Url::parse(next)?
                } else {
                    let mut bytes = Vec::new();
                    match request(&url, &mut bytes)? {
                        None => {
                            self.files.insert(key, bytes);
                            break;
                        }
                        Some(mut next) => {
                            next.set_fragment(None);
                            self.redirects.insert(key, next.to_string());
                            next
                        }
                    }
                };
                ensure!(hop < 10, "too many redirects");
                url = next;
            }
            url.to_string()
        } else {
            let filename = Path::new(from)
                .parent()
                .unwrap_or(Path::new("."))
                .join(path)
                .canonicalize()
                .with_context(|| format!("import {path} from {from}"))?;
            let name = filename
                .to_str()
                .context("non UTF-8 source name")?
                .to_owned();
            if !self.files.contains_key(&name) {
                self.files.insert(name.clone(), fs::read(&filename)?);
            }
            name
        };
        Ok(Source {
            bytes: self.files[&name].clone(),
            name,
        })
    }
}
impl Importer for Imports {
    fn load(&mut self, from: &str, path: &str) -> Result<Source, String> {
        self.read(from, path).map_err(|e| format!("{e:#}"))
    }
}
