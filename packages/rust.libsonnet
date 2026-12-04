// The public catalog exports only the final Rust compiler, std and Cargo.
function(pkgs)
local src = import 'sources.libsonnet';
local check = 'check_rust() (\n' + (importstr 'rust/check.sh') + ')\n';
local patch(contents) = "patch -p1 <<'MAGPKG_PATCH'\n" + contents + 'MAGPKG_PATCH\n';
local stage(name, inputs, sources, script, runtime=[]) = {
  name: name,
  buildDeps: [pkgs.buildEnv] + inputs + [src(n) for n in sources],
  runDeps: runtime,
  build: 'set -- ' + std.join(' ', sources) + '\n' + (importstr 'rust/stage.sh') + script,
};
local linker = {
  name: 'rust-host-linker',
  buildDeps: [pkgs.busybox],
  runDeps: [pkgs.gcc, pkgs.busybox],
  build: importstr 'rust/linker.sh',
};
local ca = {
  name: 'ca-certificates-2026.2.25',
  buildDeps: [pkgs.busybox, src('certifi-2026.2.25')],
  build: |||
    set -eu
    mkdir -p /out/etc/ssl/certs
    cp /certifi-2026.2.25/certifi/cacert.pem /out/etc/ssl/certs/ca-certificates.crt
  |||,
};
local tools = stage('rust-source-tools', [],
  ['diffutils-3.10', 'grep-3.12', 'coreutils-9.7', 'tar-1.35', 'gzip-1.14', 'xz-5.8.1',
   'bzip2-1.0.8', 'libressl-4.0.0', 'curl-8.20.0', 'certifi-2026.2.25'],
  importstr 'rust/source-tools.sh');
local linux = stage('linux-headers-6.12.10', [tools], ['linux-6.12.10'], |||
  mkdir /build/headers
  make -C /src/linux-6.12.10 O=/build/headers ARCH=x86 HOSTCC=gcc -j"$JOBS" headers
  (cd /build/headers/usr/include && find . -name '*.h' | while read -r h; do
      install -Dm644 "$h" "/out/usr/include/$h" || exit 1
  done)
|||);
local zlib = stage('zlib-1.3.1', [linker], ['zlib-1.3.1'], |||
  cd /src/zlib-1.3.1
  CC=/usr/libexec/rust/cc ./configure --prefix=/usr
  make -j"$JOBS"
  make DESTDIR=/out install
|||, [pkgs.musl]);
local native = stage('rust-native-tools', [linker, tools, ca, linux, zlib],
  ['bash-5.3', 'findutils-4.10.0', 'patch-2.8', 'pkgconf-2.5.1', 'Python-3.12.12', 'cmake-3.31.8'],
  importstr 'rust/native.sh');
local builders = [linker, tools, ca, linux, zlib, native];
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
    '\ngeneration=' + (if version == final then '2' else '1') + '\n' + (importstr 'rust/release.sh'),
    if version == final then [linker, zlib, ca] else []),
};
std.foldl(next,
  ['1.91.0', '1.92.0', '1.93.0', '1.94.0', '1.95.0',
   '1.96.0', '1.97.1', '1.98.0', '1.99.0', final],
  { version: seed, package: seedCompiler }).package
