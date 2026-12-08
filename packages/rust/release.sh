set -eu
sourceTools=/tmp/source-tools
rustTools=/tmp/rust-tools
triplet=x86_64-unknown-linux-musl
# x.py invokes the Bash distribution installer through the name "sh".
ln -s bash "$rustTools/bin/sh"
export CC=/usr/libexec/rust/cc CXX=/usr/libexec/rust/c++
export LIBRARY_PATH="$rustTools/lib:$sourceTools/lib"
export CPATH="$rustTools/include:$sourceTools/include"
export OPENSSL_DIR="$sourceTools" OPENSSL_NO_VENDOR=1 OPENSSL_STATIC=1
export PKG_CONFIG_PATH="$rustTools/lib/pkgconfig:$sourceTools/lib/pkgconfig"
export CARGO_NET_OFFLINE=true CARGO_HOME="$PWD/cargo-home"
previous=/tmp/rust-$previousVersion
ln -s "$private/rust-$previousVersion" "$previous"
src=/src/rustc-$version-src
prefix=/tmp/rust-$version
if [ "$generation" = 2 ]; then prefix=/usr; export DESTDIR=/out; fi
test "$(cat "$src/src/version")" = "$version"
required=$(sed -n 's/^compiler_version=//p' "$src/src/stage0")
export LD_LIBRARY_PATH="$previous/lib:$previous/lib/rustlib/$triplet/lib"
"$previous/bin/rustc" -vV | grep -Fx "release: $previousVersion"
test "$("$previous/bin/cargo" --version | cut -d ' ' -f 2)" = "$previousVersion"
test -n "$required"
validation=
if [ "$required" != "$previousVersion" ]; then validation=--skip-stage0-validation; fi
echo "Building Rust $version with $previous"
cat >bootstrap.toml <<TOML
[build]
build = "$triplet"
host = ["$triplet"]
target = ["$triplet"]
build-dir = "$PWD/objects"
rustc = "$previous/bin/rustc"
cargo = "$previous/bin/cargo"
vendor = true
locked-deps = true
extended = true
tools = ["cargo"]
docs = false
python = "$rustTools/bin/python3"
[install]
prefix = "$prefix"
sysconfdir = "etc"
[llvm]
download-ci-llvm = false
ninja = false
targets = "X86"
experimental-targets = ""
[rust]
download-rustc = false
channel = "stable"
default-linker = "$CC"
rpath = true
lld = false
llvm-tools = false
llvm-bitcode-linker = false
debuginfo-level = 0
[target.$triplet]
cc = "$CC"
cxx = "$CXX"
linker = "$CC"
crt-static = false
musl-root = "/usr"
# x.py preserves symlinks when staging std but rejects them in dist.
# /lib holds the physical musl startup objects and both libc link modes.
musl-libdir = "/lib"
[dist]
compression-formats = ["gz"]
TOML
config="$PWD/bootstrap.toml"
(
    cd "$src"
    # Both pinned predecessors differ from the release's recorded stage0.
    # x.py calls its build compiler stage 0 and the compiler it produces stage 1.
    bootstrap() {
        action=$1
        shift
        python3 x.py "$action" $validation --config "$config" -j "$JOBS" "$@"
    }
    if [ "$generation" = 2 ]; then
        # Save the upstream sources before adapting the temporary compiler to Rust 1.94.
        mkdir /build/upstream
        cp -a compiler library /build/upstream/
    fi
    patch_bootstrap
    if [ "$generation" = 1 ]; then
        bootstrap install --stage 1 compiler/rustc library/std
        # Cargo 1.94 needs a newer rustc than the 1.90 seed. Build it with stage 1.
        bootstrap install --stage 2 cargo
    else
        bootstrap build --stage 1 compiler/rustc
        mkdir /build/bootstrap-sources
        mv compiler library /build/bootstrap-sources/
        mv /build/upstream/compiler /build/upstream/library .
        # Keep only the artifacts produced by stage 0. Stage 1 builds upstream rustc and Cargo.
        bootstrap install --stage 2 --keep-stage 0 compiler/rustc library/std cargo
    fi
)
installed=${DESTDIR:-}$prefix
(unset LD_LIBRARY_PATH; check_rust "$installed/bin" "$version")
if [ "$generation" = 1 ]; then
    mkdir -p /out/opt/rust-bootstrap
    mv "$installed" /out/opt/rust-bootstrap/
fi
