//! Native Jsonnet evaluation into a graph with stable compound-value identity.
use std::collections::BTreeMap;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct NodeId(usize);

#[derive(Debug)]
pub enum Node {
    Null,
    Bool(bool),
    Number(f64),
    String(String),
    Array(Vec<NodeId>),
    Object(BTreeMap<String, NodeId>),
}

#[derive(Debug)]
pub struct Graph {
    nodes: Vec<Node>,
    root: NodeId,
}

impl Graph {
    pub fn root(&self) -> NodeId {
        self.root
    }
    pub fn node(&self, id: NodeId) -> &Node {
        &self.nodes[id.0]
    }
}

pub mod evaluation;
mod lexer;
mod parser;
mod pure;
mod runtime;

#[cfg(test)]
mod tests {
    use super::*;
    use crate::evaluation::{Importer, Source, evaluate};

    struct Files(Vec<(String, String)>);
    impl Importer for Files {
        fn load(&mut self, from: &str, path: &str) -> Result<Source, String> {
            self.0.push((from.into(), path.into()));
            let bytes = match path {
                "data" => b"{answer:42}".to_vec(),
                "raw" => vec![0, 255],
                "cycle" => b"local root = {again: import 'cycle'}; root".to_vec(),
                _ => return Err(format!("unknown import {path}")),
            };
            Ok(Source {
                name: path.into(),
                bytes,
            })
        }
    }
    fn run(s: &str, files: &mut Files) -> Result<Graph, String> {
        evaluate(
            Source {
                name: "main".into(),
                bytes: s.as_bytes().into(),
            },
            files,
        )
    }
    fn array(g: &Graph, n: NodeId) -> &[NodeId] {
        let Node::Array(xs) = g.node(n) else {
            panic!("expected array")
        };
        xs
    }
    fn field(g: &Graph, n: NodeId, k: &str) -> NodeId {
        let Node::Object(o) = g.node(n) else {
            panic!("expected object")
        };
        o[k]
    }
    fn num(g: &Graph, n: NodeId) -> f64 {
        let Node::Number(n) = g.node(n) else {
            panic!("expected number")
        };
        *n
    }
    #[test]
    fn inheritance_rebinds_receiver_and_preserves_visibility() {
        let g = run(
            r#"local base={x:1, y:self.x, never::error 'hidden'};
            local derived=base+{x+:2, lower:super.y, never: error 'also hidden'};
            [base,derived,{x:4,n:{inner:$.x}}]"#,
            &mut Files(vec![]),
        )
        .unwrap();
        let xs = array(&g, g.root());
        assert_eq!(num(&g, field(&g, xs[0], "y")), 1.);
        assert_eq!(num(&g, field(&g, xs[1], "lower")), 3.);
        assert_eq!(num(&g, field(&g, field(&g, xs[2], "n"), "inner")), 4.);
    }
    #[test]
    fn graph_retains_identity_and_distinct_allocations() {
        let g = run(
            "local p={id:1}, a=[p,p], recursive={back:[recursive]}; [a+a,{id:1},recursive]",
            &mut Files(vec![]),
        )
        .unwrap();
        let xs = array(&g, g.root());
        let a = array(&g, xs[0]);
        assert!(a.iter().all(|x| *x == a[0]));
        assert_ne!(a[0], xs[1]);
        assert_eq!(array(&g, field(&g, xs[2], "back")), &[xs[2]]);
    }
    #[test]
    fn imports_share_canonical_values_and_support_binary_and_cycles() {
        let mut files = Files(vec![]);
        let g = run(
            "[import 'data',import 'data',importbin 'raw',import 'cycle']",
            &mut files,
        )
        .unwrap();
        let xs = array(&g, g.root());
        assert_eq!(xs[0], xs[1]);
        assert_eq!(num(&g, array(&g, xs[2])[1]), 255.);
        assert_eq!(field(&g, xs[3], "again"), xs[3]);
        assert_eq!(files.0.iter().filter(|(_, p)| p == "data").count(), 1);
    }
    #[test]
    fn static_scope_errors_are_eager_and_object_fields_are_lazy() {
        for s in [
            "local never=undefined; true",
            "[super]",
            "{field:super}",
            "{local name='x', [name]: 1}",
        ] {
            assert!(run(s, &mut Files(vec![])).is_err(), "{s}");
        }
        let g = run(
            "local f(a,b=a+1)=b; ({doomed:error 'ignored',ok:f(a=2)}).ok",
            &mut Files(vec![]),
        )
        .unwrap();
        assert_eq!(num(&g, g.root()), 3.);
        assert!(
            run("{assert false: 'object failed'}", &mut Files(vec![]))
                .unwrap_err()
                .contains("object failed")
        );
    }
    #[test]
    fn recursive_values_obey_depth_limits_and_tail_calls_reuse_stack() {
        let mut files = Files(vec![]);
        let graph = run(
            "local loop(n,acc)=if n==0 then acc else loop(n-1,acc+1) tailstrict; loop(2000,0)",
            &mut files,
        )
        .unwrap();
        assert_eq!(num(&graph, graph.root()), 2000.);
        assert!(
            run("local x=x;x", &mut files)
                .unwrap_err()
                .contains("stack")
        );
        assert!(
            run("local f()=f(); f()", &mut files)
                .unwrap_err()
                .contains("stack")
        );
        assert!(
            run("local f()=[f(),f()]; f()", &mut files)
                .unwrap_err()
                .contains("depth")
        );
        let deeply_nested = "[".repeat(501) + "null" + &"]".repeat(501);
        assert!(
            run(&deeply_nested, &mut files)
                .unwrap_err()
                .contains("depth")
        );
    }

