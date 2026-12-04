#!/bin/sh
set -eu
bin=$1
ref=${2:-}
pin=5aec27e03a61dae06461becb95089b15fe217233
if [ -z "$ref" ]; then
    cache=$(dirname "$bin")/reference
    ref=$cache/$pin
    if [ ! -d "$ref" ]; then
        mkdir -p "$cache"
        tmp=$(mktemp -d "$cache/download.XXXXXXXX")
        trap 'rm -rf "$tmp"' EXIT
        curl -fLsS "https://codeload.github.com/google/jsonnet/tar.gz/$pin" -o "$tmp/ref.tar.gz"
        mkdir "$tmp/src"
        tar -xzf "$tmp/ref.tar.gz" --strip-components=1 -C "$tmp/src"
        mv "$tmp/src" "$ref"
    fi
fi
JSONNET_BIN="$bin" bash "$ref/test_suite/run_tests.sh"
# The CLI runner checks both tool paths on startup, including in evaluator-only mode.
JSONNET_BIN="$bin" JSONNETFMT_BIN="$bin" DISABLE_FMT_TESTS=1 bash "$ref/test_cmd/run_cmd_tests.sh"
