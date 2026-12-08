# magpkg

Magpkg is a synchronous Rust package manager for Linux. It evaluates Jsonnet manifests, builds packages in isolated filesystems, and publishes tar.zst archives in a local store. Its Rust Jsonnet evaluator preserves shared nodes and back edges, allowing a manifest to refer to the same package from many places without copying its dependency tree. The evaluator uses the upstream Jsonnet standard library. [Package manager](crates/magpkg) · [Evaluator](crates/jsonnet)

## Build and run

Install Rust and Cargo, a C toolchain, pkg-config, libcurl with HTTPS support, SQLite, zstd, and libarchive with gzip, bzip2, xz, and zstd support. Script builds use the built-in Linux container runner and require unprivileged user namespaces.

```sh
cargo build --release --locked -p magpkg
target/release/magpkg init --store ./store
target/release/magpkg install --store ./store --root ./image -f examples/zero-seed.jsonnet
target/release/magpkg --help
```

Run `make test` for the Rust workspace, saved graph fixtures, self-host inputs and Linux CLI integration suites. On NixOS use `nix-shell nix/shell.nix --run 'make test'`. Run `make test-jsonnet-upstream` for the pinned upstream Jsonnet language tests. This target downloads the language fixtures on first use, or accepts an existing upstream checkout via `JSONNET_REF`. For live comparisons, `make test-jsonnet-reference` builds the historical C evaluator from pinned Git history and checks the Rust results against it.

Use `-f` for a manifest file or URL and `-e` for an inline expression. A build accepts one package or an array. Installs require an array describing the complete desired selection. Set `--store` or `MAGPKG_STORE` to override the default `~/.magpkg/store`. Set `--parallelism` to change the recipe's `BUILD_PARALLELISM`. The coordinator builds packages synchronously. Independent processes can share a store.

## Building magpkg with magpkg

Use the self-host manifest to build the static x86-64 musl executable and CA certificates. Use a dedicated installation directory.

```sh
magpkg init --store ./store
magpkg install --store ./store --root ./selfhost-image -f selfhost/selfhost.jsonnet
./selfhost-image/bin/magpkg --help
```

The manifest builds with the catalog's Rust compiler, libcurl, SQLite and libarchive. It fetches the exact registry archives in Cargo.lock by SHA-256 and supplies them to `cargo build --frozen` inside the isolated build root. The recipe checks the ELF and runs the resulting executable. Run `python3 selfhost/rust/update-inputs.py` after changing the lockfile or adding a crate source file. [Self-host recipe](selfhost/rust/magpkg.jsonnet)

An empty package store builds the full toolchain as a transitive build dependency. The pinned x86-64 zero seed leads to the native C/C++ tools, which build mrustc and Rust 1.90.0. Rust 1.94.0 is the only intermediate release before Rust 1.100.1, whose stage-2 rustc and matching Cargo build magpkg. A populated store reuses completed stages. The installed runtime contains magpkg and CA certificates. The initial magpkg executable runs the build. [Rust compiler chain](packages/rust.libsonnet)

For a separate Nix-built static Rust executable, run `nix-build nix/static.nix`.

## Shared libraries and development files

The [library catalog](packages/lib/catalog.libsonnet) exports `bzip2`, `libarchive`,
`libcurl`, `libressl`, `lzma`, `muslFts`, `sqlite`, `zlib`, and `zstd`.
Each runtime package installs the versioned shared objects and their SONAME links
in `/usr/lib`. Its `Dev` package adds the headers, linker symlinks, static archives,
and pkg-config metadata from the same build. Selecting a `Dev` package also supplies
its runtime and the development files needed to link its dependencies.

For example, a dynamically linked archive application uses
`buildDeps: [pkgs.buildEnv, pkgs.pkgconf, pkgs.libarchiveDev]` and
`runDeps: [pkgs.libarchive]`. The [smoke recipe](tests/libarchive-runtime.jsonnet)
opts out of GCC's static executable default and exercises zstd compression.
To run it with its installed runtime dependencies:

```sh
magpkg install --store ./store --root ./archive-image -f tests/libarchive-runtime.jsonnet
unshare --user --map-root-user chroot ./archive-image /bin/archive-smoke
```

To check both outputs of every library with an initialized store, run
`python3 tests/libraries.py target/release/magpkg ./store`.

