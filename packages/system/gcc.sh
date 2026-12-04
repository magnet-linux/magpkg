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
