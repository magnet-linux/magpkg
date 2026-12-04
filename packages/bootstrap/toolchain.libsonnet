local zero = import 'zero.libsonnet';
local src = import '../sources.libsonnet';
local stage(body) = '#!/bin/zero\n' + (importstr 'stage.zero') + '\n(defun main ()\n' + body + '\n0)\n';
local quote(s) = std.escapeStringJson(s);
local call(args) = '(let args (checked (page) "mmap"))\n' +
  std.join('\n', ['(store (offset args %d) %s)' % [i, args[i]] for i in std.range(0, std.length(args)-1)]) +
  '\n(run args)\n';
// Ordered translation units from upstream bootstrap/host/enter.zero.
local base = ['zero/lib/linux-x86_64.zero', 'zero/lib/memory.zero', 'zero/lib/common.zero'];
local platform = ['bootstrap/host/linux-x86_64.zero', 'bootstrap/common.zero'];
local elf = ['zero-cc/lib/elf.zero'];
local archive = elf + ['zero-cc/lib/archive.zero'];
local units = {
  zeroc: ['zeroc/zeroc.zero', 'zeroc/emit-x86_64.zero'],
  as: elf + ['zero-cc/as/as.zero', 'zero-cc/as/encode-x86_64.zero'],
  ld: archive + ['zero-cc/ld/ld.zero', 'zero-cc/ld/reloc-x86_64.zero'],
  ar: archive + ['zero-cc/ar/ar.zero'],
  cc: ['zero-cc/cc/driver.zero', 'zero-cc/cc/driver-x86_64.zero'],
  cc1: ['zero-cc/cc/' + n + '.zero' for n in [
    'token', 'preprocess', 'types', 'expr', 'fp-literal', 'float-x86_64', 'complex',
    'emit', 'codegen-x86_64', 'abi-x86_64', 'init', 'asm-x86_64', 'cc',
  ]],
  build: platform + ['bootstrap/chroot/' + n + '.zero' for n in ['build', 'musl', 'busybox', 'busybox-edits']],
  'zero-root': platform + ['bootstrap/host/namespace.zero', 'bootstrap/host/run.zero'],
};
local bundle(name, files) =
  '(do (let fd (create ' + quote('/bootstrap/' + name) + '))\n' +
  std.join('\n', ['(append_file fd ' + quote(zero.directory + '/' + f) + ')' for f in files]) +
  '\n(close fd))\n';
local stages = {
  zeroTools: {
    name: 'bootstrap-zero-tools',
    runDeps: [zero.seed],
    buildDeps: [zero.source],
    build: stage(
      '(mkdir "/bootstrap")\n(link "/bin/zero" "/bootstrap/zero")\n' +
      std.join('', [bundle(n + '.zero', base + units[n]) for n in std.objectFields(units)]) +
      std.join('', [bundle(n, ['bootstrap/chroot/' + n]) for n in [
        'busybox.applets', 'busybox.files', 'busybox.config', 'gcc.sh', 'gcc-4.7-time.sed',
        'text-tools.sh', 'rebuild.sh', 'strip-sections.c', 'smoke.zero',
      ]]) + bundle('zero.c', ['zero/zero.c']) + bundle('image.ld', ['zero/image.ld']) +
      bundle('expected-zero', ['zero/zero-x86_64']) +
      // The upstream tools stage creates its own /tmp.
      '(move "/tmp" "/build/runner-tmp")\n' +
      call(['"/bin/zero"', '"/bootstrap/build.zero"', '"tools"', '(argv 1)', '"tools"']) +
      '(move "/bootstrap" "/out/bootstrap")\n(move "/zero-tools" "/out/zero-tools")\n(mkdir "/out/bin")\n' +
      std.join('\n', ['(link "../zero-tools/%s/%s" "/out/bin/%s")' % [t,t,t] for t in ['as','ar','ld','cc']])),
  },
  musl: {
    name: 'bootstrap-musl-1.2.5',
    buildDeps: [$.zeroTools, src('musl-1.2.5')],
    build: stage('(mkdir "/src")\n(link "/musl-1.2.5" "/src/musl-1.2.5")\n' +
      call(['"/bootstrap/build"', '"build"', '(argv 1)', '"musl"']) +
      '(move "/usr" "/out/usr")\n(link "usr/lib" "/out/lib")'),
  },
  busybox: {
    name: 'bootstrap-busybox-1.38.0',
    buildDeps: [$.zeroTools, $.musl, src('busybox-1.38.0')],
    build: stage(call([quote(s) for s in [
      '/bootstrap/build', 'busybox-test', '/busybox-1.38.0', '/bootstrap', '/tmp',
      '/zero-tools/cc/cc', '/', '/out/bin',
    ]])),
  },
} + (import 'gcc.libsonnet')(src);
{
  zeroTools: stages.zeroTools,
  gcc: stages.verifiedGcc,
  musl: stages.musl,
  binutils: stages.binutils,
  make: stages.make,
  busybox: stages.busybox,
  gccBuildTools: stages.gccBuildTools,
}
