set -eu
export LC_ALL=C TZ=UTC0 SOURCE_DATE_EPOCH=0 SHELL=/bin/sh CONFIG_SHELL=/bin/sh
test "$(/usr/bin/gcc -dumpfullversion)" = 16.2.0
set -- /store/musl-1.2.5-*
test "$#" = 1 && test -f "$1/lib/crt1.o" && test -f "$1/lib/libc.a" || exit 1
ln -s "$1" /build/sysroot
export CC='/usr/bin/gcc --sysroot=/build/sysroot' CXX='/usr/bin/g++ --sysroot=/build/sysroot'
