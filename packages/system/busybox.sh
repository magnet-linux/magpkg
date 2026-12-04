set -eu
cd /busybox-1.38.0
export CC=/usr/bin/gcc HOSTCC=/usr/bin/gcc LC_ALL=C SOURCE_DATE_EPOCH=0 TZ=UTC0
# Select the base applets explicitly. Use /bin for every public command.
applets='
[ ash awk basename cat chmod cmp comm cp cut date dd diff dirname du echo egrep env expr false
fgrep find grep head hostname id install kill link ln ls mkdir mktemp mv nl nproc od printf
pwd readlink realpath rm rmdir sed sh sleep sort tail tee test touch tr true tty uname uniq wc
which xargs
'
options='
BUSYBOX STATIC INSTALL_APPLET_SYMLINKS SH_IS_ASH SHELL_ASH ASH_OPTIMIZE_FOR_SIZE
ASH_CMDCMD ASH_JOB_CONTROL ASH_ALIAS ASH_ECHO ASH_PRINTF ASH_TEST ASH_GETOPTS FEATURE_SH_MATH
FEATURE_SH_MATH_64 FEATURE_TEST_64 LONG_OPTS FEATURE_AWK_LIBM FEATURE_FIND_PRINT0
FEATURE_FIND_MTIME FEATURE_FIND_MMIN FEATURE_FIND_PERM FEATURE_FIND_TYPE FEATURE_FIND_MAXDEPTH
FEATURE_FIND_NEWER FEATURE_FIND_EXEC FEATURE_FIND_NOT FEATURE_FIND_PAREN FEATURE_FIND_PRUNE
FEATURE_FIND_DEPTH FEATURE_FIND_PATH FEATURE_FIND_REGEX FEATURE_FIND_LINKS
FEATURE_XARGS_SUPPORT_QUOTES FEATURE_XARGS_SUPPORT_ZERO_TERM FEATURE_XARGS_SUPPORT_REPL_STR
FEATURE_SORT_BIG FEATURE_READLINK_FOLLOW FEATURE_DIFF_DIR FEATURE_TR_CLASSES FEATURE_TR_EQUIV
FEATURE_FANCY_ECHO FEATURE_FANCY_HEAD FEATURE_FANCY_TAIL FEATURE_TOUCH_SUSV3
FEATURE_PRESERVE_HARDLINKS FEATURE_INSTALL_LONG_OPTIONS FEATURE_DD_IBS_OBS FEATURE_DATE_ISOFMT
FEATURE_DATE_COMPAT FEATURE_GREP_CONTEXT FEATURE_LS_SORTFILES FEATURE_LS_FOLLOWLINKS
FEATURE_LS_TIMESTAMPS FEATURE_LS_FILETYPES FEATURE_LS_RECURSIVE
'
for applet in $applets; do
    case "$applet" in
        '[') options="$options TEST1" ;;
        sh) ;;
        *) options="$options $(echo "$applet" | tr a-z A-Z)" ;;
    esac
done
make allnoconfig
for opt in $options; do
    echo "s/^# CONFIG_$opt is not set$/CONFIG_$opt=y/"
done >/build/enable.sed
sed -i -f /build/enable.sed .config
make oldconfig </dev/null
make -j"$BUILD_PARALLELISM" CC="$CC" HOSTCC="$HOSTCC" busybox
mkdir -p /out/bin /out/usr/share/licenses/busybox
cp busybox /out/bin/
./busybox --list >/build/applets
for applet in $applets; do
    grep -Fx "$applet" /build/applets >/dev/null
    ln -s busybox "/out/bin/$applet"
done
cp LICENSE /out/usr/share/licenses/busybox/
