set -eu
dir=/out/usr/libexec/rust
mkdir -p "$dir"
# The installed GCC specs add -static by default. These drivers opt into
# normal musl linkage while honoring explicit -static and -static-pie.
printf '*self_spec:\n%%{shared:}\n\n' >"$dir/host.specs"
for name in cc c++; do
    case "$name" in cc) driver=gcc ;; c++) driver=g++ ;; esac
    printf '#!/bin/sh\nexec /usr/bin/%s -specs=/usr/libexec/rust/host.specs "$@"\n' "$driver" >"$dir/$name"
    chmod 755 "$dir/$name"
done
