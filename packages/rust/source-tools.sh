set -eu
out=/tmp/source-tools
export CC="/usr/bin/gcc" CXX="/usr/bin/g++" SHELL=/bin/sh CONFIG_SHELL=/bin/sh
export CFLAGS="-O2 -std=gnu17 -fPIC" FORCE_UNSAFE_CONFIGURE=1
export PATH="$out/bin:$PATH"

build() {
    src=$1
    shift
    mkdir -p "${src##*/}"
    (cd "${src##*/}"
     /bin/sh "$src/configure" --prefix="$out" --disable-nls "$@"
     make -j"$JOBS" MAKEINFO=true
     make install MAKEINFO=true)
}

# Bootstrap diffutils using the BusyBox diff used to configure it.
mkdir -p "$out/bin"
ln -s /bin/diff "$out/bin/diff"
build /src/diffutils-3.10
build /src/grep-3.12 --disable-perl-regexp
build "/src/coreutils-9.7" --enable-no-install-program=stdbuf --without-selinux --without-gmp
build "/src/tar-1.35"
build "/src/gzip-1.14"
build "/src/xz-5.8.1" --disable-shared
cp -R "/src/bzip2-1.0.8" bzip2
(cd bzip2 && make -j"$JOBS" CC="$CC" CFLAGS="$CFLAGS -D_FILE_OFFSET_BITS=64" libbz2.a bzip2 bzip2recover && make PREFIX="$out" install)
build "/src/libressl-4.0.0" --disable-shared
build "/src/curl-8.20.0" --disable-shared --with-openssl="$out" --without-libpsl --without-zstd \
    --without-brotli --with-ca-bundle="/etc/ssl/certs/ca-certificates.crt"
mkdir -p /etc/ssl/certs
cp "/src/certifi-2026.2.25/certifi/cacert.pem" /etc/ssl/certs/ca-certificates.crt
curl --version | grep https
for compressor in gzip bzip2 xz; do
    echo 'archive round trip' >sample
    tar -cf test.tar sample
    "$compressor" -c test.tar >compressed
    "$compressor" -dc compressed >restored.tar
    tar -xOf restored.tar sample | cmp - sample
done
sha256sum sample >sample.sha256
sha256sum -c sample.sha256
mkdir -p /out/opt/rust-bootstrap
mv "$out" /out/opt/rust-bootstrap/source-tools
