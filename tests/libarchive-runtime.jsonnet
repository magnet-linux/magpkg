local pkgs = import '../packages/packages.libsonnet';
[{
  name: 'libarchive-runtime-smoke',
  buildDeps: [pkgs.buildEnv, pkgs.pkgconf, pkgs.libarchiveDev],
  runDeps: [pkgs.libarchive],
  build: |||
    set -eu
    cat >main.c <<'C'
    #include <archive.h>
    #include <stddef.h>
    int main(void) {
        char buffer[4096];
        size_t used = 0;
        struct archive *writer = archive_write_new();
        if (!writer || archive_write_add_filter_zstd(writer) != ARCHIVE_OK ||
            archive_write_set_format_pax_restricted(writer) != ARCHIVE_OK ||
            archive_write_open_memory(writer, buffer, sizeof(buffer), &used) != ARCHIVE_OK ||
            archive_write_close(writer) != ARCHIVE_OK ||
            archive_write_free(writer) != ARCHIVE_OK)
            return 1;
        return used == 0;
    }
    C
    mkdir -p /out/bin
    printf '*self_spec:\n%%{shared:}\n\n' >dynamic.specs
    cc -specs=dynamic.specs $(pkg-config --cflags libarchive) main.c -o /out/bin/archive-smoke \
        $(pkg-config --libs libarchive)
    readelf -dW /out/bin/archive-smoke | grep 'NEEDED.*\[libarchive\.so\.'
    /out/bin/archive-smoke
  |||,
}]
