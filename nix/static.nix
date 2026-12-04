{ pkgs ? import <nixpkgs> { } }:

let
  inherit (pkgs) lib;
  static = pkgs.pkgsStatic;
in
assert static.stdenv.hostPlatform.isLinux && static.stdenv.hostPlatform.isMusl;
static.stdenv.mkDerivation {
  pname = "magpkg";
  version = "unstable";

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../Makefile
      ../cmd
      ../libmagpkg
      ../libjsonnet/Makefile
      ../libjsonnet/include
      ../libjsonnet/src
      ../libjsonnet/stdlib
      ../libjsonnet/vendor
    ];
  };

  strictDeps = true;
  nativeBuildInputs = [ static.buildPackages.pkg-config pkgs.buildPackages.binutils ];
  buildInputs = [ static.curl static.libarchive static.musl-fts static.sqlite ];
  enableParallelBuilding = true;

  preBuild = ''
    makeFlagsArray+=("LDLIBS=$($PKG_CONFIG --static --libs libcurl libarchive sqlite3) -lfts -lm")
  '';
  makeFlags = [ "LDFLAGS=-static" ];

  installPhase = ''
    runHook preInstall
    install -Dm755 build/magpkg "$out/bin/magpkg"
    runHook postInstall
  '';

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
