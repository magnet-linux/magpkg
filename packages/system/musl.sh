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
