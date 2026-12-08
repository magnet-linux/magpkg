use crate::lexer::{Kind, Location, Token, scan};
use std::{collections::HashSet, rc::Rc};

pub(crate) type E = Rc<Expr>;
pub(crate) type Bindings = Vec<(String, E)>;
pub(crate) type Params = Vec<(String, Option<E>)>;
pub(crate) type Args = Vec<(Option<String>, E)>;

pub(crate) struct Expr {
    pub loc: Location,
    pub kind: Ast,
}
impl Drop for Expr {
    fn drop(&mut self) {
        // Parsing postfix chains is iterative. An invalid input can still
        // construct a deep tree before static checking rejects it.
        let kind = std::mem::replace(&mut self.kind, Ast::Null);
        stacker::maybe_grow(128 * 1024, 2 * 1024 * 1024, || drop(kind));
    }
}
pub(crate) enum Ast {
    Null,
    Bool(bool),
    Num(f64),
    Str(String),
    Var(String),
    Paren(E),
    Local(Bindings, E),
    Function(Params, E),
    Call(E, Args, bool),
    If(E, E, E),
    Assert(E, Option<E>, Option<E>),
    Error(E),
    Import(String, String),
    Array(Vec<E>, Clauses),
    Object(ObjectDef, Clauses),
    Index(E, E),
    Slice(E, [Option<E>; 3]),
    Unary(String, E),
    Binary(String, E, E),
}
pub(crate) type Clauses = Vec<(Option<String>, E)>;
pub(crate) struct ObjectDef {
    pub locals: Bindings,
    pub asserts: Vec<E>,
    pub fields: Vec<Field>,
}
pub(crate) struct Field {
    pub key: E,
    pub value: E,
    pub visibility: u8,
    pub add: bool,
    pub computed: bool,
}
type Result<T> = std::result::Result<T, String>;

