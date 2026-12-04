set -eu
export JOBS="$BUILD_PARALLELISM" LC_ALL=C TZ=UTC0 SOURCE_DATE_EPOCH=0 PYTHONHASHSEED=0
export CARGO_NET_OFFLINE=true
umask 022
private=/opt/rust-bootstrap
mkdir -p /src
for release do
    case "$release" in
        mrustc-0.12.0) tree=/mrustc-2d14b09a7e75166bec4413f48f61e3b3cd4de8ca ;;
        *) tree=/$release ;;
    esac
    test -d "$tree"
    ln -s "$tree" "/src/$release"
done
ln -sf /bin/env /usr/bin/env
if test -d "$private/source-tools"; then ln -s "$private/source-tools" /tmp/source-tools; fi
if test -d "$private/native"; then
    ln -s "$private/native" /tmp/rust-tools
    ln -sf /tmp/rust-tools/bin/bash /bin/bash
fi
if test -d "$private/llvm"; then ln -s "$private/llvm" /tmp/rust-tools/llvm; fi
if test -x /usr/libexec/rust/cc; then
    mkdir -p /build/rust-cc
    ln -s /usr/libexec/rust/cc /build/rust-cc/gcc
    ln -s /usr/libexec/rust/c++ /build/rust-cc/g++
    ln -s /usr/libexec/rust/cc /build/rust-cc/cc
    ln -s /usr/libexec/rust/c++ /build/rust-cc/c++
fi
export PATH=/build/rust-cc:/tmp/rust-tools/bin:/tmp/source-tools/bin:/usr/bin:/bin
