use std::rc::Rc;

#[derive(Clone, Debug)]
pub(crate) struct Location {
    pub file: Rc<str>,
    pub line: usize,
    pub column: usize,
}
impl Location {
    pub fn error(&self, message: impl std::fmt::Display) -> String {
        format!("{}:{}:{}: {message}", self.file, self.line, self.column)
    }
}

#[derive(Clone, Debug)]
pub(crate) enum Kind {
    Word(String),
    Symbol(String),
    String(String, bool),
    Number(f64),
    End,
}
#[derive(Clone, Debug)]
pub(crate) struct Token(pub Kind, pub Location);
impl Token {
    pub fn spelling(&self) -> &str {
        match &self.0 {
            Kind::Word(s) | Kind::Symbol(s) => s,
            _ => "",
        }
    }
}

struct Scanner<'a> {
    file: Rc<str>,
    source: &'a str,
    pos: usize,
    line: usize,
    start: usize,
}
impl Scanner<'_> {
    fn loc(&self) -> Location {
        Location {
            file: self.file.clone(),
            line: self.line,
            column: self.pos - self.start + 1,
        }
    }
    fn rest(&self) -> &str {
        &self.source[self.pos..]
    }
    fn ch(&self) -> Option<char> {
        self.rest().chars().next()
    }
    fn pop(&mut self) -> Option<char> {
        let ch = self.ch()?;
        self.pos += ch.len_utf8();
        if ch == '\n' {
            self.start = self.pos;
            self.line += 1;
        }
        Some(ch)
    }
    fn skip(&mut self) -> Result<(), String> {
        loop {
            match self.ch() {
                Some(c) if c.is_ascii_whitespace() => {
                    self.pop();
                }
                Some('#') | Some('/')
                    if self.rest().starts_with('#') || self.rest().starts_with("//") =>
                {
                    while !matches!(self.pop(), None | Some('\n')) {}
                }
                Some('/') if self.rest().starts_with("/*") => {
                    let loc = self.loc();
                    self.pos += 2;
                    while !self.rest().starts_with("*/") {
                        self.pop()
                            .ok_or_else(|| loc.error("unterminated block comment"))?;
                    }
                    self.pos += 2;
                }
                _ => return Ok(()),
            }
        }
    }
    fn hex4(&mut self, loc: &Location) -> Result<u32, String> {
        let mut n = 0;
        for _ in 0..4 {
            n = n * 16
                + self
                    .pop()
                    .and_then(|c| c.to_digit(16))
                    .ok_or_else(|| loc.error("invalid Unicode escape"))?;
        }
        Ok(n)
    }
    fn quoted(&mut self, loc: &Location, quote: char, verbatim: bool) -> Result<String, String> {
        let mut s = String::new();
        loop {
            let mut c = self.pop().ok_or_else(|| loc.error("unterminated string"))?;
            if c == quote {
                if !verbatim || self.ch() != Some(quote) {
                    return Ok(s);
                }
                self.pop();
            } else if c == '\\' && !verbatim {
                c = match self.pop() {
                    Some(c @ ('\'' | '"' | '/' | '\\')) => c,
                    Some('n') => '\n',
                    Some('r') => '\r',
                    Some('t') => '\t',
                    Some('b') => '\u{8}',
                    Some('f') => '\u{c}',
                    Some('u') => {
                        let mut n = self.hex4(loc)?;
                        if (0xd800..=0xdbff).contains(&n) && self.rest().starts_with("\\u") {
                            self.pos += 2;
                            let low = self.hex4(loc)?;
                            if !(0xdc00..=0xdfff).contains(&low) {
                                return Err(loc.error("invalid low surrogate"));
                            }
                            n = 0x10000 + (n - 0xd800) * 1024 + low - 0xdc00;
                        }
                        char::from_u32(n).ok_or_else(|| loc.error("invalid Unicode scalar"))?
                    }
                    _ => return Err(loc.error("invalid string escape")),
                };
            }
            s.push(c);
        }
    }
    fn block(&mut self, loc: &Location) -> Result<String, String> {
        self.pos += 3;
        let chomp = self.ch() == Some('-');
        if chomp {
            self.pop();
        }
        while matches!(self.ch(), Some(' ' | '\t' | '\r')) {
            self.pop();
        }
        if self.pop() != Some('\n') {
            return Err(loc.error("text block requires newline"));
        }
        let mut out = String::new();
        let mut indent = "";
        loop {
            let start = self.pos;
            while matches!(self.ch(), Some(' ' | '\t')) {
                self.pop();
            }
            let leading = &self.source[start..self.pos];
            if (indent.is_empty() || leading.len() < indent.len()) && self.rest().starts_with("|||")
            {
                self.pos += 3;
                if chomp {
                    out.pop();
                }
                return Ok(out);
            }
            if leading.is_empty()
                && (self.rest().starts_with('\n') || self.rest().starts_with("\r\n"))
            {
                while self.pop() != Some('\n') {}
                out.push('\n');
                continue;
            }
            if indent.is_empty() {
                indent = leading;
            }
            if indent.is_empty() || !leading.starts_with(indent) {
                return Err(loc.error("text block indentation mismatch"));
            }
            while self.pop() != Some('\n') {
                if self.ch().is_none() {
                    return Err(loc.error("unterminated text block"));
                }
            }
            out.push_str(&self.source[start + indent.len()..self.pos]);
        }
    }
    fn digits(&mut self) {
        while self.ch().is_some_and(|c| c.is_ascii_digit()) {
            self.pop();
            if self.rest().as_bytes().first() == Some(&b'_')
                && self
                    .rest()
                    .as_bytes()
                    .get(1)
                    .is_some_and(u8::is_ascii_digit)
            {
                self.pop();
            }
        }
    }
    fn token(&mut self) -> Result<Token, String> {
        self.skip()?;
        let loc = self.loc();
        let start = self.pos;
        let Some(c) = self.ch() else {
            return Ok(Token(Kind::End, loc));
        };
        let kind = if c == '_' || c.is_ascii_alphabetic() {
            while self
                .ch()
                .is_some_and(|c| c == '_' || c.is_ascii_alphanumeric())
            {
                self.pop();
            }
            Kind::Word(self.source[start..self.pos].into())
        } else if c.is_ascii_digit() {
            if c == '0' {
                self.pop();
            } else {
                self.digits();
            }
            if self.ch() == Some('.') {
                self.pop();
                if !self.ch().is_some_and(|c| c.is_ascii_digit()) {
                    return Err(loc.error("missing fractional part"));
                }
                self.digits();
            }
            if matches!(self.ch(), Some('e' | 'E')) {
                self.pop();
                if matches!(self.ch(), Some('+' | '-')) {
                    self.pop();
                }
                if !self.ch().is_some_and(|c| c.is_ascii_digit()) {
                    return Err(loc.error("missing exponent"));
                }
                self.digits();
            }
            Kind::Number(
                self.source[start..self.pos]
                    .replace('_', "")
                    .parse()
                    .map_err(|_| loc.error("invalid number"))?,
            )
        } else if self.rest().starts_with("|||") {
            Kind::String(self.block(&loc)?, true)
        } else if matches!(c, '\'' | '"' | '@') {
            if c == '@' {
                self.pop();
            }
            let q = self
                .pop()
                .filter(|q| matches!(q, '\'' | '"'))
                .ok_or_else(|| loc.error("expected quote"))?;
            Kind::String(self.quoted(&loc, q, c == '@')?, false)
        } else {
            self.pop();
            if !"[]{}()+-*/:.,;$=!<>|&~%^".contains(c) {
                return Err(loc.error(format!("unexpected character {c:?}")));
            }
            if matches!(
                (c, self.ch()),
                ('=' | '!' | '<' | '>', Some('='))
                    | ('<', Some('<'))
                    | ('>', Some('>'))
                    | ('&', Some('&'))
                    | ('|', Some('|'))
            ) {
                self.pop();
            }
            Kind::Symbol(self.source[start..self.pos].into())
        };
        Ok(Token(kind, loc))
    }
}
pub(crate) fn scan(file: &str, source: &str) -> Result<Vec<Token>, String> {
    let mut scanner = Scanner {
        file: file.into(),
        source,
        pos: 0,
        line: 1,
        start: 0,
    };
    let mut tokens = Vec::new();
    loop {
        let t = scanner.token()?;
        let end = matches!(t.0, Kind::End);
        tokens.push(t);
        if end {
            return Ok(tokens);
        }
    }
}