For a static application, use the same build dependencies, link with `-static`
and `pkg-config --static --libs libarchive`, and declare the data the application
needs at runtime. For example, magpkg installs a CA bundle for HTTPS.

## Importing packages from a URL

`build`, `export`, and `install` accept a raw HTTP or HTTPS manifest URL with `-f`.
For example, install the small x86-64 Linux Zero interpreter into a fresh directory:

```sh
demo=$(mktemp -d)
magpkg init --store "$demo/store"
magpkg install --store "$demo/store" --root "$demo/image" \
  -f https://raw.githubusercontent.com/magnet-linux/magpkg/main/examples/zero-seed.jsonnet
sha256sum "$demo/image/bin/zero"
```

A local manifest or an inline expression can also import a remote catalog and
select individual packages:

```jsonnet
local pkgs = import 'https://raw.githubusercontent.com/OWNER/REPO/v1.2.3/packages/packages.libsonnet';
[pkgs.busybox]
```

Inside a remote file, `import`, `importstr`, and `importbin` resolve relative
references against that file's URL after redirects. A leading slash refers to
the root of the HTTP server. Magpkg reuses each downloaded file for one
evaluation and fetches it again on the next invocation. Use immutable URLs
such as commit URLs when you want the same package definitions on future runs.

## Recipes

A package can contain `name`, `build`, `fetch`, `runDeps` and `buildDeps`. Each fetch has a single-component `filename`, a hex `sha256`, and ordered mirror `urls`. HTTP and HTTPS mirrors support redirects. A mirror beginning with `~/` reads a regular file from a local checkout using `HOME`. All mirrors are checked against the same digest. The built-in `build: "untar"` extracts the fetched tar archives into the output and can bootstrap the package that supplies `/bin/sh`. Scripts starting with `#!/bin/zero` execute with the packaged Zero interpreter. The runner removes that line and passes the job count as `(argv 1)`. Older `#!/bin/lisp` recipes use the packaged Lisp interpreter. Shell scripts execute with `/bin/sh` in `/build`, read staged sources in `/fetch`, and write their package contents to `/out`. Archive entries can be regular files, directories, or links.

A source build installs its direct build and runtime dependencies plus their runtime closures into a private root. Build dependencies and their runtime closures are also available under `/store/<name>-<recipe-hash>`. A cached package requires only its runtime closure.

Magpkg starts a copy of itself to set up the build container. It maps the caller to UID and GID 0 inside a user namespace, switches to the prepared filesystem, mounts a minimal `/dev` and read-only `/proc`, and drops Linux capabilities before starting the interpreter. The recipe gets private mount, PID, IPC, UTS and network namespaces with loopback networking. A supervisor reaps child processes and tears down remaining descendants when the recipe finishes or the coordinator exits.

The package key uses the Go recipe hash format. The build script, ordered fetch filenames and source hashes, and ordered dependency hashes enter the digest. Names and mirror URLs are metadata. The new store addresses archives solely by recipe hash.

## Export a runtime closure

Use `magpkg export` to build one package or an array of packages and archive their
combined runtime filesystem. For example, export the self-hosted binary and the
CA bundle in any of the three formats:

```sh
magpkg export -f selfhost/selfhost.jsonnet -o magpkg.tar
magpkg export -f selfhost/selfhost.jsonnet -o magpkg.tar.gz
magpkg export -f selfhost/selfhost.jsonnet -o magpkg.tar.zst
```

The filename selects the compression. `.tgz` also selects gzip. For other
filenames supply `--format tar`, `--format tar.gz`, or `--format tar.zst`.
A named output is published atomically and must be a new file. Use `-o -`
to stream plain tar by default or select compression explicitly:

```sh
magpkg export -f selfhost/selfhost.jsonnet -o - | tar -tf -
magpkg export -f selfhost/selfhost.jsonnet -o - --format tar.gz | tar -tzf -
```

Build logs go to stderr. Each archive contains relative paths in sorted order,
with zero timestamps and numeric owner and group IDs of zero. Identical paths
shared by packages appear once. Conflicting entries fail before any archive
bytes are written. Build-only tools and installer bookkeeping are excluded.

## Package catalog and declarative installs

