#!/bin/sh
set -eu
ref=${1:-}
pin=5aec27e03a61dae06461becb95089b15fe217233
if [ -z "$ref" ]; then
    cache=build/reference
    ref=$cache/$pin
    if [ ! -d "$ref" ]; then
        mkdir -p "$cache"
        tmp=$(mktemp -d "$cache/download.XXXXXXXX")
        trap 'rm -rf "$tmp"' EXIT
        curl -fLsS "https://codeload.github.com/google/jsonnet/tar.gz/$pin" -o "$tmp/ref.tar.gz"
        mkdir "$tmp/src"
        tar -xzf "$tmp/ref.tar.gz" --strip-components=1 -C "$tmp/src"
        mv -T "$tmp/src" "$ref" || test -d "$ref/test_suite"
    fi
fi
python3 tests/jsonnet.py --upstream "$ref/test_suite"
