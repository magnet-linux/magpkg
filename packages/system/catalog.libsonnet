function(boot)
local src = import '../sources.libsonnet';
local shellTools = [boot.busybox, boot.make];
// BusyBox compresses its generated config and help text during the build.
local bzip2(gcc) = {
  name: 'bzip2-1.0.8',
  buildDeps: shellTools + [gcc, src('bzip2-1.0.8')],
  build: |||
    set -eu
    cd /bzip2-1.0.8
    make -j"$BUILD_PARALLELISM" CC=/usr/bin/gcc bzip2
    mkdir -p /out/usr/bin
    cp bzip2 /out/usr/bin/
  |||,
};
local gccSources = ['gcc-16.2.0', 'gmp-6.3.0', 'mpfr-4.2.2', 'mpc-1.3.1'];
local buildWithSysroot = importstr 'sysroot.sh';
// Copy from the producer's private store path, where other packages cannot
// overlay its files. Keep original paths and symlinks for joint ownership
// when an installation selects both the runtime and the full toolchain.
local runtime(name, producer, deps, files) = {
  name: name,
  buildDeps: [boot.busybox, producer],
  runDeps: deps,
  build: 'set -eu\nset -- /store/' + producer.name + '-*\n' +
         'test "$#" = 1\ncd "$1"\n' +
         'for file in ' + std.join(' ', files) + '; do\n' +
         '    mkdir -p "/out/${file%/*}"\n' +
         '    cp -a "$file" "/out/$file"\n' +
         'done\n',
};
local system = {
  local sharedInputs = (import '../rust/inputs.libsonnet')($),
  linuxHeaders: sharedInputs.linuxHeaders,
  caCertificates: sharedInputs.caCertificates,
  pkgconf: {
    name: 'pkgconf-2.5.1',
    buildDeps: [$.buildEnv, src('pkgconf-2.5.1')],
    build: 'set -eu\nexport CC=gcc LC_ALL=C CFLAGS="-O2 -std=gnu17 -fPIC"\ncd /pkgconf-2.5.1\n' +
           './configure --prefix=/usr --disable-shared \nmake -j"$BUILD_PARALLELISM" all\nmake DESTDIR=/out install\n' +
           'ln -sf pkgconf /out/usr/bin/pkg-config\n',
  },
  musl: {
    name: 'musl-1.2.5',
    buildDeps: shellTools + [boot.gcc, boot.binutils, boot.musl, src('musl-1.2.5')],
    build: importstr 'musl.sh',
  },
  binutils: {
    name: 'binutils-2.40',
    buildDeps: shellTools + [boot.gcc, boot.binutils, $.musl, src('binutils-2.40')],
    build: buildWithSysroot + (importstr 'binutils.sh'),
  },
  gcc: {
    name: 'gcc-16.2.0',
    runDeps: [$.musl, $.binutils],
    // Direct build dependency also gives the sysroot a private /store path.
    buildDeps: shellTools + [boot.gcc, boot.gccBuildTools, $.musl] + [src(n) for n in gccSources],
    build: buildWithSysroot + (importstr 'gcc.sh'),
  },
  muslRuntime: runtime('musl-runtime-1.2.5', $.musl, [], [
    'lib/libc.so', 'lib/ld-musl-x86_64.so.1', 'etc/ld-musl-x86_64.path',
    'usr/share/licenses/musl',
  ]),
  gccRuntime: runtime('gcc-runtime-16.2.0', $.gcc, [$.muslRuntime], [
    'usr/lib64/libgcc_s.so.1', 'usr/lib64/libatomic.so.1', 'usr/lib64/libatomic.so.1.2.0',
    'usr/share/licenses/gcc',
  ]),
  cxxRuntime: runtime('libstdc++-runtime-16.2.0', $.gcc, [$.gccRuntime], [
    'usr/lib64/libstdc++.so.6', 'usr/lib64/libstdc++.so.6.0.36',
  ]),
  busybox: {
    name: 'busybox-1.38.0',
    buildDeps: shellTools + [$.gcc, bzip2($.gcc), src('busybox-1.38.0')],
    build: importstr 'busybox.sh',
  },
  make: {
    name: 'make-4.2.1',
    buildDeps: [$.busybox, boot.make, $.gcc, src('make-4.2.1')],
    build: importstr 'make.sh',
  },
  rust: (import '../rust.libsonnet')($),
  oksh: {
    name: 'oksh-7.9',
    buildDeps: [$.buildEnv, src('oksh-7.9')],
    build: importstr 'oksh.sh',
  },
  buildEnv: {
    name: 'build-env',
    runDeps: [$.gcc, $.busybox, $.make],
    build: 'true',
  },
  base: {
    name: 'base',
    runDeps: [$.buildEnv],
    build: |||
      set -eu
      mkdir /out/dev /out/proc /out/tmp
      chmod 1777 /out/tmp
    |||,
  },
};
system + (import '../lib/catalog.libsonnet')(system)