Import the [public package catalog](packages/packages.libsonnet) in recipes and install manifests. The [system manifest](packages/system.jsonnet) selects `pkgs.base` for x86-64 Linux. Use `buildDeps: [pkgs.buildEnv]` to build another package with the public toolchain.

- `musl` supplies musl 1.2.5 headers in `/usr/include`, PIC startup objects, static libc, and the shared musl loader in `/lib`.
- `busybox` supplies static BusyBox 1.38.0, ash at `/bin/sh`, and the base utilities in `/bin`.
- `gcc` supplies GCC and G++ 16.2.0 for `x86_64-unknown-linux-musl`. Its runtime dependencies supply the matching libc, GNU assembler and linker. `cc` resolves to `/usr/bin/cc`.
- `muslRuntime` supplies the shared libc, loader, and loader search path. `gccRuntime` adds the shared GCC unwinder and atomic operations library. `cxxRuntime` adds the shared C++ standard library. These recipes copy the libraries from the same musl and GCC builds used by the compiler.
- `buildEnv` includes the compiler, BusyBox and GNU Make. `base` installs that environment and creates `/dev`, `/proc` and a sticky `/tmp`.
- `rust` adds Rust 1.100.1, Cargo and the matching standard library for `x86_64-unknown-linux-musl`. Select `[pkgs.base, pkgs.rust]` in the system manifest or use `buildDeps: [pkgs.buildEnv, pkgs.rust]` for a Rust build.
- `oksh` is available separately. Its `/bin/sh` overlaps with BusyBox.

The x86-64 catalog starts from the 4,075-byte interpreter and source tree pinned in [zero.libsonnet](packages/bootstrap/zero.libsonnet). Magpkg fetches both by SHA-256 and runs the upstream Zero build programs inside its build root. The seed builds native zeroc, assembler, linker, archiver, and C compiler. Those tools build musl and BusyBox, followed by GNU Make, binutils, and GCC 4.7.4, 9.5.0, and 16.2.0. Before the public rebuild, the private GCC must reproduce the interpreter and native zeroc byte for byte and pass upstream's C and C++ checks. Each compiler stage has its own store key. [Pinned Zero bootstrap](https://github.com/magnet-linux/zero/tree/a3ee16f7b51b3ddc38a15a4b46a3c7323b9c81c0/bootstrap)

The public system rebuilds musl, binutils, and GCC 16 with an explicit build-time sysroot. The public compiler then builds BusyBox, Make, and oksh. A cold build can take hours. Use `--parallelism N` to set the job count. To check the transition from Zero to a working shell and C compiler before building GCC, run:

```sh
target/release/magpkg build --store ./store -f tests/zero.jsonnet
```

The experimental handwritten x86-64 Linux Lisp seed is in `packages/bootstrap/lisp-x86_64.s`. Run `make asm-seed` to build `build/asm-seed/lisp` with Zero's assembler and linker. The target then runs those tools under the new interpreter, compares both generations byte for byte, exercises the reader, evaluator and collector, and rebuilds bootstrap3's reference C seed. Set `ZERO_DIR` to locate another bootstrap3 checkout or `LISP_SEED` to use a GCC-built interpreter for the first pass. This target exercises the historical bootstrap3 Lisp interpreter independently of the current Zero package catalog.

To compare interpreter size and speed, pass the executables to the benchmark. It times the Zero C compiler on `lisp.c` and the Zero assembler and linker on the handwritten source, checks all outputs byte for byte, and reports median child CPU time over five runs.

```sh
zero=~/src/bootstrap3/zero
gcc -O2 -m64 -march=x86-64 -ffreestanding -fno-pie -fno-stack-protector \
    -fno-asynchronous-unwind-tables -fno-ident -fcf-protection=none \
    -fomit-frame-pointer -momit-leaf-frame-pointer -nostdlib -static -s \
    -Wl,--build-id=none,-z,noseparate-code "$zero/lisp/lisp.c" -o build/asm-seed/gcc-O2
python3 tests/bench_asm_seed.py "$zero" "$zero/lisp/lisp" build/asm-seed/gcc-O2 build/asm-seed/lisp
```

```sh
target/release/magpkg init --store ./store
target/release/magpkg install --store ./store --root ./image -f packages/system.jsonnet
unshare --user --map-root-user chroot ./image /bin/sh -c 'PATH=/usr/bin:/bin; readlink /bin/sh; gcc -dumpfullversion'
```