    fn yaml(text: &str) -> Result<Graph, String> {
        let literal = serde_json::to_string(text).unwrap();
        run(&format!("std.parseYaml({literal})"), &mut Files(vec![]))
    }

    #[test]
    fn yaml_streams_preserve_scalar_key_spelling_and_alias_identity() {
        let g = yaml("---\n001: &a [true, '2']\ncopy: *a\n---\nnull\n").unwrap();
        let docs = array(&g, g.root());
        assert_eq!(docs.len(), 2);
        let original = field(&g, docs[0], "001");
        assert_eq!(original, field(&g, docs[0], "copy"));
        let items = array(&g, original);
        assert!(matches!(g.node(items[0]), Node::Bool(true)));
        assert!(matches!(g.node(items[1]),Node::String(s) if s=="2"));
        assert!(matches!(g.node(docs[1]), Node::Null));
        let g = yaml("first: &p {build: p}\nsecond: *p").unwrap();
        assert_eq!(field(&g, g.root(), "first"), field(&g, g.root(), "second"));
        assert!(yaml("&loop [*loop]").is_err());
    }

    #[test]
    fn nested_yaml_aliases_share_each_level() {
        let levels = 60;
        let mut source = String::from("- &a0 {build: p}\n");
        for level in 1..levels {
            let prev = level - 1;
            source.push_str(&format!("- &a{level} [*a{prev}, *a{prev}]\n"));
        }
        let g = yaml(&source).unwrap();
        let chain = array(&g, g.root());
        assert_eq!(chain.len(), levels);
        for level in 1..levels {
            assert_eq!(
                array(&g, chain[level]),
                &[chain[level - 1], chain[level - 1]]
            );
        }
        // One node per anchor plus the document sequence and 'build' string.
        assert_eq!(g.nodes.len(), levels + 2);
    }

    #[test]
    fn stdlib_unicode_and_comprehensions() {
        let g = run(
            r#"{prefix:'λ', map: { [k]: self.prefix + k for k in ['β'] } + {prefix:'λ'},
             text: std.join('-', [std.char(i) for i in std.range(65,68) if i%2==0])}"#,
            &mut Files(vec![]),
        )
        .unwrap();
        assert!(matches!(g.node(field(&g,g.root(),"text")),Node::String(s) if s=="B-D"));
        assert!(
            matches!(g.node(field(&g,field(&g,g.root(),"map"),"β")),Node::String(s) if s=="λβ")
        );
    }
}
