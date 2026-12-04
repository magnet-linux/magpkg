# Run inside the installed system root or as a magpkg build script.
set -eu
PATH=/usr/bin:/bin
export PATH
cd /tmp
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

test "$(readlink /bin/sh)" = busybox
test "$(readlink /bin/ash)" = busybox
test "$(/bin/sh -c 'n=6; echo $((n * 7))')" = 42
test -k /tmp
test -d /dev && test -d /proc
test ! -e /bootstrap-tools
test ! -e /zero
test ! -e /zero-tools
test ! -e /bootstrap
test ! -e /bin/zero
test ! -e /bin/lisp
test ! -e /bin/cc
test ! -e /bin/oksh
test "$(readlink /bin/sort)" = busybox
test "$(command -v cc)" = /usr/bin/cc
test "$(gcc -dumpfullversion)" = 16.2.0
test "$(gcc -print-sysroot)" = /
test "$(g++ -dumpmachine)" = x86_64-unknown-linux-musl
test "$(awk 'BEGIN { print 6 * 7 }')" = 42
test "$(printf '%s\n' beta alpha beta | sort | uniq | tr '\n' ' ')" = 'alpha beta '
test "$(printf 'line one\nline two\n' | sed -n '2p')" = 'line two'
/bin/'[' -f /lib/libc.a ']'
cat > hello.c <<'C'
#include <stdio.h>
int main(void) { return puts("hello from musl") < 0; }
C
cc -c hello.c -o hello.o
cc hello.o -o hello
test "$(./hello)" = 'hello from musl'
install -m 755 hello installed
cmp hello installed
cat > modern.cc <<'CXX'
#include <span>
#include <vector>
int main() {
    std::vector<int> values{20, 22};
    std::span<int> view(values);
    return view.front() + view.back() != 42;
}
CXX
printf 'modern: modern.cc\n\t$(CXX) -std=c++20 -o $@ $<\n' > Makefile
make modern
./modern
readelf -lW modern > modern.phdrs
if grep -w INTERP modern.phdrs; then exit 1; fi
# Rust host tools load shared procedural macros. Exercise the same GCC specs
# override while retaining the default static C and C++ checks above.
printf '*self_spec:\n%%{shared:}\n\n' > host.specs
cat >plugin.cc <<'CXX'
#include <stdexcept>
extern "C" int answer() {
    try { throw std::runtime_error("ok"); }
    catch (const std::runtime_error&) { return 42; }
}
CXX
g++ -specs=host.specs -shared -fPIC plugin.cc -o plugin.so
cat >loader.c <<'C'
#include <dlfcn.h>
int main(void) {
    void *lib = dlopen("./plugin.so", RTLD_NOW);
    int (*answer)(void) = lib ? dlsym(lib, "answer") : 0;
    return !answer || answer() != 42;
}
C
gcc -specs=host.specs loader.c -o loader
./loader
gcc -fPIE -static-pie hello.c -o static-pie
test "$(./static-pie)" = 'hello from musl'
readelf -lW static-pie >pie.phdrs
if grep -w INTERP pie.phdrs; then exit 1; fi
echo 'system shell, utilities, static C/C++ and shared host linkage passed'
