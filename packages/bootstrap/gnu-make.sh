set -eu
export LC_ALL=C TZ=UTC0 SOURCE_DATE_EPOCH=0 SHELL=/bin/sh CONFIG_SHELL=/bin/sh
export CC='/bin/cc --sysroot=/' FORCE_UNSAFE_CONFIGURE=1 GREP=/bin/grep SED=/bin/sed EGREP='/bin/grep -E' FGREP='/bin/grep -F'
/bin/sh /make-4.2.1/configure --prefix=/usr --build=x86_64-pc-linux-musl --disable-nls --without-guile
/bin/sh ./build.sh
mkdir -p /out/usr/bin
cp make /out/usr/bin/make
mkdir -p /out/usr/share/licenses/make
cp /make-4.2.1/COPYING /out/usr/share/licenses/make/
