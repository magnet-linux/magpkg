use super::*;

fn quote(s: &str) -> String {
    serde_json::to_string(s)
        .expect("string serialization is infallible")
        .replace('\u{7f}', "\\u007f")
}
fn format_number(n: f64) -> String {
    if n.fract() == 0. {
        return format!("{n:.0}");
    }
    let sci = format!("{n:.16e}");
    let (mant, exp) = sci.split_once('e').unwrap();
    let exp: i32 = exp.parse().unwrap();
    if !(-4..17).contains(&exp) {
        return format!(
            "{}e{:+03}",
            mant.trim_end_matches('0').trim_end_matches('.'),
            exp
        );
    }
    let places = (16 - exp) as usize;
    format!("{n:.places$}")
        .trim_end_matches('0')
        .trim_end_matches('.')
        .into()
}
impl Vm<'_> {
    pub(super) fn display(&mut self, x: &V) -> Result<String> {
        if let Value::Str(s) = &**x {
            return Ok(s.clone());
        }
        self.render(x, &mut HashSet::new())
    }
    fn render(&mut self, x: &V, seen: &mut HashSet<*const Value>) -> Result<String> {
        if seen.len() >= 500 {
            return Err("maximum manifestation depth exceeded".into());
        }
        stacker::maybe_grow(128 * 1024, 2 * 1024 * 1024, || {
            let id = Rc::as_ptr(x);
            if !seen.insert(id) {
                return Err("cannot manifest cyclic value as text".into());
            }
            let s = match &**x {
                Value::Null => "null".into(),
                Value::Bool(b) => b.to_string(),
                Value::Num(n) => format_number(*n),
                Value::Str(s) => quote(s),
                Value::Array(xs) => {
                    let mut out = vec![];
                    for &t in xs {
                        let item = self.force(t)?;
                        out.push(self.render(&item, seen)?);
                    }
                    if out.is_empty() {
                        "[ ]".into()
                    } else {
                        format!("[{}]", out.join(", "))
                    }
                }
                Value::Obj(obj) => {
                    self.assertions(x)?;
                    let mut out = vec![];
                    for key in obj.keys(false) {
                        let item = self.get(x, &key)?;
                        out.push(format!("{}: {}", quote(&key), self.render(&item, seen)?));
                    }
                    if out.is_empty() {
                        "{ }".into()
                    } else {
                        format!("{{{}}}", out.join(", "))
                    }
                }
                _ => return Err("cannot manifest function".into()),
            };
            seen.remove(&id);
            Ok(s)
        })
    }
    pub(super) fn freeze(&mut self, root: V) -> Result<Graph> {
        // Allocate a node before visiting its children. A back edge can then
        // refer to that node while its fields are still being evaluated.
        let mut nodes = Vec::new();
        let mut seen = HashMap::new();
        let root = self.freeze_node(root, &mut nodes, &mut seen, 0)?;
        Ok(Graph { nodes, root })
    }

    fn freeze_node(
        &mut self,
        value: V,
        nodes: &mut Vec<Node>,
        seen: &mut HashMap<*const Value, (NodeId, V)>,
        depth: usize,
    ) -> Result<NodeId> {
        let address = Rc::as_ptr(&value);
        if let Some((id, _)) = seen.get(&address) {
            return Ok(*id);
        }
        if depth > 500 {
            return Err("maximum graph depth exceeded".into());
        }
        let id = NodeId(nodes.len());
        nodes.push(Node::Null);
        seen.insert(address, (id, value.clone()));
        nodes[id.0] = stacker::maybe_grow(128 * 1024, 2 * 1024 * 1024, || -> Result<Node> {
            Ok(match &*value {
                Value::Null => Node::Null,
                Value::Bool(b) => Node::Bool(*b),
                Value::Num(n) => Node::Number(*n),
                Value::Str(s) => Node::String(s.clone()),
                Value::Array(xs) => {
                    let mut out = Vec::with_capacity(xs.len());
                    for &t in xs {
                        let child = self.force(t)?;
                        out.push(self.freeze_node(child, nodes, seen, depth + 1)?);
                    }
                    Node::Array(out)
                }
                Value::Obj(obj) => {
                    self.assertions(&value)?;
                    let mut fields = BTreeMap::new();
                    for key in obj.keys(false) {
                        let child = self.get(&value, &key)?;
                        fields.insert(key, self.freeze_node(child, nodes, seen, depth + 1)?);
                    }
                    Node::Object(fields)
                }
                _ => return Err("couldn't manifest function as ValueGraph".into()),
            })
        })?;
        Ok(id)
    }
}
