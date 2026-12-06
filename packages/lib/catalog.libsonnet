// Each library compiles once. Its public packages select files from that producer.
function(system)
local src = import '../sources.libsonnet';
local shared = (import '../rust/inputs.libsonnet')(system);
local compile(source, script, deps=[]) = {
  name: source + '-libraries',
  buildDeps: [system.buildEnv, shared.linker, src(source)] + deps,
  build: 'set -eu\nexport LC_ALL=C CFLAGS="-O2 -std=gnu17 -fPIC"\n' +
         'export CC=/usr/libexec/rust/cc CXX=/usr/libexec/rust/c++\ncd /' + source + '\n' + script,
};
local configure(args, target='all', installTarget='install') =
  './configure --prefix=/usr --enable-static --enable-shared ' + args + '\n' +
  'make -j"$BUILD_PARALLELISM" ' + target + '\nmake DESTDIR=/out ' + installTarget + '\n';
local split(name, producer, deps=[], runtimeData=[]) =
  local select = 'set -eu\nset -- /store/' + producer.name + '-*\ntest "$#" = 1\ncd "$1"/usr\nmkdir -p /out/usr/lib\n';
  local runtime = {
    name: name,
    buildDeps: [system.busybox, producer],
    runDeps: [system.muslRuntime] + [d.runtime for d in deps] + runtimeData,
    build: select + 'cp -a lib/*.so.* /out/usr/lib/\n',
  };
  {
    runtime: runtime,
    dev: {
      name: name + '-dev',
      buildDeps: [system.busybox, producer],
      runDeps: [runtime] + [d.dev for d in deps],
      build: select + |||
        cp -a include /out/usr/
        cp -a lib/*.a lib/*.so lib/pkgconfig /out/usr/lib/
      |||,
    },
  };
local libraries = {
  // Use the same compiled zlib as the Rust distribution so overlapping files agree.
  zlib: split('zlib-runtime-1.3.1', shared.zlib),
  muslFts: split('musl-fts-1.2.7', compile('musl-fts-1.2.7', |||
    printf '#define HAVE_DIRFD 1\n#define HAVE_DECL_MAX 1\n' >config.h
    "$CC" $CFLAGS -I. -c fts.c
    ar rcs libfts.a fts.o
    "$CC" -shared -Wl,-soname,libfts.so.0 -o libfts.so.0.0.0 fts.o
    install -Dm644 fts.h /out/usr/include/fts.h
    mkdir -p /out/usr/lib/pkgconfig
    cp libfts.a libfts.so.0.0.0 /out/usr/lib/
    ln -s libfts.so.0.0.0 /out/usr/lib/libfts.so.0
    ln -s libfts.so.0 /out/usr/lib/libfts.so
    sed -e 's|@prefix@|/usr|' -e 's|@exec_prefix@|/usr|' -e 's|@libdir@|/usr/lib|' \
        -e 's|@includedir@|/usr/include|' -e 's|@VERSION@|1.2.7|' musl-fts.pc.in >/out/usr/lib/pkgconfig/musl-fts.pc
  |||)),
  sqlite: split('sqlite-3.51.2', compile('sqlite-autoconf-3510200', |||
    ./configure --prefix=/usr --soname=legacy
    make -j"$BUILD_PARALLELISM" libsqlite3.a libsqlite3.so
    readelf -dW libsqlite3.so | grep -F '(SONAME)' | grep -F '[libsqlite3.so.0]'
    make DESTDIR=/out install-lib install-dll install-headers install-pc
  |||)),
  bzip2: split('libbz2-1.0.8', compile('bzip2-1.0.8', |||
    make -j"$BUILD_PARALLELISM" CC="$CC" CFLAGS="$CFLAGS -D_FILE_OFFSET_BITS=64" libbz2.a
    "$CC" -shared -Wl,-soname,libbz2.so.1.0 -o libbz2.so.1.0.8 -Wl,--whole-archive libbz2.a -Wl,--no-whole-archive
    mkdir -p /out/usr/lib/pkgconfig
    cp libbz2.a libbz2.so.1.0.8 /out/usr/lib/
    ln -s libbz2.so.1.0.8 /out/usr/lib/libbz2.so.1.0
    ln -s libbz2.so.1.0 /out/usr/lib/libbz2.so
    install -Dm644 bzlib.h /out/usr/include/bzlib.h
    cat >/out/usr/lib/pkgconfig/bzip2.pc <<'PC'
    Name: bzip2
    Description: bzip2 compression library
    Version: 1.0.8
    Libs: -L/usr/lib -lbz2
    Cflags: -I/usr/include
    PC
  |||)),
  lzma: split('liblzma-5.8.1', compile('xz-5.8.1', configure('--disable-nls',
    '-C src/liblzma', '-C src/liblzma install'))),
  zstd: split('zstd-1.5.7', compile('zstd-1.5.7', |||
    make -C lib -j"$BUILD_PARALLELISM" libzstd.a libzstd
    make -C lib PREFIX=/usr DESTDIR=/out install
  |||)),
  libressl: split('libressl-4.0.0', compile('libressl-4.0.0', configure(''))),
  libcurl: split('libcurl-8.20.0', compile('curl-8.20.0',
    configure('--with-openssl=/usr --without-libpsl --without-brotli --without-zstd ' +
              '--with-ca-bundle=/etc/ssl/certs/ca-certificates.crt',
              '-C lib', '-C lib install') +
    'make -C include DESTDIR=/out install\ninstall -Dm644 libcurl.pc /out/usr/lib/pkgconfig/libcurl.pc\n',
    [system.pkgconf, libraries.libressl.dev]), [libraries.libressl], [system.caCertificates]),
  libarchive:
    local deps = [libraries.zlib, libraries.bzip2, libraries.lzma, libraries.zstd];
    split('libarchive-3.8.9', compile('libarchive-3.8.9',
      configure('--without-xml2 --without-expat --without-openssl --without-nettle --without-lz4 ' +
                '--disable-bsdtar --disable-bsdcpio --disable-bsdcat --disable-bsdunzip',
                'libarchive.la', 'install-libLTLIBRARIES install-includeHEADERS install-pkgconfigDATA'),
      [system.pkgconf] + [d.dev for d in deps]), deps),
};
{ [key]: libraries[key].runtime for key in std.objectFields(libraries) }
  + { [key + 'Dev']: libraries[key].dev for key in std.objectFields(libraries) }
