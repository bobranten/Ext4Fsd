#!/bin/sh
#
# build.sh: builds e2fsck.exe from the sources of e2fsprogs.
#
# Works on Linux and in MSYS2 with git, make and mingw-w64. On Debian and
# Ubuntu: apt install git make gcc-mingw-w64
#
# usage: ./build.sh [x64|x86]
#
# The result is Release/x64/e2fsck.exe or Release/x86/e2fsck.exe, it does not
# need any other files.

set -e

VERSION=v1.47.4
COMMIT=7ee1d505ef3b37831215f490411f346fe57e9053
URL=${E2FSPROGS_URL:-https://github.com/tytso/e2fsprogs}

ARCH=${1:-x64}
case $ARCH in
x64) HOST=x86_64-w64-mingw32 ;;
x86) HOST=i686-w64-mingw32 ;;
*)   echo "usage: $0 [x64|x86]" >&2; exit 1 ;;
esac

TOP=$(cd "$(dirname "$0")" && pwd)
SRC=$TOP/build/e2fsprogs
OBJ=$TOP/build/$ARCH
OUT=$TOP/Release/$ARCH
JOBS=$(nproc 2>/dev/null || echo 2)

if [ ! -d "$SRC" ]; then
    git -c core.autocrlf=false clone -q --depth 1 --branch $VERSION "$URL" "$SRC"
fi
if [ "$(git -C "$SRC" rev-parse HEAD)" != $COMMIT ]; then
    echo "$SRC is not the expected version of e2fsprogs" >&2
    exit 1
fi

mkdir -p "$OBJ" "$OUT"
cd "$OBJ"

if [ ! -f Makefile ]; then
    "$SRC/configure" --host=$HOST --disable-nls --disable-mmp \
        --disable-fuse2fs --without-libarchive CFLAGS="-O2 -g0" LDFLAGS=-static
fi

# the rest of e2fsprogs can't be built for Windows
for lib in et uuid blkid; do
    make -j$JOBS -C lib/$lib
done
make -C lib/ext2fs ext2_err.h
for lib in e2p support ext2fs; do
    make -j$JOBS -C lib/$lib
done

# without sigcatcher.o, see compat/compat.c
OBJS="unix.o e2fsck.o super.o pass1.o pass1b.o pass2.o pass3.o pass4.o pass5.o
      journal.o badblocks.o util.o dirinfo.o dx_dirinfo.o ehandler.o problem.o
      message.o quota.o recovery.o region.o revoke.o ea_refcount.o rehash.o
      logfile.o readahead.o extents.o encrypted_files.o"
FLAGS="-O2 -g0 -include $TOP/compat/compat.h -idirafter $TOP/compat"

# make doesn't know that they depend on compat.h
rm -f e2fsck/*.o
make -j$JOBS -C e2fsck CFLAGS="$FLAGS" $OBJS

$HOST-gcc -O2 -Wall -D_WIN32_WINNT=0x0600 -DHAVE_CONFIG_H -I lib \
    -I "$SRC/lib" -I "$SRC/lib/ext2fs" -I lib/ext2fs \
    -c "$TOP/volume_io.c" -o e2fsck/volume_io.o
$HOST-gcc -O2 -Wall -c "$TOP/compat/compat.c" -o e2fsck/compat.o

WRAP=-Wl,--wrap=malloc,--wrap=open,--wrap=check_plausibility
(cd e2fsck && $HOST-gcc -static -s $WRAP -o "$OUT/e2fsck.exe" \
    $OBJS volume_io.o compat.o \
    ../lib/libsupport.a ../lib/libext2fs.a ../lib/libe2p.a ../lib/libblkid.a \
    ../lib/libuuid.a ../lib/libcom_err.a -lws2_32 -lpthread)

echo "$OUT/e2fsck.exe"
