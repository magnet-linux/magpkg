local pkgs = import '../packages/packages.libsonnet';
{
  name: 'system-smoke',
  buildDeps: [pkgs.buildEnv],
  build: importstr 'bootstrap.sh',
}
