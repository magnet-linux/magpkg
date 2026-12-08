{ pkgs ? import <nixpkgs> { } }:

let
  inherit (pkgs) lib;
  static = pkgs.pkgsStatic;
in
assert static.stdenv.hostPlatform.isLinux && static.stdenv.hostPlatform.isMusl;
static.rustPlatform.buildRustPackage {
  pname = "magpkg";
  version = "0.1.0";
  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../Cargo.toml
      ../Cargo.lock
      ../crates
      ../tests/fixtures/bootstrap.jsonnet
    ];
  };
  cargoLock.lockFile = ../Cargo.lock;
  cargoBuildFlags = [ "-p" "magpkg" ];
  # The CLI integration suites exercise Linux user namespaces and run outside the Nix build sandbox.
  cargoTestFlags = [ "--workspace" ];

  nativeBuildInputs = [ static.buildPackages.pkg-config pkgs.buildPackages.binutils ];
  buildInputs = [ static.curl static.libarchive static.musl-fts static.sqlite static.zstd ];
  PKG_CONFIG_ALL_STATIC = "1";
  LIBSQLITE3_SYS_USE_PKG_CONFIG = "1";
  ZSTD_SYS_USE_PKG_CONFIG = "1";
  CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_RUSTFLAGS = "-C target-feature=+crt-static -C relocation-model=static";

  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    readelf -lW "$out/bin/magpkg" > program-headers
    readelf -dW "$out/bin/magpkg" > dynamic-section
    if grep -w INTERP program-headers || grep -F '(NEEDED)' dynamic-section; then
      echo "magpkg has a dynamic runtime dependency" >&2
      exit 1
    fi
    runHook postInstallCheck
  '';

  meta.mainProgram = "magpkg";
}
