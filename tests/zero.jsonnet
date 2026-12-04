local boot = import '../packages/bootstrap/toolchain.libsonnet';
{
  name: 'zero-bootstrap-smoke',
  buildDeps: [boot.busybox, boot.musl, boot.zeroTools],
  build: |||
    set -eu
    test "$(/bin/sh -c 'echo $((6 * 7))')" = 42
    cat > hello.c <<'C'
    #include <stdio.h>
    int main(void) { return puts("hello from Zero") < 0; }
    C
    /bin/cc --sysroot=/ hello.c -o hello
    test "$(./hello)" = 'hello from Zero'
  |||,
}
