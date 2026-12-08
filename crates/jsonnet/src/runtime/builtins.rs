use super::*;
use serde_json::Value as Json;

// The remaining library functions are defined by std.jsonnet.
const BUILTINS: &[(&str, &str)] = &[
    ("makeArray", "sz func"),
    ("pow", "x n"),
    ("floor", "x"),
    ("ceil", "x"),
    ("sqrt", "x"),
    ("sin", "x"),
    ("cos", "x"),
    ("tan", "x"),
    ("asin", "x"),
    ("acos", "x"),
    ("atan", "x"),
    ("type", "x"),
    ("filter", "func arr"),
    ("objectHasEx", "obj f inc_hidden"),
    ("length", "x"),
    ("objectFieldsEx", "obj inc_hidden"),
    ("codepoint", "str"),
    ("char", "n"),
    ("log", "n"),
    ("exp", "n"),
    ("mantissa", "n"),
    ("exponent", "n"),
    ("modulo", "a b"),
    ("extVar", "x"),
    ("stripChars", "str chars"),
    ("lstripChars", "str chars"),
    ("rstripChars", "str chars"),
    ("sha1", "s"),
    ("sha256", "s"),
    ("sha512", "s"),
    ("sha3", "s"),
    ("primitiveEquals", "a b"),
    ("native", "name"),
    ("md5", "str"),
    ("trace", "str rest"),
    ("splitLimit", "str c maxsplits"),
    ("substr", "str from len"),
    ("range", "from to"),
    ("strReplace", "str from to"),
    ("asciiLower", "str"),
    ("asciiUpper", "str"),
    ("join", "sep arr"),
    ("parseJson", "str"),
    ("parseYaml", "str"),
    ("encodeUTF8", "str"),
    ("decodeUTF8", "arr"),
    ("atan2", "y x"),
    ("hypot", "a b"),
    ("objectRemoveKey", "obj key"),
];
impl Vm<'_> {
    pub(super) fn builtin_layer(&self) -> V {
        self.constants(
            BUILTINS
                .iter()
                .map(|&(n, p)| (n.into(), val(Value::Builtin(n, p)))),
            2,
        )
    }
    fn import_data(&mut self, x: Json) -> Result<V> {
        stacker::maybe_grow(128 * 1024, 2 * 1024 * 1024, || {
            Ok(match x {
                Json::Null => val(Value::Null),
                Json::Bool(b) => val(Value::Bool(b)),
                Json::Number(n) => number(n.as_f64().ok_or("number out of range")?)?,
                Json::String(s) => val(Value::Str(s)),
                Json::Array(xs) => {
                    let mut ts = Vec::with_capacity(xs.len());
                    for x in xs {
                        let v = self.import_data(x)?;
                        ts.push(self.ready(v));
                    }
                    val(Value::Array(ts))
                }
                Json::Object(xs) => {
                    let mut fields = vec![];
                    for (k, x) in xs {
                        fields.push((k, self.import_data(x)?));
                    }
                    self.constants(fields, 1)
                }
            })
        })
    }
    fn eager_argument(&mut self, x: &V, decode: bool) -> Result<Json> {
        Ok(match &**x {
            Value::Str(s) => Json::String(s.clone()),
            Value::Num(n) => Json::from(*n),
            Value::Bool(b) => Json::Bool(*b),
            Value::Null => Json::Null,
            Value::Array(xs) if decode => {
                let mut out = Vec::with_capacity(xs.len());
                for &t in xs {
                    out.push(Json::from(self.force(t)?.num()?));
                }
                Json::Array(out)
            }
            _ => return Err(format!("expected primitive argument, got {}", x.kind())),
        })
    }
    pub(super) fn builtin(&mut self, name: &str, args: &[V], loc: &Location) -> Result<V> {
        let a = &args[0];
        Ok(match name {
            "type" => val(Value::Str(a.kind().into())),
            "parseYaml" => self.parse_yaml(a.string()?)?,
            "length" => {
                let len = match &**a {
                    Value::Array(xs) => xs.len(),
                    Value::Obj(o) => o.keys(false).len(),
                    Value::Str(s) => s.chars().count(),
                    Value::Closure(_, _) | Value::Builtin(_, _) => a.arity()?,
                    _ => return Err("length requires array, object, string or function".into()),
                };
                number(len as f64)?
            }
            "objectHasEx" => {
                let obj = a.obj()?;
                val(Value::Bool(obj.has(
                    obj.layers.len(),
                    args[1].string()?,
                    args[2].boolean()?,
                )))
            }
            "objectFieldsEx" => {
                let names = a.obj()?.keys(args[1].boolean()?);
                val(Value::Array(
                    names
                        .into_iter()
                        .map(|s| self.ready(val(Value::Str(s))))
                        .collect(),
                ))
            }
            "objectRemoveKey" => {
                let obj = a.obj()?;
                let mut layers = obj.layers.clone();
                layers.push(Rc::new(Layer {
                    omitted: Some((args[1].string()?.into(), layers.len())),
                    ..Default::default()
                }));
                Object::wrap(layers)
            }
            "makeArray" => {
                let n = usize::try_from(a.integer()?)
                    .map_err(|_| "makeArray requires nonnegative size")?;
                let f = &args[1];
                if f.arity()? != 1 {
                    return Err("makeArray requires a unary function".into());
                }
                let mut xs = Vec::new();
                xs.try_reserve(n).map_err(|_| "array too large")?;
                for i in 0..n {
                    let t = self.ready(number(i as f64)?);
                    xs.push(self.store(Thunk::Apply(f.clone(), t)));
                }
                val(Value::Array(xs))
            }
            "filter" => {
                a.arity()?;
                let mut xs = vec![];
                for &t in args[1].array()? {
                    if self.invoke(a, vec![(None, t)], false, loc)?.boolean()? {
                        xs.push(t);
                    }
                }
                val(Value::Array(xs))
            }
            "primitiveEquals" => val(Value::Bool(primitive_equal(a, &args[1])?)),
            "native" => {
                a.string()?;
                val(Value::Null)
            }
            "extVar" => {
                let name = a.string()?;
                let t = if let Some(&t) = self.external.get(name) {
                    t
                } else {
                    let source = self.importer.ext_var(name)?;
                    let t = self.code(&source)?;
                    self.external.insert(name.into(), t);
                    t
                };
                self.force(t)?
            }
            "trace" => {
                eprintln!("TRACE: {}:{} {}", loc.file, loc.line, a.string()?);
                args[1].clone()
            }
            "join" => {
                let arr = args[1].array()?;
                match &**a {
                    Value::Str(sep) => {
                        let mut out = String::new();
                        let mut first = true;
                        for &t in arr {
                            let v = self.force(t)?;
                            if matches!(&*v, Value::Null) {
                                continue;
                            }
                            if !first {
                                out.push_str(sep);
                            }
                            out.push_str(v.string()?);
                            first = false;
                        }
                        val(Value::Str(out))
                    }
                    Value::Array(sep) => {
                        let mut out = vec![];
                        let mut first = true;
                        for &t in arr {
                            let v = self.force(t)?;
                            if matches!(&*v, Value::Null) {
                                continue;
                            }
                            if !first {
                                out.extend(sep);
                            }
                            out.extend(v.array()?);
                            first = false;
                        }
                        val(Value::Array(out))
                    }
                    _ => return Err("join requires a string or array separator".into()),
                }
            }
            _ => {
                let data = args
                    .iter()
                    .map(|v| self.eager_argument(v, name == "decodeUTF8"))
                    .collect::<Result<Vec<_>>>()?;
                self.import_data(crate::pure::apply(name, &data)?)?
            }
        })
    }
}
