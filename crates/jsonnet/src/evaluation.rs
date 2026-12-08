use crate::{Graph, runtime::Vm};

pub struct Source {
    pub name: String,
    pub bytes: Vec<u8>,
}

pub trait Importer {
    /// Resolve a path relative to the canonical name of the importing source.
    fn load(&mut self, from: &str, path: &str) -> Result<Source, String>;

    fn ext_var(&mut self, name: &str) -> Result<Source, String> {
        Err(format!("undefined external variable: {name}"))
    }
}

pub fn evaluate(source: Source, importer: &mut dyn Importer) -> Result<Graph, String> {
    Vm::new(importer).run(source)
}
