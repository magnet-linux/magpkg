function(src)
local gccStage(pkgs, version, prerequisites, predecessor) =
  local releases = ['gcc-' + version] + prerequisites;
  {
    name: 'bootstrap-gcc-' + version,
    buildDeps: [pkgs.busybox, pkgs.gccBuildTools, pkgs.make, pkgs.zeroTools, pkgs.binutils, pkgs.musl] +
               (if predecessor == null then [] else [predecessor]) + [src(name) for name in releases],
    build: 'version=' + version + '\nset -- ' + std.join(' ', releases) + '\n' +
           (importstr 'gcc-stage.sh'),
  };
{
  make: {
    name: 'bootstrap-make-4.2.1',
    buildDeps: [$.busybox, $.zeroTools, $.musl, src('make-4.2.1')],
    build: importstr 'gnu-make.sh',
  },
  binutils: {
    name: 'bootstrap-binutils-2.40',
    buildDeps: [$.busybox, $.zeroTools, $.musl, $.make, src('binutils-2.40')],
    build: importstr 'binutils.sh',
  },
  gccBuildTools: {
    name: 'bootstrap-gcc-build-tools',
    buildDeps: [$.busybox, $.zeroTools, $.musl, $.make, $.binutils, src('sed-4.9'), src('m4-1.4.19')],
    build: importstr 'gcc-build-tools.sh',
  },
  gcc4:: gccStage($, '4.7.4', ['gmp-4.3.2', 'mpfr-2.4.2', 'mpc-0.8.1'], null),
  gcc9:: gccStage($, '9.5.0', ['gmp-6.1.0', 'mpfr-3.1.4', 'mpc-1.0.3'], $.gcc4),
  gcc: gccStage($, '16.2.0', ['gmp-6.3.0', 'mpfr-4.2.2', 'mpc-1.3.1'], $.gcc9),
  verifiedGcc: {
    name: 'bootstrap-gcc-verified',
    runDeps: [$.gcc],
    buildDeps: [$.busybox, $.musl, $.binutils, $.zeroTools],
    build: '/bin/sh /bootstrap/rebuild.sh',
  },
}
