set -eu
export CC=/usr/bin/gcc
cd /oksh-15f69e430e27eebee4dd9eb5c1fd570804ab15bd
/bin/sh ./configure --prefix=/usr --bindir=/bin --disable-curses --enable-small --enable-static
make -j"$BUILD_PARALLELISM"
mkdir -p /out/bin /out/usr/share/licenses/oksh
cp oksh /out/bin/
ln -s oksh /out/bin/sh
cp LEGAL /out/usr/share/licenses/oksh/
