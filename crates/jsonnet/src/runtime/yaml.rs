use super::*;
use saphyr_parser::{Event, Parser, ScalarStyle};

#[derive(Clone)]
struct Item {
    value: V,
    // A plain numeric key uses its original spelling, including leading zeros.
    spelling: Option<Rc<str>>,
}

enum Container {
    Array(Vec<ThunkId>),
    Map {
        fields: BTreeMap<String, V>,
        key: Option<String>,
    },
}

fn scalar(text: &str, style: ScalarStyle) -> V {
    if style == ScalarStyle::Plain {
        match text {
            "" | "null" | "~" => return val(Value::Null),
            "true" | "false" => return val(Value::Bool(text == "true")),
            _ => {
                if let Ok(n) = text.parse::<f64>()
                    && n.is_finite()
                {
                    return val(Value::Num(n));
                }
            }
        }
    }
    val(Value::Str(text.into()))
}

impl Vm<'_> {
    pub(super) fn parse_yaml(&mut self, text: &str) -> Result<V> {
        let mut docs = Vec::new();
        let mut stack = Vec::<(Container, usize)>::new();
        let mut anchors = HashMap::<usize, Item>::new();
        let mut explicit = false;
        for event in Parser::new_from_str(text) {
            let (event, _) = event.map_err(|e| format!("YAML parse error: {e}"))?;
            let (item, anchor) = match event {
                Event::StreamStart | Event::StreamEnd | Event::DocumentEnd | Event::Nothing => {
                    continue;
                }
                Event::DocumentStart(marked) => {
                    explicit |= marked;
                    anchors.clear();
                    continue;
                }
                Event::Scalar(text, style, id, _) => (
                    Item {
                        value: scalar(&text, style),
                        spelling: Some(text.into()),
                    },
                    id,
                ),
                Event::Alias(id) => {
                    // Containers enter the anchor table when their end event
                    // arrives, so an alias to an active ancestor is rejected.
                    (
                        anchors
                            .get(&id)
                            .ok_or("unknown or recursive YAML alias")?
                            .clone(),
                        0,
                    )
                }
                Event::SequenceStart(id, _) | Event::MappingStart(id, _) => {
                    if stack.len() >= 256 {
                        return Err("YAML nesting too deep".into());
                    }
                    let container = if matches!(event, Event::SequenceStart(..)) {
                        Container::Array(Vec::new())
                    } else {
                        Container::Map {
                            fields: BTreeMap::new(),
                            key: None,
                        }
                    };
                    stack.push((container, id));
                    continue;
                }
                Event::SequenceEnd | Event::MappingEnd => {
                    let (container, id) = stack.pop().ok_or("unexpected end of YAML container")?;
                    let value = match container {
                        Container::Array(items) => val(Value::Array(items)),
                        Container::Map { fields, key: None } => self.constants(fields, 1),
                        Container::Map { key: Some(_), .. } => {
                            return Err("missing YAML value".into());
                        }
                    };
                    (
                        Item {
                            value,
                            spelling: None,
                        },
                        id,
                    )
                }
            };
            if anchor != 0 {
                anchors.insert(anchor, item.clone());
            }
            match stack.last_mut().map(|(container, _)| container) {
                Some(Container::Array(items)) => items.push(self.ready(item.value)),
                Some(Container::Map { fields, key }) => {
                    if let Some(name) = key.take() {
                        if fields.insert(name, item.value).is_some() {
                            return Err("duplicate YAML key".into());
                        }
                    } else {
                        *key = Some(
                            item.spelling
                                .ok_or("YAML key must be a scalar")?
                                .to_string(),
                        );
                    }
                }
                None => docs.push(item.value),
            }
        }
        Ok(match docs.len() {
            0 => val(Value::Null),
            1 if !explicit => docs.pop().unwrap(),
            _ => val(Value::Array(
                docs.into_iter().map(|x| self.ready(x)).collect(),
            )),
        })
    }
}
