use crate::{
    Graph, Node, NodeId,
    evaluation::{Importer, Source},
    lexer::Location,
    parser::{self, Ast, Bindings, Clauses, E, Params},
};
use std::{
    cell::{Cell, RefCell},
    collections::{BTreeMap, BTreeSet, HashMap, HashSet},
    rc::Rc,
};

mod builtins;
mod manifest;
mod yaml;
type Result<T> = std::result::Result<T, String>;
type V = Rc<Value>;
type EnvId = usize;
type ThunkId = usize;
type Arguments = Vec<(Option<String>, ThunkId)>;

enum Value {
    Null,
    Bool(bool),
    Num(f64),
    Str(String),
    Array(Vec<ThunkId>),
    Obj(Object),
    Closure(E, EnvId),
    Builtin(&'static str, &'static str),
}
fn val(value: Value) -> V {
    Rc::new(value)
}
fn number(n: f64) -> Result<V> {
    if n.is_finite() {
        Ok(val(Value::Num(n)))
    } else {
        Err("numeric result is not finite".into())
    }
}
impl Value {
    fn kind(&self) -> &'static str {
        match self {
            Self::Null => "null",
            Self::Bool(_) => "boolean",
            Self::Num(_) => "number",
            Self::Str(_) => "string",
            Self::Array(_) => "array",
            Self::Obj(_) => "object",
            _ => "function",
        }
    }
    fn mismatch(&self, expected: &str) -> String {
        format!("expected {expected}, got {}", self.kind())
    }
    fn num(&self) -> Result<f64> {
        if let Self::Num(n) = self {
            Ok(*n)
        } else {
            Err(self.mismatch("number"))
        }
    }
    fn integer(&self) -> Result<i64> {
        let n = self.num()?;
        if n.abs() > 9_007_199_254_740_991. {
            return Err("number outside safe integer range".into());
        }
        Ok(n as i64)
    }
    fn string(&self) -> Result<&str> {
        if let Self::Str(s) = self {
            Ok(s)
        } else {
            Err(self.mismatch("string"))
        }
    }
    fn boolean(&self) -> Result<bool> {
        if let Self::Bool(b) = self {
            Ok(*b)
        } else {
            Err(self.mismatch("boolean"))
        }
    }
    fn array(&self) -> Result<&[ThunkId]> {
        if let Self::Array(xs) = self {
            Ok(xs)
        } else {
            Err(self.mismatch("array"))
        }
    }
    fn obj(&self) -> Result<&Object> {
        if let Self::Obj(o) = self {
            Ok(o)
        } else {
            Err(self.mismatch("object"))
        }
    }
    fn arity(&self) -> Result<usize> {
        match self {
            Self::Closure(e, _) => {
                let Ast::Function(ps, _) = &e.kind else {
                    unreachable!()
                };
                Ok(ps.len())
            }
            Self::Builtin(_, params) => Ok(params.split_whitespace().count()),
            _ => Err(self.mismatch("function")),
        }
    }
}

