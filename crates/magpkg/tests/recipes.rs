use magpkg::{fetch::Imports, recipe::Recipe};
use magpkg_jsonnet::evaluation::{Source, evaluate};
use std::path::Path;

fn decode(source: Source, imports: &mut Imports) -> anyhow::Result<Recipe> {
    let graph = evaluate(source, imports).map_err(anyhow::Error::msg)?;
    Recipe::decode(&graph)
}

#[test]
fn bootstrap_manifest_keeps_its_shared_input_and_hashes() {
    let mut imports = Imports::default();
    let fixture =
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/bootstrap.jsonnet");
    let source = imports.read("", fixture.to_str().unwrap()).unwrap();
    let recipe = decode(source, &mut imports).unwrap();
    let [tool, hello] = recipe.roots[..] else {
        panic!("expected two roots")
    };
    assert_eq!(recipe.packages.len(), 2);
    assert_eq!(recipe.packages[hello].build, [tool]);
    assert_eq!(
        recipe.packages[tool].hash,
        "235d01aebd4fabd0901ac94c21d1474c1eb987ccf93dffa3eb67e1668d332597"
    );
    assert_eq!(
        recipe.packages[hello].hash,
        "3299936c3139837a0436f5e9fdd1c43ba48c2fd976f4a88dfccc5155acc072d1"
    );
}

#[test]
fn shared_diamond_is_linear_in_graph_size() {
    let mut expr = String::from("local p0 = {build: 'true'};\n");
    for i in 1..=40 {
        expr.push_str(&format!(
            "local p{i} = {{runDeps: [p{prev}, p{prev}]}};\n",
            prev = i - 1
        ));
    }
    expr.push_str("p40");
    let recipe = decode(
        Source {
            name: "diamond".into(),
            bytes: expr.into_bytes(),
        },
        &mut Imports::default(),
    )
    .unwrap();
    assert_eq!(recipe.packages.len(), 41);
    assert_eq!(recipe.closure(&recipe.roots).len(), 41);
}
