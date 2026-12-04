{ pkgs ? import <nixpkgs> {} }:
pkgs.mkShell {
  nativeBuildInputs = [ pkgs.pkg-config pkgs.python3 pkgs.zstd pkgs.gnutar ];
  buildInputs = [ pkgs.curl pkgs.libarchive pkgs.sqlite ];
}
