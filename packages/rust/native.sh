set -eu
out=/tmp/rust-tools
sourceTools=/tmp/source-tools
export CONFIG_SHELL=/bin/sh SHELL=/bin/sh CC=gcc CXX=g++
export CFLAGS="-O2 -fPIC" CXXFLAGS="-O2 -fPIC"
mkdir -p "$out/lib" "$out/bin"

configure_build() {
    src=$1
    shift
    mkdir "${src##*/}"
    (cd "${src##*/}"
     /bin/sh "$src/configure" --prefix="$out" "$@"
     make -j"$JOBS" MAKEINFO=true
     make install MAKEINFO=true)
}

configure_build "/src/bash-5.3" --without-bash-malloc --disable-nls
ln -sf "$out/bin/bash" /bin/bash
configure_build "/src/findutils-4.10.0" --disable-nls
configure_build "/src/patch-2.8" --disable-nls
configure_build "/src/pkgconf-2.5.1" --disable-shared
ln -s pkgconf "$out/bin/pkg-config"
export CPPFLAGS="-I$out/include -I$sourceTools/include" LDFLAGS="-L$out/lib -L$sourceTools/lib"
configure_build "/src/Python-3.12.12" --without-ensurepip --disable-test-modules
python3 -c 'import lzma, subprocess, zlib'
mkdir cmake-build
(cd cmake-build
 # GCC 16 otherwise emits references to generators omitted by CMake's bootstrap.
 CXXFLAGS="$CXXFLAGS -fno-devirtualize" "/src/cmake-3.31.8/bootstrap" --prefix="$out" --parallel="$JOBS" -- \
     -DCMAKE_USE_OPENSSL=OFF -DBUILD_TESTING=OFF
 make -j"$JOBS"
 make install)
mkdir -p /out/opt/rust-bootstrap
mv "$out" /out/opt/rust-bootstrap/native
