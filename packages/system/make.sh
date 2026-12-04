set -eu
export CC=/usr/bin/gcc CFLAGS='-O2 -std=gnu17' LC_ALL=C
/bin/sh /make-4.2.1/configure --prefix=/usr --disable-nls --without-guile
make -C glob -j"$BUILD_PARALLELISM"
make -j"$BUILD_PARALLELISM" make
mkdir -p /out/usr/bin /out/usr/share/licenses/make
cp make /out/usr/bin/make
cp /make-4.2.1/COPYING /out/usr/share/licenses/make/
