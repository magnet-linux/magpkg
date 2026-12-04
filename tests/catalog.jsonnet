local pkgs = import '../packages/packages.libsonnet';
local catalog = import '../packages/system/catalog.libsonnet';
local keys = ['base', 'binutils', 'buildEnv', 'busybox', 'gcc', 'make', 'musl', 'oksh', 'rust'];
local closure(p) = [p.name] + std.flattenArrays([closure(d) for d in std.get(p, 'runDeps', [])]);
local rustVersions = ['1.90.0', '1.91.0', '1.92.0', '1.93.0', '1.94.0', '1.95.0',
                      '1.96.0', '1.97.1', '1.98.0', '1.99.0', '1.100.1'];
local checkRustStage(p, i) =
  local deps = { [d.name]: d for d in p.buildDeps };
  local ver = rustVersions[i];
  assert std.objectHas(deps, 'rustc-' + ver + '-src-source') : 'missing Rust source ' + ver;
  if i == 0 then std.objectHas(deps, 'mrustc-0.12.0-source') && std.objectHas(deps, 'rust-llvm-' + ver)
  else checkRustStage(deps['rust-bootstrap-' + rustVersions[i - 1]], i - 1);
local runtime(c) = { [k]: std.set(closure(c[k])) for k in keys };
// Traversing any bootstrap dependency in a public runDeps chain must fail.
local isolated = catalog(error 'public runtime dependency reached the bootstrap toolchain');
assert std.objectFieldsAll(pkgs) == keys : 'unexpected public package exports';
assert runtime(pkgs) == runtime(isolated);
assert std.set(closure(pkgs.buildEnv)) ==
       std.set([pkgs[k].name for k in ['buildEnv', 'busybox', 'make', 'gcc', 'musl', 'binutils']]);
assert std.set(closure(pkgs.gcc)) == std.set([pkgs[k].name for k in ['gcc', 'musl', 'binutils']]);
assert checkRustStage(pkgs.rust, std.length(rustVersions) - 1);
assert std.set(closure(pkgs.rust)) == std.set([
  pkgs.rust.name, pkgs.gcc.name, pkgs.binutils.name, pkgs.musl.name, pkgs.busybox.name,
  'rust-host-linker', 'ca-certificates-2026.2.25', 'zlib-1.3.1',
]);
[]
