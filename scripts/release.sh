#!/usr/bin/env bash
# Create source and static binary assets from exactly one committed revision.
set -euo pipefail
umask 022
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
version=${1:?usage: release.sh VERSION [REF [OUTPUT-DIRECTORY]]}
[[ "$version" =~ ^v[0-9]+\.[0-9]+\.[0-9]+([.-][A-Za-z0-9.-]+)?$ ]] || {
  echo 'Use a version such as v0.1.0.' >&2; exit 2;
}
revision=$(git -C "$repo" rev-parse --verify "${2:-HEAD}^{commit}")
epoch=$(git -C "$repo" show -s --format=%ct "$revision")
out=$(realpath -m "${3:-$repo/out/release-$version}")
test ! -e "$out" || { echo "Output already exists: $out" >&2; exit 1; }
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
prefix=magpkg-$version
source=$scratch/$prefix
mkdir "$source"
git -C "$repo" archive "$revision" | tar -xf - -C "$source"
printf 'version=%s\nrevision=%s\n' "$version" "$revision" > "$source/RELEASE"
mkdir -p "$out"
archive() {
  tar --format=gnu --sort=name --mtime="@$epoch" --owner=0 --group=0 --numeric-owner \
    -C "$scratch" -cf - "$1" | gzip -n > "$out/$2.tar.gz"
}
archive "$prefix" "$prefix"
export GOTOOLCHAIN=${GOTOOLCHAIN:-go$(awk '$1 == "go" {print $2}' "$source/go.mod")}
export CGO_ENABLED=0 GOOS=linux GOARCH=amd64 GOAMD64=v1
binary=$prefix-linux-amd64
mkdir -p "$scratch/$binary/bin" "$scratch/$binary/share/licenses"
(
  cd "$source"
  go mod download all
  go build -mod=readonly -trimpath -buildvcs=false \
    -ldflags="-s -w -X main.version=$version" -o "$scratch/$binary/bin/magpkg" ./cmd/magpkg
  python3 scripts/dependency-licenses.py "$scratch/$binary/share/licenses"
)
cp "$source/README.md" "$source/RELEASE" "$scratch/$binary/"
archive "$binary" "$binary"
(cd "$out"; sha256sum ./*.tar.gz > SHA256SUMS)
printf 'Release assets: %s\n' "$out"
