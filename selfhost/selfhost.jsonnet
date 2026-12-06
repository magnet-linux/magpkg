local pkgs = import '../packages/packages.libsonnet';
local files = import 'sources.libsonnet';
// printf is an ash builtin. Quoting preserves file contents, including the final newline.
local writeFile(path) =
  local parts = std.split(path, '/');
  local parent = std.join('/', parts[:std.length(parts)-1]);
  (if parent == '' then '' else 'mkdir -p ' + std.escapeStringBash(parent) + '\n') +
  "printf '%s' " + std.escapeStringBash(files[path]) + ' >' + std.escapeStringBash(path) + '\n';
[{
  name: 'magpkg',
  buildDeps: import 'deps.libsonnet',
  runDeps: [pkgs.caCertificates],
  build: 'set -eu\n' + std.join('', [writeFile(path) for path in std.objectFields(files)]) + |||
    libs=$(pkg-config --static --libs libcurl libarchive sqlite3)
    make -j"$BUILD_PARALLELISM" LDFLAGS=-static LDLIBS="$libs -lfts -lm"
    readelf -lW build/magpkg >program-headers
    readelf -dW build/magpkg >dynamic-section
    if grep -w INTERP program-headers || grep -F '(NEEDED)' dynamic-section; then
        echo 'expected a fully static executable' >&2
        exit 1
    fi
    build/magpkg init --store /build/check-store >/dev/null
    build/magpkg build --store /build/check-store -e 'assert std.join("", ["o", "k"]) == "ok"; []'
    install -Dm755 build/magpkg /out/bin/magpkg
  |||,
}]
