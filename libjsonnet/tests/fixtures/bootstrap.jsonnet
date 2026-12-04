local bootstrap = {
  name: "bootstrap-toolchain",
  build: "untar",
  fetch: [{
    filename: "bootstrap.tar.gz",
    sha256: "c734d44ae5e3b9a3b0fa8df015f91f0150b24f21f5782bfca9d71bd8bdd62f75",
    urls: ["file:///home/ac/src/compiler-fun/bootstrap/bootstrap.tar.gz"],
  }],
};

local hello = {
  name: "hello-bootstrap",
  build: |||
    set -eu

    cat > hello.c <<'EOF'
    #include <stdio.h>

    int main(void) {
      puts("hello from bootstrap");
      return 0;
    }
    EOF

    cproc -I/include -L/lib -o /out/hello hello.c
    /out/hello > /out/proof.txt
  |||,
  buildDeps: [bootstrap],
};

[bootstrap, hello]
