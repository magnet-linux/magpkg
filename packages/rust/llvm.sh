set -eu
out=/tmp/rust-tools
triplet=x86_64-unknown-linux-musl
# Build the X86 backend from the same Rust release as the first compiler.
cmake -S "/src/rustc-1.90.0-src/src/llvm-project/llvm" -B llvm-build -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$out/llvm" -DLLVM_TARGETS_TO_BUILD=X86 \
    -DLLVM_DEFAULT_TARGET_TRIPLE="$triplet" -DLLVM_INCLUDE_TESTS=OFF \
    -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF \
    -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF
cmake --build llvm-build -j "$JOBS"
cmake --install llvm-build
echo 'define i32 @answer() { ret i32 42 }' | "$out/llvm/bin/llc" -filetype=obj -o llvm.o
echo 'int answer(void); int main(void) { return answer() != 42; }' >call.c
gcc call.c llvm.o -o call
./call

# Static Rust binaries use LLVM's unwinder from the musl self-contained sysroot.
cmake -S "/src/rustc-1.90.0-src/src/llvm-project/runtimes" -B unwind-build -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_ENABLE_RUNTIMES=libunwind -DLIBUNWIND_ENABLE_SHARED=OFF -DLIBUNWIND_INCLUDE_TESTS=OFF
cmake --build unwind-build --target unwind_static -j "$JOBS"
archive=$(find unwind-build -name libunwind.a)
mkdir -p /out/opt/rust-bootstrap /out/usr/lib
mv "$out/llvm" /out/opt/rust-bootstrap/llvm
cp "$archive" /out/usr/lib/libunwind.a
