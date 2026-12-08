function(boot)
local src = import 'sources.libsonnet';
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
local buildWithSysroot = |||
  set -eu
  export LC_ALL=C TZ=UTC0 SOURCE_DATE_EPOCH=0 SHELL=/bin/sh CONFIG_SHELL=/bin/sh
  test "$(/usr/bin/gcc -dumpfullversion)" = 16.2.0
  set -- /store/musl-1.2.5-*
  test "$#" = 1 && test -f "$1/lib/crt1.o" && test -f "$1/lib/libc.a" || exit 1
  ln -s "$1" /build/sysroot
  export CC='/usr/bin/gcc --sysroot=/build/sysroot' CXX='/usr/bin/g++ --sysroot=/build/sysroot'
|||;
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
  local sharedInputs = (import 'rust/inputs.libsonnet')($),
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
    build: |||
      set -eu
      export LC_ALL=C CC=/usr/bin/gcc
      test "$($CC -dumpfullversion)" = 16.2.0
      cd /musl-1.2.5
      # mrustc's generated C uses more than 128 pthread keys.
      sed -i 's/^#define PTHREAD_KEYS_MAX 128$/#define PTHREAD_KEYS_MAX 256/' include/limits.h
      CFLAGS=-fPIC ./configure --prefix=/usr --libdir=/lib --syslibdir=/lib --disable-wrapper
      make -j"$BUILD_PARALLELISM"
      make DESTDIR=/out install
      mkdir -p /out/usr/lib /out/etc /out/usr/share/licenses/musl
      # Rust's musl-root expects the startup files and libc archive under usr/lib.
      for file in /out/lib/*.a /out/lib/libc.so /out/lib/*crt*.o; do
          ln -s "../../lib/${file##*/}" "/out/usr/lib/${file##*/}"
      done
      printf '%s\n' /lib:/usr/lib:/usr/lib64 >/out/etc/ld-musl-x86_64.path
      cp COPYRIGHT /out/usr/share/licenses/musl/
    |||,
  },
  binutils: {
    name: 'binutils-2.40',
    buildDeps: shellTools + [boot.gcc, boot.binutils, $.musl, src('binutils-2.40')],
    build: buildWithSysroot + |||
      export GREP=/bin/grep SED=/bin/sed EGREP='/bin/grep -E' FGREP='/bin/grep -F'
      lt_cv_sys_max_cmd_len=65536 /bin/sh /binutils-2.40/configure \
          --prefix=/usr --build=x86_64-pc-linux-musl --disable-nls --disable-dependency-tracking \
          --disable-werror --disable-shared --enable-static --disable-gdb --disable-gprof \
          --disable-gprofng --disable-gold --disable-sim --disable-default-execstack \
          --disable-plugins --disable-libctf --without-zstd --enable-deterministic-archives
      make -j"$BUILD_PARALLELISM" SHELL=/bin/sh MAKEINFO=true all-binutils all-gas all-ld
      make SHELL=/bin/sh MAKEINFO=true DESTDIR=/build/install install-binutils install-gas install-ld
      mkdir -p /out/usr
      mv /build/install/usr/bin /out/usr/bin
      mkdir -p /out/usr/share/licenses/binutils
      cp /binutils-2.40/COPYING* /out/usr/share/licenses/binutils/
    |||,
  },
  gcc: {
    name: 'gcc-16.2.0',
    runDeps: [$.musl, $.binutils],
    // Direct build dependency also gives the sysroot a private /store path.
    buildDeps: shellTools + [boot.gcc, boot.gccBuildTools, $.musl] + [src(n) for n in gccSources],
    build: buildWithSysroot + |||
      # Target libraries use the staged libc while building. Installed drivers use /.
      export SED=/usr/bin/sed GREP=/bin/grep EGREP='/bin/grep -E' FGREP='/bin/grep -F'
      export CFLAGS=-O1 CXXFLAGS=-O1 LDFLAGS=-static
      tree=/gcc-16.2.0
      for dep in gmp-6.3.0 mpfr-4.2.2 mpc-1.3.1; do ln -s "/$dep" "$tree/${dep%%-*}"; done
      # The minimal build shell supplies awk and cp for option and header generation.
      sed -i '/gsub .*regex )/s/"[^"]*"/"[+]"/g' "$tree/gcc/opt-functions.awk"
      sed -i 's/^build_install_headers_dir=install-headers-tar$/build_install_headers_dir=install-headers-cp/' "$tree/gcc/config.build"
      triplet=x86_64-unknown-linux-musl
      /bin/sh "$tree/configure" --prefix=/usr --build="$triplet" --host="$triplet" --target="$triplet" \
          --with-sysroot=/ --with-build-sysroot=/build/sysroot --with-native-system-header-dir=/usr/include \
          --with-as=/usr/bin/as --with-ld=/usr/bin/ld \
          --enable-languages=c,c++ --enable-threads=posix --enable-checking=release --disable-bootstrap \
          --disable-multilib --disable-nls --enable-shared --enable-static --disable-werror \
          --disable-libgomp --disable-libitm --disable-libquadmath --disable-libsanitizer --disable-libssp \
          --disable-libvtv --disable-libstdcxx-pch --disable-libcc1 --disable-libgdiagnostics \
          --disable-libgcobol --disable-libgrust --disable-lto --disable-plugin --without-isl --without-zstd
      make -j"$BUILD_PARALLELISM" MAKEINFO=true
      make -j"$BUILD_PARALLELISM" MAKEINFO=true DESTDIR=/out install
      # Apply the static executable default to installed drivers. Rust uses an
      # alternate self_spec for dynamic host tools and procedural macros.
      specdir=/out/usr/lib/gcc/$triplet/16.2.0
      # An external specs file also replaces GCC's synthesized libgcc rules.
      # Keep those rules so static C++ programs link libgcc_eh.
      "/out/usr/bin/gcc" -dumpspecs > /build/default.specs
      sed '/^\*self_spec:$/ { n; s/^$/%{!shared:%{!r:%{!static:%{!static-pie:-static}}}}/; }' \
          /build/default.specs >"$specdir/specs"
      ln -s gcc /out/usr/bin/cc
      mkdir -p /out/usr/share/licenses/gcc
      cp "$tree"/COPYING* /out/usr/share/licenses/gcc/
    |||,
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
    build: |||
      set -eu
      cd /busybox-1.38.0
      export CC=/usr/bin/gcc HOSTCC=/usr/bin/gcc LC_ALL=C SOURCE_DATE_EPOCH=0 TZ=UTC0
      # Select the base applets explicitly. Use /bin for every public command.
      applets='
      [ ash awk basename cat chmod cmp comm cp cut date dd diff dirname du echo egrep env expr false
      fgrep find grep head hostname id install kill link ln ls mkdir mktemp mv nl nproc od printf
      pwd readlink realpath rm rmdir sed sh sleep sort tail tee test touch tr true tty uname uniq wc
      which xargs
      '
      options='
      BUSYBOX STATIC INSTALL_APPLET_SYMLINKS SH_IS_ASH SHELL_ASH ASH_OPTIMIZE_FOR_SIZE
      ASH_CMDCMD ASH_JOB_CONTROL ASH_ALIAS ASH_ECHO ASH_PRINTF ASH_TEST ASH_GETOPTS FEATURE_SH_MATH
      FEATURE_SH_MATH_64 FEATURE_TEST_64 LONG_OPTS FEATURE_AWK_LIBM FEATURE_FIND_PRINT0
      FEATURE_FIND_MTIME FEATURE_FIND_MMIN FEATURE_FIND_PERM FEATURE_FIND_TYPE FEATURE_FIND_MAXDEPTH
      FEATURE_FIND_NEWER FEATURE_FIND_EXEC FEATURE_FIND_NOT FEATURE_FIND_PAREN FEATURE_FIND_PRUNE
      FEATURE_FIND_DEPTH FEATURE_FIND_PATH FEATURE_FIND_REGEX FEATURE_FIND_LINKS
      FEATURE_XARGS_SUPPORT_QUOTES FEATURE_XARGS_SUPPORT_ZERO_TERM FEATURE_XARGS_SUPPORT_REPL_STR
      FEATURE_SORT_BIG FEATURE_READLINK_FOLLOW FEATURE_DIFF_DIR FEATURE_TR_CLASSES FEATURE_TR_EQUIV
      FEATURE_FANCY_ECHO FEATURE_FANCY_HEAD FEATURE_FANCY_TAIL FEATURE_TOUCH_SUSV3
      FEATURE_PRESERVE_HARDLINKS FEATURE_INSTALL_LONG_OPTIONS FEATURE_DD_IBS_OBS FEATURE_DATE_ISOFMT
      FEATURE_DATE_COMPAT FEATURE_GREP_CONTEXT FEATURE_LS_SORTFILES FEATURE_LS_FOLLOWLINKS
      FEATURE_LS_TIMESTAMPS FEATURE_LS_FILETYPES FEATURE_LS_RECURSIVE
      '
      for applet in $applets; do
          case "$applet" in
              '[') options="$options TEST1" ;;
              sh) ;;
              *) options="$options $(echo "$applet" | tr a-z A-Z)" ;;
          esac
      done
      make allnoconfig
      for opt in $options; do
          echo "s/^# CONFIG_$opt is not set$/CONFIG_$opt=y/"
      done >/build/enable.sed
      sed -i -f /build/enable.sed .config
      make oldconfig </dev/null
      make -j"$BUILD_PARALLELISM" CC="$CC" HOSTCC="$HOSTCC" busybox
      mkdir -p /out/bin /out/usr/share/licenses/busybox
      cp busybox /out/bin/
      ./busybox --list >/build/applets
      for applet in $applets; do
          grep -Fx "$applet" /build/applets >/dev/null
          ln -s busybox "/out/bin/$applet"
      done
      cp LICENSE /out/usr/share/licenses/busybox/
    |||,
  },
  make: {
    name: 'make-4.2.1',
    buildDeps: [$.busybox, boot.make, $.gcc, src('make-4.2.1')],
    build: |||
      set -eu
      export CC=/usr/bin/gcc CFLAGS='-O2 -std=gnu17' LC_ALL=C
      /bin/sh /make-4.2.1/configure --prefix=/usr --disable-nls --without-guile
      make -C glob -j"$BUILD_PARALLELISM"
      make -j"$BUILD_PARALLELISM" make
      mkdir -p /out/usr/bin /out/usr/share/licenses/make
      cp make /out/usr/bin/make
      cp /make-4.2.1/COPYING /out/usr/share/licenses/make/
    |||,
  },
  rust: (import 'rust.libsonnet')($),
  oksh: {
    name: 'oksh-7.9',
    buildDeps: [$.buildEnv, src('oksh-7.9')],
    build: |||
      set -eu
      export CC=/usr/bin/gcc
      set -- /oksh-*
      test "$#" = 1
      cd "$1"
      /bin/sh ./configure --prefix=/usr --bindir=/bin --disable-curses --enable-small --enable-static
      make -j"$BUILD_PARALLELISM"
      mkdir -p /out/bin /out/usr/share/licenses/oksh
      cp oksh /out/bin/
      ln -s oksh /out/bin/sh
      cp LEGAL /out/usr/share/licenses/oksh/
    |||,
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
system + (import 'lib/catalog.libsonnet')(system)
