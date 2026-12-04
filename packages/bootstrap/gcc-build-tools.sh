set -eu
export JOBS="$BUILD_PARALLELISM"
mkdir /src
ln -s /sed-4.9 /m4-1.4.19 /src/
/bin/sh /bootstrap/text-tools.sh
mkdir -p /out/usr/bin
cp /usr/bin/sed /usr/bin/m4 /out/usr/bin/