enum Thunk {
    Ready(V),
    Expr(E, EnvId),
    Apply(V, ThunkId),
    Busy,
}
struct Scope {
    parent: Option<EnvId>,
    bindings: Vec<(String, ThunkId)>,
    receiver: Option<(V, usize)>,
    root: Option<V>,
}
struct Entry {
    body: FieldBody,
    visibility: u8,
}
enum FieldBody {
    Expr(E, EnvId, bool),
    Constant(V),
}
#[derive(Default)]
struct Layer {
    fields: BTreeMap<String, Entry>,
    locals: Bindings,
    assertions: Vec<(E, EnvId)>,
    // Only skip layers belonging to the operand of objectRemoveKey.
    omitted: Option<(String, usize)>,
}
struct Object {
    layers: Vec<Rc<Layer>>,
    checked: Cell<bool>,
    cache: RefCell<HashMap<(usize, String), ThunkId>>,
}
impl Object {
    fn wrap(layers: Vec<Rc<Layer>>) -> V {
        val(Value::Obj(Self {
            layers,
            checked: Cell::new(false),
            cache: RefCell::new(HashMap::new()),
        }))
    }
    fn field(&self, mut limit: usize, key: &str) -> Option<(usize, &Entry)> {
        while limit > 0 {
            limit -= 1;
            let layer = &self.layers[limit];
            if let Some((k, count)) = &layer.omitted
                && k == key
            {
                limit -= count;
                continue;
            }
            if let Some(entry) = layer.fields.get(key) {
                return Some((limit, entry));
            }
        }
        None
    }
    fn has(&self, mut limit: usize, key: &str, all: bool) -> bool {
        let mut found = false;
        while let Some((i, entry)) = self.field(limit, key) {
            found = true;
            if all || entry.visibility == 3 {
                return true;
            }
            if entry.visibility == 2 {
                return false;
            }
            limit = i;
        }
        found
    }
    fn keys(&self, all: bool) -> Vec<String> {
        let keys: BTreeSet<_> = self.layers.iter().flat_map(|l| l.fields.keys()).collect();
        keys.into_iter()
            .filter(|k| self.has(self.layers.len(), k, all))
            .cloned()
            .collect()
    }
}

