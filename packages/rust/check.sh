# Build a procedural macro and use it from a separate crate, entirely offline.
set -eu
bindir=$1 version=$2
export PATH="$bindir:$PATH" CARGO_NET_OFFLINE=true
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
cd "$work"
export HOME="$work" CARGO_HOME="$work/.cargo"
rustc -vV >compiler-version
grep -Fx "release: $version" compiler-version
grep -Fx 'host: x86_64-unknown-linux-musl' compiler-version
test "$(cargo --version | cut -d ' ' -f 2)" = "$version"
mkdir -p answer/src app/src
printf '[workspace]\nmembers=["answer","app"]\nresolver="2"\n' >Cargo.toml
printf '[package]\nname="answer"\nversion="0.1.0"\nedition="2021"\n[lib]\nproc-macro=true\n' >answer/Cargo.toml
cat >answer/src/lib.rs <<'RS'
extern crate proc_macro;
#[proc_macro]
pub fn answer(_: proc_macro::TokenStream) -> proc_macro::TokenStream {
    "42".parse().unwrap()
}
RS
printf '[package]\nname="app"\nversion="0.1.0"\nedition="2024"\n[dependencies]\nanswer={path="../answer"}\n' >app/Cargo.toml
echo 'fn main() { assert_eq!(answer::answer!(), 42); }' >app/src/main.rs
cargo run --offline -p app
echo 'fn main() { println!("static rust ok"); }' >static.rs
rustc -C target-feature=+crt-static static.rs -o static-test
test "$(./static-test)" = 'static rust ok'
readelf -lW static-test >segments
readelf -dW static-test >dynamic
if grep -q INTERP segments || grep -q NEEDED dynamic; then exit 1; fi
