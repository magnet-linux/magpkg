use anyhow::{Result, anyhow, bail, ensure};
use magpkg_jsonnet::{Graph, Node, NodeId};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashMap, HashSet};

#[derive(Debug)]
pub struct Fetch {
    pub filename: String,
    pub sha256: String,
    pub urls: Vec<String>,
}
#[derive(Debug)]
pub struct Package {
    pub name: String,
    pub script: String,
    pub fetch: Vec<Fetch>,
    pub build: Vec<usize>,
    pub run: Vec<usize>,
    pub hash: String,
}
#[derive(Debug)]
pub struct Recipe {
    pub packages: Vec<Package>,
    pub roots: Vec<usize>,
    pub array: bool,
}

struct Fields<'a> {
    graph: &'a Graph,
    fields: &'a BTreeMap<String, NodeId>,
}
impl<'a> Fields<'a> {
    fn new(graph: &'a Graph, id: NodeId) -> Result<Self> {
        let Node::Object(fields) = graph.node(id) else {
            bail!("expected a recipe object")
        };
        Ok(Self { graph, fields })
    }
    fn get(&self, key: &str) -> Option<&Node> {
        self.fields
            .get(key)
            .map(|&id| self.graph.node(id))
            .filter(|n| !matches!(n, Node::Null))
    }
    fn string(&self, key: &str, required: bool) -> Result<String> {
        match self.get(key) {
            Some(Node::String(s)) if !s.contains('\0') => Ok(s.clone()),
            None if !required => Ok(String::new()),
            _ => bail!("{key} must be a string without NUL bytes"),
        }
    }
    fn list(&self, key: &str) -> Result<&[NodeId]> {
        match self.get(key) {
            Some(Node::Array(a)) => Ok(a),
            None => Ok(&[]),
            _ => bail!("{key} must be an array"),
        }
    }
}
fn component(s: &str) -> bool {
    !s.is_empty() && s != "." && s != ".." && !s.contains(['/', '\r', '\n', '\0'])
}

impl Recipe {
    pub fn decode(graph: &Graph) -> Result<Self> {
        let mut recipe = Self {
            packages: Vec::new(),
            roots: Vec::new(),
            array: matches!(graph.node(graph.root()), Node::Array(_)),
        };
        let roots = match graph.node(graph.root()) {
            Node::Array(roots) => roots.clone(),
            _ => vec![graph.root()],
        };
        let mut seen = HashMap::new();
        for root in roots {
            let id = recipe.decode_package(graph, root, &mut seen, 0)?;
            recipe.roots.push(id);
        }
        Ok(recipe)
    }
    fn decode_package(
        &mut self,
        g: &Graph,
        id: NodeId,
        seen: &mut HashMap<NodeId, Option<usize>>,
        depth: usize,
    ) -> Result<usize> {
        if let Some(known) = seen.get(&id) {
            return known.ok_or_else(|| anyhow!("dependency cycle"));
        }
        ensure!(depth < 512, "dependency graph too deep");
        seen.insert(id, None);
        let obj = Fields::new(g, id)?;
        let name = obj.string("name", false)?;
        ensure!(name.is_empty() || component(&name), "invalid package name");
        let script = obj.string("build", false)?;
        let mut fetch = Vec::new();
        let mut filenames = HashSet::new();
        let mut hash = Sha256::new();
        hash.update(b"build:");
        hash.update(&script);
        hash.update(b"\0fetch\0");
        for &f in obj.list("fetch")? {
            let resource = Fields::new(g, f)?;
            let filename = resource.string("filename", true)?;
            ensure!(
                component(&filename) && filenames.insert(filename.clone()),
                "invalid or duplicate fetch filename {filename}"
            );
            let sha256 = resource.string("sha256", true)?.to_ascii_lowercase();
            ensure!(
                sha256.len() == 64 && sha256.bytes().all(|b| b.is_ascii_hexdigit()),
                "invalid fetch SHA-256"
            );
            let urls = resource
                .list("urls")?
                .iter()
                .map(|&id| match g.node(id) {
                    Node::String(url) if !url.contains('\0') => Ok(url.clone()),
                    _ => bail!("invalid fetch URL"),
                })
                .collect::<Result<_>>()?;
            hash.update(&filename);
            hash.update([0]);
            hash.update(&sha256);
            hash.update([0]);
            fetch.push(Fetch {
                filename,
                sha256,
                urls,
            });
        }
        let mut deps = |key: &str, marker: &[u8]| -> Result<Vec<usize>> {
            hash.update(marker);
            obj.list(key)?
                .iter()
                .map(|&dep| {
                    let index = self.decode_package(g, dep, seen, depth + 1)?;
                    hash.update(&self.packages[index].hash);
                    Ok(index)
                })
                .collect()
        };
        let run = deps("runDeps", b"\0run\0")?;
        let build = deps("buildDeps", b"\0build\0")?;
        ensure!(
            !(script.trim().is_empty() && build.is_empty() && run.is_empty() && fetch.is_empty()),
            "empty package definition"
        );
        let index = self.packages.len();
        self.packages.push(Package {
            name: if name.is_empty() { "pkg".into() } else { name },
            script,
            fetch,
            run,
            build,
            hash: format!("{:x}", hash.finalize()),
        });
        seen.insert(id, Some(index));
        Ok(index)
    }
    pub fn closure(&self, roots: &[usize]) -> Vec<usize> {
        fn visit(recipe: &Recipe, id: usize, seen: &mut HashSet<usize>, out: &mut Vec<usize>) {
            if seen.insert(id) {
                for &dep in &recipe.packages[id].run {
                    visit(recipe, dep, seen, out);
                }
                out.push(id);
            }
        }
        let mut seen = HashSet::new();
        let mut out = Vec::new();
        for &root in roots {
            visit(self, root, &mut seen, &mut out);
        }
        out
    }
}
