# magpkg

Magpkg builds packages from Jsonnet definitions in isolated Linux sandboxes,
caches content-addressed outputs, and synchronizes a selected runtime closure
into a destination filesystem. Package policy lives in the definitions.

This is the standalone package manager. The official definitions are in
[magnet-linux/packages](https://github.com/magnet-linux/packages), and the
distribution and QEMU installation tests are in
[magnet-linux/magnet-linux](https://github.com/magnet-linux/magnet-linux).

## Build and test

Use Go 1.26.4 or later on Linux:

```sh
make
make test
./out/magpkg --version
./out/magpkg --help
```

`make` builds a statically linked executable with `CGO_ENABLED=0`. It has no
libc dependency. Builds still need the external `bwrap` sandbox program and
the tools supplied by each package's build dependencies. HTTPS downloads use
the host's CA trust store. Static linking does not bundle a compiler or tree.

The optional real sandbox test takes an explicit bootstrap archive, so it
does not depend on a sibling repository or a particular checkout layout:

```sh
make test-sandbox BOOTSTRAP_ARCHIVE=/path/to/bootstrap.tar.zst
```

It requires bubblewrap and working user namespaces. Ordinary tests run without
the seed. Build the manual pages with `make man` (requires scdoc); the source
manuals under `man/` document the commands, package schema, and store format.

## Releases

From a committed Git checkout, run:

```sh
./scripts/release.sh v0.1.0 HEAD
```

The script exports that exact commit, records its revision in `RELEASE`, and
creates a source tarball, a static Linux/amd64 binary tarball, and SHA256SUMS
under `out/release-v0.1.0/`. It uses the Go version in `go.mod` by default;
`GOTOOLCHAIN` may select an explicitly chosen toolchain. Dependency license
notices accompany the binary. Source archives contain no Git metadata.

Run the script twice with the same commit and toolchain to verify identical
outputs. Publish the generated files as release assets and retain their exact
bytes; never replace assets of an existing version. Consumers can download
releases without Git. Development can use an ordinary checkout.

For the static release, verify the downloaded archive against SHA256SUMS,
extract it, and install `bin/magpkg` into a directory on PATH. Releases and
checksums are available on the repository's GitHub Releases page.
