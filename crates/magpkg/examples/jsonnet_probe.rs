//! Test driver for the C reference and pinned upstream language fixtures.
use anyhow::{Context, Result};
use magpkg::fetch::Imports;
use magpkg_jsonnet::{
    Graph, Node, NodeId,
    evaluation::{Importer, Source, evaluate},
};
use serde_json::{Value, json};
use std::{collections::HashMap, env, fs, io, path::PathBuf};

struct TestImports {
    files: Imports,
    directory: PathBuf,
}
impl Importer for TestImports {
    fn load(&mut self, from: &str, path: &str) -> Result<Source, String> {
        let mut source = self.files.load(from, path)?;
        if let Ok(relative) = std::path::Path::new(&source.name).strip_prefix(&self.directory) {
            source.name = relative.to_string_lossy().into_owned();
        }
        Ok(source)
    }

    fn ext_var(&mut self, name: &str) -> Result<Source, String> {
        let code = match name {
            "var1" => "'test'",
            "var2" => "{x:1,y:2}",
            _ => return Err(format!("undefined external variable: {name}")),
        };
        Ok(Source {
            name: format!("<ext:{name}>"),
            bytes: code.as_bytes().to_vec(),
        })
    }
}

// Number containers in breadth-first order. Scalars have value semantics.
// This representation preserves sharing and cycles without materializing repeated subtrees.
fn snapshot(graph: &Graph) -> Value {
    let mut known = HashMap::<NodeId, usize>::new();
    let mut queue = Vec::new();
    let mut edge = |id, queue: &mut Vec<_>| -> Value {
        match graph.node(id) {
            Node::Null => Value::Null,
            Node::Bool(v) => json!(v),
            Node::Number(v) => json!(v),
            Node::String(v) => json!(v),
            Node::Array(_) | Node::Object(_) => {
                let index = known.entry(id).or_insert_with(|| {
                    queue.push(id);
                    queue.len() - 1
                });
                json!({"ref": *index})
            }
        }
    };
    let root = edge(graph.root(), &mut queue);
    let mut nodes = Vec::new();
    while nodes.len() < queue.len() {
        let node = match graph.node(queue[nodes.len()]) {
            Node::Array(items) => {
                Value::Array(items.iter().map(|&id| edge(id, &mut queue)).collect())
            }
            Node::Object(fields) => Value::Object(
                fields
                    .iter()
                    .map(|(name, &id)| (name.clone(), edge(id, &mut queue)))
                    .collect(),
            ),
            _ => unreachable!("only containers are queued"),
        };
        nodes.push(node);
    }
    json!({"root":root,"nodes":nodes})
}

fn run() -> Result<()> {
    let mut args = env::args().skip(1);
    let name = args.next().context("expected a Jsonnet file")?;
    let mut bytes = fs::read(&name)?;
    if args.next().as_deref() == Some("--tla-fixture") {
        let mut call = b"(".to_vec();
        call.append(&mut bytes);
        call.extend_from_slice(b"\n)(var1='test',var2={x:1,y:2})");
        bytes = call;
    }
    let mut imports = TestImports {
        files: Imports::default(),
        directory: env::current_dir()?,
    };
    let graph = evaluate(Source { name, bytes }, &mut imports).map_err(anyhow::Error::msg)?;
    serde_json::to_writer(io::stdout().lock(), &snapshot(&graph))?;
    Ok(())
}

fn main() {
    if let Err(e) = run() {
        eprintln!("{e:#}");
        std::process::exit(1);
    }
}
