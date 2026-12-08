local pkgs = import '../../packages/packages.libsonnet';
local registry = import 'registry.libsonnet';
local files = import 'sources.libsonnet';
local directory(row) = row[0] + '-' + row[1];
local archives = {
  name: 'magpkg-registry-archives',
  build: 'untar',
  fetch: [{
    filename: directory(r) + '.crate',
    urls: ['https://static.crates.io/crates/' + r[0] + '/' + directory(r) + '.crate'],
    sha256: r[2],
  } for r in registry],
};
local vendor = {
  name: 'magpkg-vendored-crates',
  buildDeps: [pkgs.busybox, archives],
  build: 'set -eu\nmkdir -p /out/vendor\n' + std.join('\n', [
    'mv /' + directory(r) + ' /out/vendor/\n' +
    "printf '%s' " + std.escapeStringBash(std.manifestJsonMinified({files: {}, 'package': r[2]})) +
    ' >/out/vendor/' + directory(r) + '/.cargo-checksum.json' for r in registry
  ]),
};
local write(path) =
  local pieces = std.split(path, '/');
  (if std.length(pieces) > 1 then 'mkdir -p ' + std.escapeStringBash(std.join('/', pieces[:-1])) + '\n' else '') +
  "printf '%s' " + std.escapeStringBash(files[path]) + ' >' + std.escapeStringBash(path) + '\n';
[{
  name: 'magpkg-rust',
  buildDeps: [pkgs.rust, pkgs.buildEnv, pkgs.pkgconf, pkgs.libcurlDev, pkgs.libarchiveDev,
              pkgs.sqliteDev, pkgs.linuxHeaders, vendor],
  runDeps: [pkgs.caCertificates],
  build: 'set -eu\n' + std.join('', [write(p) for p in std.objectFields(files)]) + |||
    mkdir -p .cargo
    cat >.cargo/config.toml <<'CONFIG'
    [source.crates-io]
    replace-with = "vendored"
    [source.vendored]
    directory = "/vendor"
    CONFIG
    export PKG_CONFIG_ALL_STATIC=1 LIBSQLITE3_SYS_USE_PKG_CONFIG=1
    export CC=/usr/libexec/rust/cc CXX=/usr/libexec/rust/c++
    # Proc macros and build scripts run on the host. Request static CRT only for target artifacts.
    export CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C target-feature=+crt-static -C relocation-model=static"
    cargo build --frozen --release --target x86_64-unknown-linux-musl --jobs "$BUILD_PARALLELISM" -p magpkg
    bin=target/x86_64-unknown-linux-musl/release/magpkg
    readelf -lW "$bin" >segments
    readelf -dW "$bin" >dynamic
    if grep -w INTERP segments || grep -F '(NEEDED)' dynamic; then exit 1; fi
    "$bin" init --store /build/check-store
    "$bin" build --store /build/check-store -e 'assert std.join("", ["o", "k"]) == "ok"; []'
    install -Dm755 "$bin" /out/bin/magpkg
  |||,
}]
