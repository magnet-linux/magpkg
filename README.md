# magpkg

`magpkg build` evaluates a Jsonnet recipe, builds its dependencies and publishes each package as a tar.zst archive in a local store. The executable links the C libraries in `libmagpkg/` and `libjsonnet/`.

## Build and run

Build with GNU make, a C11 compiler, pkg-config, SQLite 3, libcurl 7.85 or newer, and libarchive with gzip, bzip2, xz and zstd support. Shell recipes use Linux user, mount, PID, IPC, UTS and network namespaces and the Linux 5.9+ `close_range` syscall. The host must allow the build user to create these namespaces.

```sh
make -j
build/magpkg init --store ./store
build/magpkg build --store ./store -f recipe.jsonnet
```

On NixOS, `nix-shell nix/shell.nix --run 'make -j test'` supplies the compiler dependencies and runs the integration tests. Tests use a loopback HTTP server and package the local shell as a build dependency.

Build the fully static musl executable for Linux with the following command.

```sh
nix-build nix/static.nix
./result/bin/magpkg --help
```

The derivation checks the installed ELF for dynamic library dependencies and a program interpreter. To exercise the static executable against the local HTTP server and namespace runner, run `nix-shell nix/shell.nix --run 'python3 tests/build.py result/bin/magpkg'`.

Use `-e` for an inline expression. A recipe can return a package or an array of packages. `--store` defaults to `MAGPKG_STORE` or `~/.magpkg/store`. `--parallelism` sets `BUILD_PARALLELISM` inside each script. Output lines give the status, display name with recipe hash, and absolute archive path. Script stdout and stderr pass through to the caller.

`build`, `export`, `install`, and `venv` write build progress to stderr. Each line names the package and its current phase, including waits for a source or package lock. Successful builds report elapsed time and a count of built and cached packages. A failed build reports the package, phase, elapsed time, and cause. Use `-v` or `--verbose` to include short recipe hashes, individual cache hits, and archive publication.

## Building magpkg with magpkg

From an x86-64 Linux checkout, use an existing magpkg to build and install the
[self-hosting manifest](selfhost/selfhost.jsonnet). Use a dedicated install
root because this manifest defines its complete package set.

```sh
magpkg init --store ./store
magpkg install --store ./store --root ./selfhost-image -f selfhost/selfhost.jsonnet
./selfhost-image/bin/magpkg --help
```

The manifest compiles the working tree with the repository Makefile. Its
[source list](selfhost/sources.libsonnet) imports the Makefiles, C files,
headers and Jsonnet standard library relative to the manifest. Edits to those
inputs change the package key. Add an entry when adding a build input. A
manifest loaded from a raw HTTPS URL resolves the same list against the
published tree.

| Dependency | Purpose |
| --- | --- |
| `buildEnv`, `linuxHeaders`, `pkgconf` | GCC, musl, binutils, BusyBox, Make, Linux userspace API headers, and static link metadata. |
| `libcurlDev`, `libresslDev` | HTTP and HTTPS downloads and URL imports. |
| `libarchiveDev`, `zlibDev`, `bzip2Dev`, `lzmaDev`, `zstdDev` | Read gzip, bzip2, xz, and zstd archives and write zstd package archives. |
| `sqliteDev`, `muslFtsDev` | Install state and transaction journals, and filesystem traversal on musl. |
| `caCertificates` | TLS trust data installed at `/etc/ssl/certs/ca-certificates.crt`. |

These reusable tools, libraries and headers belong to the
[package catalog](packages/packages.libsonnet). Self-hosting also uses a private build dependency
that selects GNU `od` from the bootstrap coreutils. The libjsonnet Makefile
uses it to embed the Jsonnet standard library. The source list, static link
flags, ELF checks and `/bin/magpkg` installation belong to `selfhost/`.
The Makefile compiles the in-tree Jsonnet evaluator and its vendored C libraries.
The installed package requires only the CA bundle at runtime. When running
the executable directly on a host, it reads the host's CA bundle. A cold build
also builds the catalog's bootstrap toolchain. Subsequent builds reuse its
archives.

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
`python3 tests/libraries.py build/magpkg ./store`.

For a static application, use the same build dependencies, link with `-static`
and `pkg-config --static --libs libarchive`, and declare the data the application
needs at runtime. For example, magpkg installs a CA bundle for HTTPS.

## Importing packages from a URL

`build`, `export`, `install`, and `venv` accept a raw HTTP or HTTPS manifest URL with `-f`.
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

A source build installs its direct build and runtime dependencies plus their runtime closures into a private root. Build dependencies and their runtime closures are also available under `/store/<name>-<recipe-hash>`. A cached package requires only its runtime closure. The script receives a private network namespace, a minimal `/dev` and a read-only `/proc`.

The package key uses the Go recipe hash format. The build script, ordered fetch filenames and source hashes, and ordered dependency hashes enter the digest. Names and mirror URLs are metadata. The new store addresses archives solely by recipe hash.

## Export a runtime closure

