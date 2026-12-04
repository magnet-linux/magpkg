set -eu
export LC_ALL=C TZ=UTC0 SOURCE_DATE_EPOCH=0 JOBS="$BUILD_PARALLELISM" DESTDIR=/out
mkdir /src
for input in "$@"; do ln -s "/$input" "/src/$input"; done
/bin/sh /bootstrap/gcc.sh "$version"
if [ "$version" = 16.2.0 ]; then
    ln -s gcc /out/usr/bin/cc
    mkdir -p /out/usr/share/licenses/gcc
    cp "/src/gcc-$version"/COPYING* /out/usr/share/licenses/gcc/
else
    compiler="/out/opt/gcc-$version/bin/g++"
    test "$("$compiler" -dumpversion | cut -d. -f1)" = "${version%%.*}"
    printf '%s\n' '#include <vector>' 'int main() { std::vector<int> v(2, 21); return v[0] + v[1] != 42; }' >/build/check.cc
    "$compiler" /build/check.cc -o /build/check
    /build/check
fi
