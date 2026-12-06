local pkgs = import '../packages/packages.libsonnet';
local inputs = (import '../packages/rust/inputs.libsonnet')(pkgs);
// libjsonnet's Makefile uses GNU od options omitted by our BusyBox build.
// The Linux headers' build tools already contain the static coreutils binary.
local od = {
  name: 'selfhost-od',
  buildDeps: [pkgs.busybox, inputs.sourceTools],
  build: 'install -Dm755 /opt/rust-bootstrap/source-tools/bin/od /out/usr/bin/od',
};
[pkgs.buildEnv, pkgs.linuxHeaders, pkgs.pkgconf, pkgs.libcurlDev,
 pkgs.libarchiveDev, pkgs.sqliteDev, pkgs.muslFtsDev, od]
