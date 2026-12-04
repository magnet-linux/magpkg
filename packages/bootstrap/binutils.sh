set -eu
export LC_ALL=C TZ=UTC0 SOURCE_DATE_EPOCH=0 SHELL=/bin/sh CONFIG_SHELL=/bin/sh
export CC='/bin/cc --sysroot=/' FORCE_UNSAFE_CONFIGURE=1 AR=/bin/ar RANLIB=: LD=/bin/ld
export GREP=/bin/grep SED=/bin/sed EGREP='/bin/grep -E' FGREP='/bin/grep -F'
lt_cv_sys_max_cmd_len=65536 /bin/sh /binutils-2.40/configure \
    --prefix=/usr --build=x86_64-pc-linux-musl --disable-nls --disable-dependency-tracking \
    --disable-werror --disable-shared --enable-static --disable-gdb --disable-gprof \
    --disable-gprofng --disable-gold --disable-sim --disable-default-execstack \
    --disable-plugins --disable-libctf --without-zstd --enable-deterministic-archives
make -j"$BUILD_PARALLELISM" SHELL=/bin/sh AR=/bin/ar RANLIB=: MAKEINFO=true all-binutils all-gas all-ld
make SHELL=/bin/sh AR=/bin/ar RANLIB=: MAKEINFO=true DESTDIR=/build/install install-binutils install-gas install-ld
mkdir -p /out/usr
mv /build/install/usr/bin /out/usr/bin
mkdir -p /out/usr/share/licenses/binutils
cp /binutils-2.40/COPYING* /out/usr/share/licenses/binutils/
