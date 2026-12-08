# magpkg-jsonnet

This crate evaluates a Jsonnet source into an owned graph. Magpkg uses graph identity to decode a package once even when several packages depend on it.

Call `evaluation::evaluate` with a `Source` and a synchronous `Importer`. The importer returns bytes and a canonical name for each file. The evaluator memoizes imports by canonical name and import kind. The host can also supply external variables through `Importer::ext_var`. [Evaluation interface](src/evaluation.rs)

Start at `Graph::root()` and look up each `NodeId` with `Graph::node()`. Arrays contain ordered child IDs and objects map visible field names to child IDs. IDs belong to their graph. A repeated ID denotes the same value and can point to an ancestor. The graph owns its strings and edges after evaluation returns. [Graph interface](src/lib.rs)

The lexer, parser, static checks, lazy evaluator, and graph builder are implemented in Rust. Each evaluation owns its scope and thunk arenas and releases them when it returns. The embedded Jsonnet standard library comes from upstream Jsonnet. [Standard library](std.jsonnet) · [Apache 2.0 license](LICENSE.upstream)

Run `cargo test -p magpkg-jsonnet` for the crate tests. From the workspace root, `make test-jsonnet` checks saved graph fixtures and repository manifests, `make test-jsonnet-reference` compares them with the historical C evaluator, and `make test-jsonnet-upstream` runs the pinned upstream fixtures.
