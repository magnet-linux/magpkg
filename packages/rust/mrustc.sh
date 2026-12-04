set -eu
out=/tmp/rust-1.90.0
rustTools=/tmp/rust-tools
sourceTools=/tmp/source-tools
export CC=gcc CXX=g++ CARGO_NET_OFFLINE=true
export CPATH="$rustTools/include:$sourceTools/include"
export LIBRARY_PATH="$rustTools/lib:$sourceTools/lib"
export PKG_CONFIG_PATH="$rustTools/lib/pkgconfig:$sourceTools/lib/pkgconfig"
export OPENSSL_DIR="$sourceTools" OPENSSL_NO_VENDOR=1 OPENSSL_STATIC=1
export RUSTC_VERSION=1.90.0 RUSTC_CHANNEL=stable MRUSTC_TARGET_VER=1.90 RUSTC_INSTALL_BINDIR=bin
export RUSTC_TARGET=x86_64-unknown-linux-musl OUTDIR_SUF="" PARLEVEL="$JOBS"

# mrustc normally stamps its version.cpp with the current wall clock.
sed -i 's/env LC_TIME=C date -u +/env LC_TIME=C date -u -d @$(SOURCE_DATE_EPOCH) +/' Makefile
mv /rustc-1.90.0-src .
(cd rustc-1.90.0-src && patch -p0 <../rustc-1.90.0-src.patch)
touch rustc-1.90.0-src/dl-version
make -j"$JOBS"
# The release is already extracted and patched. Use LLVM built from the same source release.
make -f minicargo.mk -o rustc-1.90.0-src//dl-version LLVM_CONFIG="$rustTools/llvm/bin/llvm-config" \
    output/rustc output/cargo

# Give each intermediate sysroot musl startup files before it links any Rust.
for prefix in prefix-s prefix-2 prefix; do
    lib=run_rustc/output/$prefix/lib/rustlib/$RUSTC_TARGET/lib/self-contained
    mkdir -p "$lib"
    for f in crt1.o Scrt1.o rcrt1.o crti.o crtn.o libc.a libunwind.a; do
        cp "/usr/lib/$f" "$lib/"
    done
    for f in crtbegin.o crtbeginS.o crtend.o crtendS.o; do cp "$(gcc -print-file-name="$f")" "$lib/"; done
done
make -C run_rustc LLVM_CONFIG="$rustTools/llvm/bin/llvm-config"
prefix=run_rustc/output/prefix
mkdir -p "$out/bin"
cp -R "$prefix/lib" "$out/"
cp "$prefix/bin/rustc_binary" "$out/bin/rustc"
cp "$prefix/bin/cargo" "$out/bin/"
export LD_LIBRARY_PATH="$out/lib:$out/lib/rustlib/$RUSTC_TARGET/lib"
"$out/bin/rustc" -vV
check_rust "$out/bin" 1.90.0
mkdir -p /out/opt/rust-bootstrap
mv "$out" /out/opt/rust-bootstrap/