The smoke test builds and runs C and C++20 programs using `pkgs.buildEnv`. It can also run in the installed root.

```sh
target/release/magpkg build --store ./store -f tests/bootstrap.jsonnet
unshare --user --map-root-user chroot ./image /bin/sh -s < tests/bootstrap.sh
```

For a dynamically linked C++ application, use `buildDeps: [pkgs.buildEnv]` and `runDeps: [pkgs.cxxRuntime]`.
The runtime smoke test overrides the compiler's static default, exercises C++ exception handling and
atomic operations, and runs directly in a fresh application root:

```sh
target/release/magpkg install --store ./store --root ./cxx-image -f tests/cxx-runtime.jsonnet
unshare --user --map-root-user chroot ./cxx-image /usr/bin/cxx-runtime-smoke
```

The [Rust recipe](packages/rust.libsonnet) uses the scripts and mrustc patches in `packages/rust/` and builds LLVM from the Rust 1.90.0 source tree. GCC compiles mrustc 0.12.0, which bootstraps Rust and Cargo 1.90.0. Rust 1.90.0 builds 1.94.0, which builds 1.100.1. Each recipe verifies its stage0 rustc and Cargo versions. Bootstrap patches adapt the temporary compilers to the older syntax and library APIs. Each release builds Cargo with its own compiler. The public 1.100.1 compiler rebuilds itself at stage 2 from the original compiler sources. Rust distributions build offline from their vendored crates. The installed host linker supports procedural macros, and `rustc -C target-feature=+crt-static` produces static executables. The GNU drivers still produce static executables by default.

```sh
target/release/magpkg install --store ./store --root ./image -e "local p = import 'packages/packages.libsonnet'; [p.base, p.rust]"
target/release/magpkg build --store ./store -f tests/rust.jsonnet
unshare --user --map-root-user chroot ./image /bin/sh -s -- /usr/bin 1.100.1 < packages/rust/check.sh
```

Install takes an explicit target directory and a Jsonnet array specifying the complete desired package set. It builds missing artifacts in the store, then installs those roots and their runtime dependencies. Build dependencies supply tools during package construction. Applying `-e '[]'` removes the managed contents. Dry runs can populate the store and leave the target untouched.

Before applying changes, the installer compares package contents, the previous manifest, and the filesystem. Identical package entries share ownership. An unmanaged file is a conflict even when its bytes match. Existing directories retain their permissions. Installer-created directories are removed when empty. A locally edited file survives an install that still requests its previous package contents. Replacing or removing that edit requires resolving the reported conflict first. Parent symlinks are conflicts.

Installers lock the target directory. The private `.magpkg/state` SQLite database records package hashes, root selections, per-path owners, and fingerprints. The installer reserves `.magpkg` at the root and the `.magpkg-txn-` filename prefix for its temporary entries. After a successful preflight it publishes a durable journal, applies the changes, and publishes the new manifest. Other filesystem readers can observe individual changes while the install runs. An interrupted install resumes from its journal on the next applying invocation. A dry run reports pending recovery. Run installation with an account that can inspect the managed contents and write to the target.

## Local store and concurrent builds

The store writes packages to `pkgs/<recipe-hash>.tar.zst` and sources to `fetch/<sha256>`. Writers use permanent per-digest lock files in `locks/pkg/` and `locks/fetch/`. A writer checks the final path before and after taking the exclusive lock. The CLI prepares dependencies and sources before claiming a package. Each process holds at most one claim.

The coordinator writes to a unique temporary file in the destination directory, syncs the completed file, renames it, and syncs the directory. The container runner executes the script in a separate process with its inherited store descriptors closed. SIGINT and SIGTERM cancel pending work. A hard kill can leave a hidden temporary file or a work directory under `tmp/`. A retry uses a fresh workspace. Leave the lock files in place across builds.

Run `magpkg clean --store PATH --dry-run` to list abandoned download files, archive staging files, and build work directories. Omit `--dry-run` to remove the listed kinds of entries. Each run checks the current locks. Active producers keep their temporary paths, and cleanup preserves published packages, cached sources, and lock files. The Rust cleaner identifies work directories by their recipe digest.
