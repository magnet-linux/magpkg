local pkgs = import '../packages/packages.libsonnet';
local catalog = import '../packages/system.libsonnet';
local libs = ['bzip2', 'libarchive', 'libcurl', 'libressl', 'lzma', 'muslFts', 'sqlite', 'zlib', 'zstd'];
local keys = std.set(['base', 'binutils', 'buildEnv', 'busybox', 'caCertificates', 'cxxRuntime',
                      'gcc', 'gccRuntime', 'linuxHeaders', 'make', 'musl', 'muslRuntime', 'oksh',
                      'pkgconf', 'rust'] + libs + [k + 'Dev' for k in libs]);
local closure(p) = [p.name] + std.flattenArrays([closure(d) for d in std.get(p, 'runDeps', [])]);
local rustVersions = ['1.90.0', '1.94.0', '1.100.1'];
local checkRustStage(p, i) =
  local deps = { [d.name]: d for d in p.buildDeps };
  local ver = rustVersions[i];
  local predecessors = [d.name for d in p.buildDeps if std.startsWith(d.name, 'rust-bootstrap-')];
  assert predecessors == (if i == 0 then [] else ['rust-bootstrap-' + rustVersions[i - 1]])
         : 'unexpected bootstrap compiler for Rust ' + ver;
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
assert closure(pkgs.cxxRuntime) == [pkgs.cxxRuntime.name, pkgs.gccRuntime.name, pkgs.muslRuntime.name];
local archiveLibs = ['libarchive', 'bzip2', 'lzma', 'zlib', 'zstd'];
assert std.set(closure(pkgs.libarchive)) == std.set([pkgs[k].name for k in archiveLibs + ['muslRuntime']]);
assert std.set(closure(pkgs.libarchiveDev)) ==
       std.set([pkgs[k].name for k in archiveLibs + [k + 'Dev' for k in archiveLibs] + ['muslRuntime']]);
assert std.set(closure(pkgs.libcurl)) ==
       std.set([pkgs[k].name for k in ['libcurl', 'libressl', 'muslRuntime', 'caCertificates']]);
assert checkRustStage(pkgs.rust, std.length(rustVersions) - 1);
local selfhost = import '../selfhost/selfhost.jsonnet';
assert std.length(selfhost) == 1 && selfhost[0].name == 'magpkg-rust';
local compiler = [d for d in selfhost[0].buildDeps if d.name == pkgs.rust.name];
assert std.length(compiler) == 1 && checkRustStage(compiler[0], std.length(rustVersions) - 1)
       : 'magpkg self-host must build with the complete source-bootstrapped Rust compiler';
assert std.set(closure(selfhost[0])) == std.set(['magpkg-rust', pkgs.caCertificates.name])
       : 'unexpected magpkg self-host runtime closure';
assert std.set(closure(pkgs.rust)) == std.set([
  pkgs.rust.name, pkgs.gcc.name, pkgs.binutils.name, pkgs.musl.name, pkgs.busybox.name,
  'rust-host-linker', 'ca-certificates-2026.2.25', 'zlib-1.3.1',
]);
[]
