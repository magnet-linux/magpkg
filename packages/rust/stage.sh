set -eu
export JOBS="$BUILD_PARALLELISM" LC_ALL=C TZ=UTC0 SOURCE_DATE_EPOCH=0 PYTHONHASHSEED=0
export CARGO_NET_OFFLINE=true
umask 022
private=/opt/rust-bootstrap
mkdir -p /src
link_source() {
    test "$#" = 2 && test -d "$2" || { echo "expected one source directory for $1" >&2; exit 1; }
    ln -s "$2" "/src/$1"
}
for release do
    case "$release" in
        mrustc-*) link_source "$release" /mrustc-* ;;
        *) link_source "$release" "/$release" ;;
    esac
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