// Environments and thunks use arena indices so cycles have no ownership cycles.
pub(crate) struct Vm<'a> {
    importer: &'a mut dyn Importer,
    scopes: Vec<Scope>,
    thunks: Vec<Thunk>,
    std: Option<V>,
    loaded: HashMap<(String, String), ThunkId>,
    resolved: HashMap<(String, String), Rc<Source>>,
    external: HashMap<String, ThunkId>,
    depth: usize,
}
impl<'a> Vm<'a> {
    pub(crate) fn new(importer: &'a mut dyn Importer) -> Self {
        Self {
            importer,
            scopes: vec![],
            thunks: vec![],
            std: None,
            loaded: HashMap::new(),
            resolved: HashMap::new(),
            external: HashMap::new(),
            depth: 0,
        }
    }
    pub(crate) fn run(mut self, source: Source) -> Result<Graph> {
        let env = self.scope(None);
        let library = parser::parse("std.jsonnet", include_str!("../std.jsonnet"))?;
        let base = self.eval(library, env)?;
        let primitives = self.builtin_layer();
        self.std = Some(self.combine(&base, &primitives)?);
        let main = self.code(&source)?;
        self.loaded
            .insert(("import".into(), source.name.clone()), main);
        let mut root = self.force(main)?;
        if root.kind() == "function" {
            root = self.invoke(
                &root,
                vec![],
                false,
                &Location {
                    file: source.name.into(),
                    line: 1,
                    column: 1,
                },
            )?;
        }
        self.freeze(root)
    }
    fn scope(&mut self, parent: Option<EnvId>) -> EnvId {
        let obj = parent.and_then(|p| self.scopes[p].receiver.clone());
        let root = parent.and_then(|p| self.scopes[p].root.clone());
        let id = self.scopes.len();
        self.scopes.push(Scope {
            parent,
            bindings: vec![],
            receiver: obj,
            root,
        });
        id
    }
    fn store(&mut self, t: Thunk) -> ThunkId {
        let id = self.thunks.len();
        self.thunks.push(t);
        id
    }
    fn ready(&mut self, v: V) -> ThunkId {
        self.store(Thunk::Ready(v))
    }
    fn lazy(&mut self, e: &E, env: EnvId) -> ThunkId {
        self.store(Thunk::Expr(e.clone(), env))
    }
    fn locals(&mut self, bs: &Bindings, env: EnvId) {
        for (n, e) in bs {
            let t = self.lazy(e, env);
            self.scopes[env].bindings.push((n.clone(), t));
        }
    }
    fn local_scope(&mut self, object: &V, layer: usize, outer: EnvId) -> EnvId {
        let env = self.scope(Some(outer));
        self.scopes[env].receiver = Some((object.clone(), layer));
        self.scopes[env].root.get_or_insert_with(|| object.clone());
        self.locals(&object.obj().unwrap().layers[layer].locals, env);
        env
    }
    fn resolve(&self, mut env: EnvId, name: &str) -> Result<ThunkId> {
        loop {
            let scope = &self.scopes[env];
            if let Some((_, t)) = scope.bindings.iter().find(|(k, _)| k == name) {
                return Ok(*t);
            }
            env = scope
                .parent
                .ok_or_else(|| format!("Unknown variable: {name}"))?;
        }
    }
    fn force(&mut self, id: ThunkId) -> Result<V> {
        if let Thunk::Ready(v) = &self.thunks[id] {
            return Ok(v.clone());
        }
        let v = match std::mem::replace(&mut self.thunks[id], Thunk::Busy) {
            Thunk::Expr(e, env) => self.eval(e, env)?,
            Thunk::Apply(f, a) => self.invoke(
                &f,
                vec![(None, a)],
                false,
                &Location {
                    file: "std.jsonnet".into(),
                    line: 1,
                    column: 1,
                },
            )?,
            _ => return Err("stack overflow while evaluating a recursive thunk".into()),
        };
        self.thunks[id] = Thunk::Ready(v.clone());
        Ok(v)
    }
    fn code(&mut self, source: &Source) -> Result<ThunkId> {
        let text =
            std::str::from_utf8(&source.bytes).map_err(|e| format!("{}: {e}", source.name))?;
        let e = parser::parse(&source.name, text)?;
        let env = self.scope(None);
        let file = self.constants(
            [("thisFile".into(), val(Value::Str(source.name.clone())))],
            2,
        );
        let std = self.combine(&self.std.clone().unwrap(), &file)?;
        let t = self.ready(std);
        self.scopes[env].bindings.push(("std".into(), t));
        Ok(self.lazy(&e, env))
    }
    fn import(&mut self, kind: &str, path: &str, from: &str) -> Result<V> {
        let origin = (from.to_owned(), path.to_owned());
        let src = if let Some(s) = self.resolved.get(&origin) {
            s.clone()
        } else {
            let s = Rc::new(self.importer.load(from, path)?);
            self.resolved.insert(origin, s.clone());
            s
        };
        let key = (kind.into(), src.name.clone());
        if let Some(&t) = self.loaded.get(&key) {
            return self.force(t);
        }
        let t = match kind {
            "import" => self.code(&src)?,
            "importstr" => {
                let s =
                    std::str::from_utf8(&src.bytes).map_err(|e| format!("{}: {e}", src.name))?;
                self.ready(val(Value::Str(s.into())))
            }
            _ => {
                let xs = src
                    .bytes
                    .iter()
                    .map(|&n| self.ready(val(Value::Num(n.into()))))
                    .collect();
                self.ready(val(Value::Array(xs)))
            }
        };
        self.loaded.insert(key, t);
        self.force(t)
    }
    fn constants(&self, fields: impl IntoIterator<Item = (String, V)>, visibility: u8) -> V {
        let fields = fields
            .into_iter()
            .map(|(k, v)| {
                (
                    k,
                    Entry {
                        body: FieldBody::Constant(v),
                        visibility,
                    },
                )
            })
            .collect();
        Object::wrap(vec![Rc::new(Layer {
            fields,
            ..Default::default()
        })])
    }
    fn assertions(&mut self, v: &V) -> Result<()> {
        let obj = v.obj()?;
        if !obj.checked.replace(true) {
            for (idx, l) in obj.layers.iter().enumerate().rev() {
                for (a, outer) in &l.assertions {
                    let env = self.local_scope(v, idx, *outer);
                    self.eval(a.clone(), env)?;
                }
            }
        }
        Ok(())
    }
    fn lookup(&mut self, v: &V, limit: usize, key: &str) -> Result<V> {
        let obj = v.obj()?;
        self.assertions(v)?;
        let (idx, field) = obj
            .field(limit, key)
            .ok_or_else(|| format!("field does not exist: {key}"))?;
        let FieldBody::Expr(body, parent, add) = &field.body else {
            let FieldBody::Constant(v) = &field.body else {
                unreachable!()
            };
            return Ok(v.clone());
        };
        let cache_key = (idx, key.to_owned());
        let cached = obj.cache.borrow().get(&cache_key).copied();
        if let Some(id) = cached {
            return self.force(id);
        }
        let env = self.local_scope(v, idx, *parent);
        let id = self.store(Thunk::Busy);
        obj.cache.borrow_mut().insert(cache_key, id);
        let mut result = self.eval(body.clone(), env)?;
        if *add && obj.has(idx, key, true) {
            let base = self.lookup(v, idx, key)?;
            result = self.combine(&base, &result)?;
        }
        self.thunks[id] = Thunk::Ready(result.clone());
        Ok(result)
    }
    fn get(&mut self, v: &V, key: &str) -> Result<V> {
        self.lookup(v, v.obj()?.layers.len(), key)
    }
    fn combine(&mut self, a: &V, b: &V) -> Result<V> {
        Ok(match (&**a, &**b) {
            (Value::Num(x), Value::Num(y)) => return number(x + y),
            (Value::Obj(x), Value::Obj(y)) => {
                Object::wrap(x.layers.iter().chain(&y.layers).cloned().collect())
            }
            (Value::Array(x), Value::Array(y)) => {
                val(Value::Array(x.iter().chain(y).copied().collect()))
            }
            (Value::Str(_), _) | (_, Value::Str(_)) => {
                let mut s = self.display(a)?;
                s.push_str(&self.display(b)?);
                val(Value::Str(s))
            }
            _ => return Err(format!("cannot add {} and {}", a.kind(), b.kind())),
        })
    }
    fn expand(&mut self, cs: &Clauses, env: EnvId) -> Result<Vec<EnvId>> {
        let mut envs = vec![env];
        for (name, expr) in cs {
            let mut next = vec![];
            for env in envs {
                let seq = self.eval(expr.clone(), env)?;
                if let Some(name) = name {
                    for &t in seq.array()? {
                        let inner = self.scope(Some(env));
                        self.scopes[inner].bindings.push((name.clone(), t));
                        next.push(inner);
                    }
                } else if seq.boolean()? {
                    next.push(env);
                }
            }
            envs = next;
        }
        Ok(envs)
    }
    fn eval(&mut self, e: E, env: EnvId) -> Result<V> {
        if self.depth >= 500 {
            return Err(e.loc.error("maximum evaluation stack depth exceeded"));
        }
        self.depth += 1;
        let loc = e.loc.clone();
        let result = stacker::maybe_grow(128 * 1024, 2 * 1024 * 1024, || self.eval_inner(e, env));
        self.depth -= 1;
        result.map_err(|s| {
            if s.starts_with("RUNTIME ERROR:") {
                s
            } else {
                format!("RUNTIME ERROR: {}", loc.error(s))
            }
        })
    }
    fn eval_inner(&mut self, mut e: E, mut env: EnvId) -> Result<V> {
        loop {
            return Ok(match &e.kind {
                Ast::Null => val(Value::Null),
                Ast::Bool(b) => val(Value::Bool(*b)),
                Ast::Num(n) => number(*n)?,
                Ast::Str(s) => val(Value::Str(s.clone())),
                Ast::Var(name) => match name.as_str() {
                    "self" => {
                        self.scopes[env]
                            .receiver
                            .clone()
                            .ok_or("self outside object")?
                            .0
                    }
                    "$" => self.scopes[env].root.clone().ok_or("$ outside object")?,
                    _ => self.force(self.resolve(env, name)?)?,
                },
                Ast::Paren(body) => {
                    e = body.clone();
                    continue;
                }
                Ast::Local(bs, body) => {
                    env = self.scope(Some(env));
                    self.locals(bs, env);
                    e = body.clone();
                    continue;
                }
                Ast::If(c, t, f) => {
                    e = if self.eval(c.clone(), env)?.boolean()? {
                        t
                    } else {
                        f
                    }
                    .clone();
                    continue;
                }
                Ast::Assert(c, msg, body) => {
                    if !self.eval(c.clone(), env)?.boolean()? {
                        let message = if let Some(msg) = msg {
                            let v = self.eval(msg.clone(), env)?;
                            self.display(&v)?
                        } else {
                            "Assertion failed.".into()
                        };
                        return Err(e.loc.error(message));
                    }
                    if let Some(b) = body {
                        e = b.clone();
                        continue;
                    }
                    val(Value::Null)
                }
                Ast::Error(msg) => {
                    let v = self.eval(msg.clone(), env)?;
                    return Err(e.loc.error(self.display(&v)?));
                }
                Ast::Import(kind, path) => self.import(kind, path, &e.loc.file)?,
                Ast::Function(_, _) => val(Value::Closure(e.clone(), env)),
                Ast::Call(func, args, strict) => {
                    let f = self.eval(func.clone(), env)?;
                    let args = args
                        .iter()
                        .map(|(n, a)| (n.clone(), self.lazy(a, env)))
                        .collect();
                    if *strict && let Value::Closure(body, outer) = &*f {
                        let Ast::Function(ps, body) = &body.kind else {
                            unreachable!()
                        };
                        env = self.arguments(ps, *outer, args, true)?;
                        e = body.clone();
                        continue;
                    }
                    self.invoke(&f, args, *strict, &e.loc)?
                }
                Ast::Array(xs, cs) => {
                    let envs = self.expand(cs, env)?;
                    let mut ts = vec![];
                    for inner in envs {
                        for x in xs {
                            ts.push(self.lazy(x, inner));
                        }
                    }
                    val(Value::Array(ts))
                }
                Ast::Object(def, cs) => {
                    let mut layer = Layer {
                        locals: def.locals.clone(),
                        assertions: def.asserts.iter().map(|e| (e.clone(), env)).collect(),
                        ..Default::default()
                    };
                    for inner in self.expand(cs, env)? {
                        for f in &def.fields {
                            let key = self.eval(f.key.clone(), inner)?;
                            if matches!(&*key, Value::Null) {
                                continue;
                            }
                            let key = key.string()?;
                            let entry = Entry {
                                body: FieldBody::Expr(f.value.clone(), inner, f.add),
                                visibility: f.visibility,
                            };
                            if layer.fields.insert(key.into(), entry).is_some() {
                                return Err(format!("duplicate field name: {key}"));
                            }
                        }
                    }
                    Object::wrap(vec![Rc::new(layer)])
                }
                Ast::Index(obj, key) => {
                    if is_super(obj) {
                        let (obj, limit) = self.scopes[env]
                            .receiver
                            .clone()
                            .ok_or("super outside object")?;
                        let k = self.eval(key.clone(), env)?;
                        self.lookup(&obj, limit, k.string()?)?
                    } else {
                        let obj = self.eval(obj.clone(), env)?;
                        let key = self.eval(key.clone(), env)?;
                        match &*obj {
                            Value::Obj(_) => self.get(&obj, key.string()?)?,
                            Value::Array(xs) => {
                                let n = key.num()?;
                                if n.fract() != 0. || n < 0. {
                                    return Err("array index out of bounds or not integer".into());
                                }
                                self.force(*xs.get(n as usize).ok_or("array index out of bounds")?)?
                            }
                            Value::Str(s) => {
                                let n = usize::try_from(key.integer()?)
                                    .map_err(|_| "string index out of bounds")?;
                                val(Value::Str(
                                    s.chars()
                                        .nth(n)
                                        .ok_or("string index out of bounds")?
                                        .to_string(),
                                ))
                            }
                            _ => return Err("indexing requires object, array or string".into()),
                        }
                    }
                }
                Ast::Slice(a, xs) => {
                    let mut args = vec![self.eval(a.clone(), env)?];
                    for x in xs {
                        args.push(if let Some(x) = x {
                            self.eval(x.clone(), env)?
                        } else {
                            val(Value::Null)
                        });
                    }
                    self.std_call("slice", args, &e.loc)?
                }
                Ast::Binary(op, a, b) => self.binary(op, a, b, env, &e.loc)?,
                Ast::Unary(op, x) => {
                    let x = self.eval(x.clone(), env)?;
                    match op.as_str() {
                        "!" => val(Value::Bool(!x.boolean()?)),
                        "~" => number((!x.integer()?) as f64)?,
                        "-" => number(-x.num()?)?,
                        _ => number(x.num()?)?,
                    }
                }
            });
        }
    }
    fn arguments(
        &mut self,
        ps: &Params,
        outer: EnvId,
        args: Arguments,
        strict: bool,
    ) -> Result<EnvId> {
        let env = self.scope(Some(outer));
        let bound = bind_arguments(ps.iter().map(|p| p.0.as_str()), args)?;
        for ((name, default), arg) in ps.iter().zip(bound) {
            let t = if let Some(t) = arg {
                t
            } else {
                self.lazy(
                    default
                        .as_ref()
                        .ok_or_else(|| format!("function parameter {name} not bound in call"))?,
                    env,
                )
            };
            self.scopes[env].bindings.push((name.clone(), t));
        }
        if strict {
            for i in 0..ps.len() {
                self.force(self.scopes[env].bindings[i].1)?;
            }
        }
        Ok(env)
    }
    fn invoke(&mut self, f: &V, mut args: Arguments, strict: bool, loc: &Location) -> Result<V> {
        match &**f {
            Value::Closure(e, outer) => {
                let Ast::Function(ps, b) = &e.kind else {
                    unreachable!()
                };
                let env = self.arguments(ps, *outer, args, strict)?;
                self.eval(b.clone(), env)
            }
            Value::Builtin(name, params) => {
                for (n, _) in &mut args {
                    if let Some(n) = n {
                        if n == "x" && matches!(*name, "exp" | "log" | "exponent" | "mantissa") {
                            *n = "n".into();
                        }
                        if n == "s" && *name == "md5" {
                            *n = "str".into();
                        }
                    }
                }
                let bound = bind_arguments(params.split_whitespace(), args)?;
                let vals = bound
                    .into_iter()
                    .map(|t| self.force(t.ok_or("missing builtin argument")?))
                    .collect::<Result<Vec<_>>>()?;
                self.builtin(name, &vals, loc)
            }
            _ => Err(f.mismatch("function")),
        }
    }
    fn std_call(&mut self, name: &str, vals: Vec<V>, loc: &Location) -> Result<V> {
        let std = self.std.clone().unwrap();
        let f = self.get(&std, name)?;
        let args = vals.into_iter().map(|v| (None, self.ready(v))).collect();
        self.invoke(&f, args, false, loc)
    }
    fn binary(&mut self, op: &str, left: &E, right: &E, env: EnvId, loc: &Location) -> Result<V> {
        let a = self.eval(left.clone(), env)?;
        match op {
            "&&" if !a.boolean()? => return Ok(a),
            "||" if a.boolean()? => return Ok(a),
            "in" if is_super(right) => {
                let (o, limit) = self.scopes[env]
                    .receiver
                    .as_ref()
                    .ok_or("super outside object")?;
                return Ok(val(Value::Bool(o.obj()?.has(*limit, a.string()?, true))));
            }
            _ => {}
        }
        let b = self.eval(right.clone(), env)?;
        Ok(match op {
            "+" => self.combine(&a, &b)?,
            "-" => number(a.num()? - b.num()?)?,
            "*" => number(a.num()? * b.num()?)?,
            "/" => {
                if b.num()? == 0. {
                    return Err("division by zero".into());
                }
                number(a.num()? / b.num()?)?
            }
            "%" => self.std_call("mod", vec![a, b], loc)?,
            "&&" | "||" => val(Value::Bool(b.boolean()?)),
            "in" => {
                let obj = b.obj()?;
                val(Value::Bool(obj.has(obj.layers.len(), a.string()?, true)))
            }
            "==" | "!=" => {
                let eq = match (&*a, &*b) {
                    (Value::Array(_), Value::Array(_)) | (Value::Obj(_), Value::Obj(_)) => {
                        self.std_call("equals", vec![a, b], loc)?.boolean()?
                    }
                    _ => primitive_equal(&a, &b)?,
                };
                val(Value::Bool(eq == (op == "==")))
            }
            "<" | "<=" | ">" | ">=" => {
                let cmp = match (&*a, &*b) {
                    (Value::Str(x), Value::Str(y)) => x.cmp(y),
                    (Value::Num(x), Value::Num(y)) => x.partial_cmp(y).unwrap(),
                    (Value::Array(_), Value::Array(_)) => self
                        .std_call("__compare_array", vec![a, b], loc)?
                        .num()?
                        .partial_cmp(&0.)
                        .unwrap(),
                    _ => return Err(format!("cannot compare {} and {}", a.kind(), b.kind())),
                };
                val(Value::Bool(match op {
                    "<" => cmp.is_lt(),
                    "<=" => cmp.is_le(),
                    ">" => cmp.is_gt(),
                    _ => cmp.is_ge(),
                }))
            }
            _ => {
                let x = a.integer()?;
                let y = b.integer()?;
                let n = match op {
                    "&" => x & y,
                    "|" => x | y,
                    "^" => x ^ y,
                    "<<" | ">>" if y < 0 => return Err("shift by negative exponent".into()),
                    "<<" => {
                        let s = y as u32 % 64;
                        if s > 0 && x.unsigned_abs() >= (1u64 << (63 - s)) {
                            return Err("numeric value outside safe integer range".into());
                        }
                        x.wrapping_shl(s)
                    }
                    ">>" => x.wrapping_shr(y as u32),
                    _ => unreachable!(),
                };
                number(n as f64)?
            }
        })
    }
}
fn is_super(e: &E) -> bool {
    matches!(&e.kind,Ast::Var(n) if n=="super")
}
fn primitive_equal(a: &V, b: &V) -> Result<bool> {
    Ok(match (&**a, &**b) {
        (Value::Null, Value::Null) => true,
        (Value::Bool(x), Value::Bool(y)) => x == y,
        (Value::Num(x), Value::Num(y)) => x == y,
        (Value::Str(x), Value::Str(y)) => x == y,
        _ if a.kind() != b.kind() => false,
        _ => return Err(format!("cannot test primitive equality of {}", a.kind())),
    })
}
fn bind_arguments<'a>(
    params: impl Iterator<Item = &'a str>,
    args: Arguments,
) -> Result<Vec<Option<ThunkId>>> {
    let names: Vec<_> = params.collect();
    let mut result = vec![None; names.len()];
    for (i, (name, t)) in args.into_iter().enumerate() {
        let idx = if let Some(n) = name {
            names
                .iter()
                .position(|p| **p == n)
                .ok_or_else(|| format!("function has no parameter {n}"))?
        } else {
            i
        };
        let slot = result.get_mut(idx).ok_or("too many arguments")?;
        if slot.replace(t).is_some() {
            return Err(format!("duplicate parameter binding: {}", names[idx]));
        }
    }
    Ok(result)
}