pub(crate) fn parse(file: &str, source: &str) -> Result<E> {
    let tokens = scan(file, source)?;
    let mut p = Parser {
        tokens,
        i: 0,
        depth: 0,
    };
    let expr = p.expr(0)?;
    if !matches!(p.token().0, Kind::End) {
        return Err(p.error("unexpected trailing input"));
    }
    check(&expr, &mut vec!["std".into()], false, false, 0)?;
    Ok(expr)
}
fn node(loc: &Location, kind: Ast) -> E {
    Rc::new(Expr {
        loc: loc.clone(),
        kind,
    })
}
struct Parser {
    tokens: Vec<Token>,
    i: usize,
    depth: usize,
}
fn reserved(s: &str) -> bool {
    matches!(
        s,
        "assert"
            | "else"
            | "error"
            | "false"
            | "for"
            | "function"
            | "if"
            | "import"
            | "importbin"
            | "importstr"
            | "in"
            | "local"
            | "null"
            | "self"
            | "super"
            | "tailstrict"
            | "then"
            | "true"
    )
}
impl Parser {
    fn token(&self) -> &Token {
        &self.tokens[self.i]
    }
    fn at(&self, s: &str) -> bool {
        self.token().spelling() == s
    }
    fn eat(&mut self, s: &str) -> bool {
        if self.at(s) {
            self.i += 1;
            true
        } else {
            false
        }
    }
    fn error(&self, s: impl std::fmt::Display) -> String {
        self.token().1.error(s)
    }
    fn need(&mut self, s: &str) -> Result<()> {
        if self.eat(s) {
            Ok(())
        } else {
            Err(self.error(format!("expected '{s}'")))
        }
    }
    fn ident(&mut self) -> Result<String> {
        if let Kind::Word(s) = &self.token().0
            && !reserved(s)
        {
            let s = s.clone();
            self.i += 1;
            return Ok(s);
        }
        Err(self.error("expected identifier"))
    }
    fn params(&mut self) -> Result<Params> {
        self.need("(")?;
        let mut ps = Params::new();
        while !self.eat(")") {
            let name = self.ident()?;
            if ps.iter().any(|p| p.0 == name) {
                return Err(self.error(format!("duplicate function parameter: {name}")));
            }
            let default = if self.eat("=") {
                Some(self.expr(0)?)
            } else {
                None
            };
            ps.push((name, default));
            if !self.eat(",") {
                self.need(")")?;
                break;
            }
        }
        Ok(ps)
    }
    fn binding(&mut self, binds: &mut Bindings) -> Result<()> {
        let loc = self.token().1.clone();
        let name = self.ident()?;
        if binds.iter().any(|p| p.0 == name) {
            return Err(loc.error(format!("duplicate local: {name}")));
        }
        let ps = if self.at("(") {
            Some(self.params()?)
        } else {
            None
        };
        self.need("=")?;
        let mut e = self.expr(0)?;
        if let Some(ps) = ps {
            e = node(&loc, Ast::Function(ps, e));
        }
        binds.push((name, e));
        Ok(())
    }
    fn assertion(&mut self, with_body: bool) -> Result<Ast> {
        let cond = self.expr(0)?;
        let message = if self.eat(":") {
            Some(self.expr(0)?)
        } else {
            None
        };
        let body = if with_body {
            self.need(";")?;
            Some(self.expr(0)?)
        } else {
            None
        };
        Ok(Ast::Assert(cond, message, body))
    }
    fn clauses(&mut self) -> Result<Clauses> {
        let mut cs = Vec::new();
        while self.at("for") || self.at("if") {
            let name = if self.eat("for") {
                let s = self.ident()?;
                self.need("in")?;
                Some(s)
            } else {
                self.i += 1;
                None
            };
            cs.push((name, self.expr(0)?));
        }
        Ok(cs)
    }
    fn array(&mut self) -> Result<Ast> {
        let mut list = Vec::new();
        while !self.eat("]") {
            list.push(self.expr(0)?);
            let comma = self.eat(",");
            if self.at("for") {
                if list.len() != 1 {
                    return Err(self.error("comprehension requires one element"));
                }
                let clauses = self.clauses()?;
                self.need("]")?;
                return Ok(Ast::Array(list, clauses));
            }
            if !comma {
                self.need("]")?;
                break;
            }
        }
        Ok(Ast::Array(list, vec![]))
    }
    fn object(&mut self) -> Result<Ast> {
        let mut def = ObjectDef {
            locals: vec![],
            asserts: vec![],
            fields: vec![],
        };
        let mut names = HashSet::new();
        while !self.eat("}") {
            let loc = self.token().1.clone();
            if self.eat("local") {
                self.binding(&mut def.locals)?;
            } else if self.eat("assert") {
                let assertion = self.assertion(false)?;
                def.asserts.push(node(&loc, assertion));
            } else {
                let computed = self.eat("[");
                let key = if computed {
                    let key = self.expr(0)?;
                    self.need("]")?;
                    key
                } else {
                    let name = if let Kind::String(s, _) = &self.token().0 {
                        let s = s.clone();
                        self.i += 1;
                        s
                    } else {
                        self.ident()?
                    };
                    if !names.insert(name.clone()) {
                        return Err(loc.error(format!("duplicate field: {name}")));
                    }
                    node(&loc, Ast::Str(name))
                };
                let params = if self.at("(") {
                    Some(self.params()?)
                } else {
                    None
                };
                let add = self.eat("+");
                if add && params.is_some() {
                    return Err(loc.error("additive method"));
                }
                self.need(":")?;
                let vis = if self.eat(":") {
                    if self.eat(":") { 3 } else { 2 }
                } else {
                    1
                };
                let mut value = self.expr(0)?;
                if let Some(ps) = params {
                    value = node(&loc, Ast::Function(ps, value));
                }
                def.fields.push(Field {
                    key,
                    value,
                    visibility: vis,
                    add,
                    computed,
                });
            }
            let comma = self.eat(",");
            if self.at("for") {
                if def.fields.len() != 1
                    || !def.fields[0].computed
                    || def.fields[0].visibility != 1
                    || !def.asserts.is_empty()
                {
                    return Err(self.error("object comprehension requires one computed visible field and no assertions"));
                }
                let clauses = self.clauses()?;
                self.need("}")?;
                return Ok(Ast::Object(def, clauses));
            }
            if !comma {
                self.need("}")?;
                break;
            }
        }
        Ok(Ast::Object(def, vec![]))
    }
    fn primary(&mut self) -> Result<E> {
        let t = self.token().clone();
        let kind = if self.eat("local") {
            let mut bs = vec![];
            loop {
                self.binding(&mut bs)?;
                if !self.eat(",") {
                    break;
                }
            }
            self.need(";")?;
            Ast::Local(bs, self.expr(0)?)
        } else if self.eat("function") {
            Ast::Function(self.params()?, self.expr(0)?)
        } else if self.eat("if") {
            let cond = self.expr(0)?;
            self.need("then")?;
            let yes = self.expr(0)?;
            let no = if self.eat("else") {
                self.expr(0)?
            } else {
                node(&t.1, Ast::Null)
            };
            Ast::If(cond, yes, no)
        } else if self.eat("assert") {
            self.assertion(true)?
        } else if self.eat("error") {
            Ast::Error(self.expr(0)?)
        } else if self.eat("[") {
            self.array()?
        } else if self.eat("{") {
            self.object()?
        } else if self.eat("(") {
            let e = self.expr(0)?;
            self.need(")")?;
            Ast::Paren(e)
        } else if matches!(t.spelling(), "import" | "importstr" | "importbin") {
            self.i += 1;
            if !matches!(self.token().0, Kind::String(_, false)) {
                return Err(self.error("expected literal import path"));
            }
            let path = self.expr(0)?;
            let Ast::Str(path) = &path.kind else {
                return Err(self.error("computed imports are not allowed"));
            };
            Ast::Import(t.spelling().into(), path.clone())
        } else if matches!(t.spelling(), "-" | "+" | "~" | "!") {
            self.i += 1;
            Ast::Unary(t.spelling().into(), self.expr(12)?)
        } else {
            if matches!(t.0, Kind::End) {
                return Err(self.error("unexpected end of file"));
            }
            self.i += 1;
            match t.0 {
                Kind::Number(n) => Ast::Num(n),
                Kind::String(s, _) => Ast::Str(s),
                Kind::Word(s) if s == "null" => Ast::Null,
                Kind::Word(s) if s == "true" || s == "false" => Ast::Bool(s == "true"),
                Kind::Word(s) if !reserved(&s) || s == "super" || s == "self" => Ast::Var(s),
                Kind::Symbol(s) if s == "$" => Ast::Var(s),
                _ => return Err(t.1.error("expected expression")),
            }
        };
        Ok(node(&t.1, kind))
    }
    fn args(&mut self) -> Result<Args> {
        let mut args = vec![];
        let mut named = HashSet::new();
        while !self.eat(")") {
            let mut arg = self.expr(0)?;
            let name = if self.eat("=") {
                let Ast::Var(name) = &arg.kind else {
                    return Err(self.error("expected parameter name"));
                };
                if !named.insert(name.clone()) {
                    return Err(self.error("duplicate named argument"));
                }
                let name = name.clone();
                arg = self.expr(0)?;
                Some(name)
            } else if !named.is_empty() {
                return Err(self.error("positional argument after named argument"));
            } else {
                None
            };
            args.push((name, arg));
            if !self.eat(",") {
                self.need(")")?;
                break;
            }
        }
        Ok(args)
    }
    fn expr(&mut self, min: u8) -> Result<E> {
        if self.depth >= 500 {
            return Err(self.error("maximum parse depth exceeded"));
        }
        self.depth += 1;
        let e = stacker::maybe_grow(128 * 1024, 2 * 1024 * 1024, || self.expr_inner(min));
        self.depth -= 1;
        e
    }
    fn expr_inner(&mut self, min: u8) -> Result<E> {
        let mut e = self.primary()?;
        let loc = e.loc.clone();
        for _ in 0..1000 {
            let kind = if self.eat(".") {
                let loc = self.token().1.clone();
                Ast::Index(e, node(&loc, Ast::Str(self.ident()?)))
            } else if self.eat("[") {
                let from = if self.at(":") {
                    None
                } else {
                    Some(self.expr(0)?)
                };
                if self.eat(":") {
                    let end = if self.at("]") || self.at(":") {
                        None
                    } else {
                        Some(self.expr(0)?)
                    };
                    let step = if self.eat(":") && !self.at("]") {
                        Some(self.expr(0)?)
                    } else {
                        None
                    };
                    self.need("]")?;
                    Ast::Slice(e, [from, end, step])
                } else {
                    self.need("]")?;
                    Ast::Index(e, from.unwrap())
                }
            } else if self.eat("(") {
                let args = self.args()?;
                Ast::Call(e, args, self.eat("tailstrict"))
            } else if self.at("{") {
                Ast::Binary("+".into(), e, self.primary()?)
            } else {
                let op = self.token().spelling();
                let prec = match op {
                    "||" => 1,
                    "&&" => 2,
                    "|" => 3,
                    "^" => 4,
                    "&" => 5,
                    "==" | "!=" => 6,
                    "<" | "<=" | ">" | ">=" | "in" => 7,
                    "<<" | ">>" => 8,
                    "+" | "-" => 9,
                    "*" | "/" | "%" => 10,
                    _ => 0,
                };
                if prec == 0 || prec < min {
                    return Ok(e);
                }
                let op = op.into();
                self.i += 1;
                Ast::Binary(op, e, self.expr(prec + 1)?)
            };
            e = node(&loc, kind);
        }
        Err(self.error("maximum expression depth exceeded"))
    }
}
fn check(e: &E, names: &mut Vec<String>, object: bool, super_ok: bool, depth: usize) -> Result<()> {
    if depth > 1000 {
        return Err(e.loc.error("maximum expression depth exceeded"));
    }
    let mark = names.len();
    let depth = depth + 1;
    stacker::maybe_grow(128 * 1024, 2 * 1024 * 1024, || {
        let visit = |sub: &E, names: &mut Vec<String>, object, super_ok| {
            check(sub, names, object, super_ok, depth)
        };
        match &e.kind {
            Ast::Var(name) => match name.as_str() {
                "self" | "$" | "super" if !object => {
                    return Err(e.loc.error(format!("cannot use {name} outside an object")));
                }
                "super" if !super_ok => return Err(e.loc.error("expected an index after super")),
                "self" | "$" | "super" => {}
                _ if !names.contains(name) => {
                    return Err(e.loc.error(format!("Unknown variable: {name}")));
                }
                _ => {}
            },
            Ast::Local(bs, body) => {
                names.extend(bs.iter().map(|b| b.0.clone()));
                for (_, b) in bs {
                    visit(b, names, object, false)?;
                }
                visit(body, names, object, false)?;
            }
            Ast::Function(ps, body) => {
                names.extend(ps.iter().map(|p| p.0.clone()));
                for (_, val) in ps {
                    if let Some(v) = val {
                        visit(v, names, object, false)?;
                    }
                }
                visit(body, names, object, false)?;
            }
            Ast::Array(_, cs) | Ast::Object(_, cs) => {
                for (n, seq) in cs {
                    visit(seq, names, object, false)?;
                    if let Some(n) = n {
                        names.push(n.clone());
                    }
                }
                match &e.kind {
                    Ast::Array(xs, _) => {
                        for x in xs {
                            visit(x, names, object, false)?;
                        }
                    }
                    Ast::Object(d, _) => {
                        for f in &d.fields {
                            visit(&f.key, names, object, false)?;
                        }
                        names.extend(d.locals.iter().map(|b| b.0.clone()));
                        for (_, val) in &d.locals {
                            visit(val, names, true, false)?;
                        }
                        for a in &d.asserts {
                            visit(a, names, true, false)?;
                        }
                        for f in &d.fields {
                            visit(&f.value, names, true, false)?;
                        }
                    }
                    _ => unreachable!(),
                }
            }
            Ast::If(a, b, c) => {
                for x in [a, b, c] {
                    visit(x, names, object, false)?;
                }
            }
            Ast::Assert(a, b, c) => {
                visit(a, names, object, false)?;
                for x in [b, c].into_iter().flatten() {
                    visit(x, names, object, false)?;
                }
            }
            Ast::Call(f, args, _) => {
                visit(f, names, object, false)?;
                for (_, arg) in args {
                    visit(arg, names, object, false)?;
                }
            }
            Ast::Index(a, b) => {
                visit(a, names, object, true)?;
                visit(b, names, object, false)?;
            }
            Ast::Slice(a, bs) => {
                visit(a, names, object, false)?;
                for b in bs.iter().flatten() {
                    visit(b, names, object, false)?;
                }
            }
            Ast::Binary(op, a, b) => {
                visit(a, names, object, false)?;
                visit(b, names, object, op == "in")?;
            }
            Ast::Unary(_, a) | Ast::Paren(a) | Ast::Error(a) => visit(a, names, object, false)?,
            _ => {}
        }
        names.truncate(mark);
        Ok(())
    })
}
