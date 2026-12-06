// Shared build inputs. Keep their recipe keys identical for existing stores.
function(pkgs)
local src = import '../sources.libsonnet';
local stage(name, inputs, sources, script, runtime=[]) = {
  name: name,
  buildDeps: [pkgs.buildEnv] + inputs + [src(n) for n in sources],
  runDeps: runtime,
  build: 'set -- ' + std.join(' ', sources) + '\n' + (importstr 'stage.sh') + script,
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
  importstr 'source-tools.sh');
local linux = stage('linux-headers-6.12.10', [tools], ['linux-6.12.10'], |||
  mkdir /build/headers
  make -C /src/linux-6.12.10 O=/build/headers ARCH=x86 HOSTCC=gcc -j"$JOBS" headers
  (cd /build/headers/usr/include && find . -name '*.h' | while read -r h; do
      install -Dm644 "$h" "/out/usr/include/$h" || exit 1
  done)
|||);
local linker = {
  name: 'rust-host-linker',
  buildDeps: [pkgs.busybox],
  runDeps: [pkgs.gcc, pkgs.busybox],
  build: importstr 'linker.sh',
};
local zlib = stage('zlib-1.3.1', [linker], ['zlib-1.3.1'], |||
  cd /src/zlib-1.3.1
  CC=/usr/libexec/rust/cc ./configure --prefix=/usr
  make -j"$JOBS"
  make DESTDIR=/out install
|||, [pkgs.musl]);
{ stage: stage, sourceTools: tools, linuxHeaders: linux, caCertificates: ca, linker: linker, zlib: zlib }