Use `magpkg export` to build one package or an array of packages and archive their
combined runtime filesystem. For example, export the self-hosted binary and its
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
build/magpkg build --store ./store -f tests/zero.jsonnet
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
build/magpkg init --store ./store
build/magpkg install --store ./store --root ./image -f packages/system.jsonnet
unshare --user --map-root-user chroot ./image /bin/sh -c 'PATH=/usr/bin:/bin; readlink /bin/sh; gcc -dumpfullversion'
```

The smoke test builds and runs C and C++20 programs using `pkgs.buildEnv`. It can also run in the installed root.

```sh
build/magpkg build --store ./store -f tests/bootstrap.jsonnet
unshare --user --map-root-user chroot ./image /bin/sh -s < tests/bootstrap.sh
```

For a dynamically linked C++ application, use `buildDeps: [pkgs.buildEnv]` and `runDeps: [pkgs.cxxRuntime]`.
The runtime smoke test overrides the compiler's static default, exercises C++ exception handling and
atomic operations, and runs directly in a fresh application root:

```sh
build/magpkg install --store ./store --root ./cxx-image -f tests/cxx-runtime.jsonnet
unshare --user --map-root-user chroot ./cxx-image /usr/bin/cxx-runtime-smoke
```

The [Rust recipe](packages/rust.libsonnet) uses the scripts and mrustc patches in `packages/rust/` and builds LLVM from the Rust 1.90.0 source tree. GCC compiles mrustc 0.12.0, which bootstraps Rust and Cargo 1.90.0. Each pinned successor checks the predecessor against its release metadata. The last compiler builds itself at stage 2. Rust distributions build offline from their vendored crates. The installed host linker supports procedural macros, and `rustc -C target-feature=+crt-static` produces static executables. The GNU drivers still produce static executables by default.

```sh
build/magpkg install --store ./store --root ./image -e "local p = import 'packages/packages.libsonnet'; [p.base, p.rust]"
build/magpkg build --store ./store -f tests/rust.jsonnet
unshare --user --map-root-user chroot ./image /bin/sh -s -- /usr/bin 1.100.1 < packages/rust/check.sh
```

Install takes an explicit target directory and a Jsonnet array specifying the complete desired package set. It builds missing artifacts in the store, then installs those roots and their runtime dependencies. Build dependencies supply tools during package construction. Applying `-e '[]'` removes the managed contents. Dry runs can populate the store and leave the target untouched.

Before applying changes, the installer compares package contents, the previous manifest, and the filesystem. Identical package entries share ownership. An unmanaged file is a conflict even when its bytes match. Existing directories retain their permissions. Installer-created directories are removed when empty. A locally edited file survives an install that still requests its previous package contents. Replacing or removing that edit requires resolving the reported conflict first. Parent symlinks are conflicts.

Installers lock the target directory. The private `.magpkg/state` SQLite database records package hashes, root selections, per-path owners, and fingerprints. The installer reserves `.magpkg` at the root and the `.magpkg-txn-` filename prefix for its temporary entries. After a successful preflight it publishes a durable journal, applies the changes, and publishes the new manifest. Other filesystem readers can observe individual changes while the install runs. An interrupted install resumes from its journal on the next applying invocation. A dry run reports pending recovery. Run installation with an account that can inspect the managed contents and write to the target.

## Development environments

A venv is a directory you create explicitly. Its `rootfs/` holds a declarative installation, `venv.json` identifies the format, and `run` is the host launcher. For example, a `dev.jsonnet` at the top of this checkout can contain:

```jsonnet
local pkgs = import 'packages/packages.libsonnet';
[pkgs.buildEnv]
```

```sh
magpkg venv .venv -f dev.jsonnet
./.venv/run
./.venv/run make test
./.venv/run --ro /nix -- make test
./.venv/run --rw /work/project -- make test
```

Put `magpkg` on the host `PATH` for the launcher. Run options precede the command. With no command, the launcher opens the packaged `/bin/sh` interactively. Command arguments, standard streams and exit status pass through. Entry uses the existing rootfs and works offline.

Sessions use package binaries and libraries, share the host network, and mount host `/home` and `/tmp` read-write and the host resolver configuration read-only when present. They preserve the host working directory and environment variables, with `PATH` and `SHELL` set for the guest. Add host files, sockets or directories with `--ro` or `--rw` using their absolute paths. Use the resolved host path for a symlink outside the shared directories. A more specific mount controls its own subtree. The working directory must be visible through a directory mount. The installed filesystem is read-only and the venv directory itself is masked under shared host directories.

Run the same `magpkg venv` command to apply a changed manifest, or add `--dry-run` to preview it. Concurrent sessions hold shared leases. Close them before updating or removing the directory. After they exit, deleting the venv removes the environment and retains the package store. On Linux, venv sessions require unprivileged user namespaces, OverlayFS in a user namespace, and the Linux 5.12+ recursive mount attributes API.

## Local store and concurrent builds

The store writes packages to `pkgs/<recipe-hash>.tar.zst` and sources to `fetch/<sha256>`. Writers use permanent per-digest lock files in `locks/pkg/` and `locks/fetch/`. A writer checks the final path before and after taking the exclusive lock. The CLI prepares dependencies and sources before claiming a package. Each process holds at most one claim.

The coordinator writes to a unique temporary file in the destination directory, syncs the completed file, renames it, and syncs the directory. The script runs in a child of the same executable with its inherited store descriptors closed. SIGINT and SIGTERM cancel pending work. A hard kill can leave a hidden temporary file or a work directory under `tmp/`. A retry uses a fresh workspace. Leave the lock files in place across builds.

Run `magpkg clean --store PATH --dry-run` to list abandoned download files, archive staging files, and build work directories. Omit `--dry-run` to remove the listed kinds of entries. Each run checks the current locks. Active producers keep their temporary paths, and cleanup preserves published packages, cached sources, and lock files. Work directories from older releases have no digest in their names, so cleanup collects them when all package locks are idle.

The embedding API is in `libmagpkg/include/magpkg.h`. `mp_recipe_from_graph()` owns the converted recipe data, so the caller can destroy its Jsonnet graph before calling `mp_build()`. The initial library supports single-threaded callers sharing the store across processes.
