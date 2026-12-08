// The public catalog exports only the final Rust compiler, std and Cargo.
function(pkgs)
local src = import 'sources.libsonnet';
local check = 'check_rust() (\n' + (importstr 'rust/check.sh') + ')\n';
local patch(contents) = "patch -p1 <<'MAGPKG_PATCH'\n" + contents + 'MAGPKG_PATCH\n';
local inputs = (import 'rust/inputs.libsonnet')(pkgs);
local stage = inputs.stage;
local linker = inputs.linker;
local ca = inputs.caCertificates;
local tools = inputs.sourceTools;
local linux = inputs.linuxHeaders;
local zlib = inputs.zlib;
local native = stage('rust-native-tools', [linker, tools, ca, linux, zlib],
  ['bash-5.3', 'findutils-4.10.0', 'patch-2.8', 'pkgconf-2.5.1', 'Python-3.12.12', 'cmake-3.31.8'],
  importstr 'rust/native.sh');
local builders = [linker, tools, ca, linux, zlib, native];
local fixBootstrap = import 'rust/bootstrap-fixes.libsonnet';
local seed = '1.90.0';
local final = '1.100.1';
local llvm = stage('rust-llvm-' + seed, builders, ['rustc-' + seed + '-src'],
  importstr 'rust/llvm.sh');
// Later releases build their own LLVM. They need only the seed's static unwinder.
local unwind = {
  name: 'rust-libunwind',
  buildDeps: [llvm, pkgs.busybox],
  build: 'set -eu\nmkdir -p /out/usr/lib\ncp /usr/lib/libunwind.a /out/usr/lib/\n',
};
local seedCompiler = stage('rust-bootstrap-' + seed, builders + [llvm],
  ['mrustc-0.12.0', 'rustc-' + seed + '-src'],
  check + 'cd /src/mrustc-0.12.0\n' +
  patch(importstr 'rust/ivar.patch') + patch(importstr 'rust/musl-bootstrap.patch') +
  (importstr 'rust/mrustc.sh'));
local next(previous, version) = {
  version: version,
  package: stage((if version == final then 'rust-' else 'rust-bootstrap-') + version,
    builders + [unwind, previous.package], ['rustc-' + version + '-src'],
    check + 'previousVersion=' + previous.version + '\nversion=' + version +
    '\ngeneration=' + (if version == final then '2' else '1') + '\n' + fixBootstrap(version) + (importstr 'rust/release.sh'),
    if version == final then [linker, zlib, ca] else []),
};
std.foldl(next,
  ['1.94.0', final],
  { version: seed, package: seedCompiler }).package
