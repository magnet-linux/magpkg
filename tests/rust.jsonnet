local pkgs = import '../packages/packages.libsonnet';
{
  name: 'rust-system-smoke',
  buildDeps: [pkgs.base, pkgs.rust],
  build: |||
    set -eu
    test ! -e /opt/rust-bootstrap
    test ! -e /bin/lisp
    test ! -e /tmp/rust-tools
    test ! -e /bin/zero
    set -- /usr/bin 1.100.1
  ||| + (importstr '../packages/rust/check.sh'),
}
