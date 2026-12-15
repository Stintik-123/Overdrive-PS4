#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
if [ -z "${OO_PS4_TOOLCHAIN:-}" ]; then
    echo "error: set OO_PS4_TOOLCHAIN to the OpenOrbis-PS4-Toolchain root (see docs/PS4.md)" >&2
    exit 1
fi
toolchain="$(cd "$OO_PS4_TOOLCHAIN" && pwd)"
toolchain_file="$root/ps5-react/native/ps4/toolchain-openorbis.cmake"
work="${PS4_PORTS_BUILD:-$root/ps5-react/.build/ps4-ports}"
version="ps4-ports-v3 (zlib 1.3.1, xz 5.6.3, bzip2 1.0.8, zstd 1.5.6 no-trace, mbedtls 3.6.2, curl 8.11.1, libarchive 3.7.7; SDL2 ships with the toolchain)"
sed -i 's/int ioctl(int, int, ...);/int ioctl(int, unsigned long, ...);/' "$toolchain/include/stropts.h"
mkdir -p "$work"
cat > "$work/kernel-stub.c" <<'EOF'
int sceNetGetDnsInfo(void);
int sceNetGetDnsInfo(void) { return -1; }
EOF
clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -isysroot "$toolchain" -isystem "$toolchain/include" \
    -c -o "$work/kernel-stub.o" "$work/kernel-stub.c"
llvm-ar rs "$toolchain/lib/libps4stub.a" "$work/kernel-stub.o"

cat > "$toolchain/include/ps4abs.h" <<'EOF'
#ifndef PS4_ABS_H
#define PS4_ABS_H
#ifdef __cplusplus
extern "C" {
#endif
int abs(int);
long labs(long);
long long llabs(long long);
#ifdef __cplusplus
}
#endif
#endif
EOF

if [ -f "$toolchain/.ports-stamp" ] && [ "$(cat "$toolchain/.ports-stamp")" = "$version" ]; then
    echo "PS4 ports already installed ($version)"
    exit 0
fi

mkdir -p "$work/src"
cd "$work/src"

fetch() {
    local name="$1" url="$2"
    if [ ! -f "$name" ]; then
        echo "downloading $name"
        curl -fL --retry 3 -o "$name" "$url"
    fi
}

extract() {
    local name="$1" archive="$2"
    if [ ! -d "$name" ]; then
        tar -xf "$archive"
        test -d "$name" || { echo "error: archive $archive does not extract to $name" >&2; exit 1; }
    fi
}

install_port() {
    local source="$1" name="$2"
    rm -rf "$work/build-$name"
    cmake -S "$source" -B "$work/build-$name" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$toolchain_file" \
        -DOO_PS4_TOOLCHAIN="$toolchain" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$toolchain" \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DBUILD_SHARED_LIBS=OFF "${@:3}"
    cmake --build "$work/build-$name" -j "${PS4_PORTS_JOBS:-$(nproc)}"
    cmake --install "$work/build-$name"
}

fetch zlib-1.3.1.tar.gz https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
extract zlib-1.3.1 zlib-1.3.1.tar.gz
install_port zlib-1.3.1 zlib
cp "$toolchain/lib/libzlibstatic.a" "$toolchain/lib/libz.a"

fetch xz-5.6.3.tar.gz https://github.com/tukaani-project/xz/releases/download/v5.6.3/xz-5.6.3.tar.gz
extract xz-5.6.3 xz-5.6.3.tar.gz
install_port xz-5.6.3 xz -DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF -DXZ_TOOL_LZMADEC=OFF -DXZ_TOOL_SYMLINKS=OFF -DXZ_BUILD_TESTS=OFF -DXZ_THREADS=0

fetch bzip2-1.0.8.tar.gz https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
extract bzip2-1.0.8 bzip2-1.0.8.tar.gz
if [ ! -f "$toolchain/lib/libbz2.a" ]; then
    cd bzip2-1.0.8
    clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -isysroot "$toolchain" -isystem "$toolchain/include" \
        -O2 -D_FILE_OFFSET_BITS=64 -c blocksort.c huffman.c crctable.c randtable.c compress.c decompress.c bzlib.c
    llvm-ar rs libbz2.a *.o
    cp libbz2.a "$toolchain/lib/libbz2.a"
    cp bzlib.h "$toolchain/include/bzlib.h"
    rm -f *.o
    cd ..
fi

fetch zstd-1.5.6.tar.gz https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz
extract zstd-1.5.6 zstd-1.5.6.tar.gz
install_port zstd-1.5.6/build/cmake zstd -DZSTD_BUILD_SHARED=OFF -DZSTD_BUILD_STATIC=ON -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_TESTS=OFF -DZSTD_MULTITHREAD_SUPPORT=OFF -DCMAKE_C_FLAGS=-DZSTD_NO_TRACE

fetch mbedtls-3.6.2.tar.bz2 https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2
extract mbedtls-3.6.2 mbedtls-3.6.2.tar.bz2
install_port mbedtls-3.6.2 mbedtls -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DUSE_SHARED_MBEDTLS_LIBRARY=OFF -DUSE_STATIC_MBEDTLS_LIBRARY=ON -DCMAKE_C_FLAGS=-DMBEDTLS_NO_PLATFORM_ENTROPY

fetch curl-8.11.1.tar.gz https://curl.se/download/curl-8.11.1.tar.gz
extract curl-8.11.1 curl-8.11.1.tar.gz
sed -i 's/#ifdef IP_BIND_ADDRESS_NO_PORT/#if defined(IP_BIND_ADDRESS_NO_PORT) \&\& defined(SOL_IP)/' curl-8.11.1/lib/cf-socket.c
install_port curl-8.11.1 curl -DCURL_USE_OPENSSL=OFF -DCURL_USE_MBEDTLS=ON \
    -DMBEDTLS_INCLUDE_DIRS="$toolchain/include" \
    "-DMBEDTLS_LIBRARIES=$toolchain/lib/libmbedtls.a;$toolchain/lib/libmbedx509.a;$toolchain/lib/libmbedcrypto.a" \
    -DCURL_USE_LIBPSL=OFF -DUSE_LIBSSH2=OFF -DCURL_DISABLE_LDAP=ON -DCURL_DISABLE_LDAPS=ON \
    -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DUSE_NGHTTP2=OFF -DENABLE_ARES=OFF

fetch libarchive-3.7.7.tar.gz https://github.com/libarchive/libarchive/releases/download/v3.7.7/libarchive-3.7.7.tar.gz
extract libarchive-3.7.7 libarchive-3.7.7.tar.gz
sed -i 's/CHECK_LIBRARY_EXISTS(md "MD5Init" "" LIBMD_FOUND)/SET(LIBMD_FOUND FALSE)/' libarchive-3.7.7/CMakeLists.txt
for pair in locale_charset:HAVE_LOCALE_CHARSET arc4random_buf:HAVE_ARC4RANDOM_BUF chflags:HAVE_CHFLAGS \
    fchflags:HAVE_FCHFLAGS getvfsbyname:HAVE_GETVFSBYNAME lchflags:HAVE_LCHFLAGS \
    readpassphrase:HAVE_READPASSPHRASE strncpy_s:HAVE_STRNCPY_S _fseeki64:HAVE__FSEEKI64 \
    _get_timezone:HAVE__GET_TIMEZONE; do
    sed -i "s/CHECK_FUNCTION_EXISTS_GLIBC(${pair%%:*} ${pair#*:})/SET(${pair#*:} FALSE)/" libarchive-3.7.7/CMakeLists.txt
done
install_port libarchive-3.7.7 libarchive -DENABLE_TEST=OFF -DENABLE_TAR=OFF -DENABLE_CPIO=OFF \
    -DENABLE_CAT=OFF -DENABLE_OPENSSL=OFF -DENABLE_XML2=OFF -DENABLE_EXPAT=OFF -DENABLE_ICONV=OFF \
    -DENABLE_ACL=OFF -DENABLE_ATTR=OFF -DENABLE_AUDIT=OFF -DENABLE_LZ4=OFF -DENABLE_NETTLE=OFF \
    -DENABLE_MBEDTLS=OFF

test -f "$toolchain/lib/libz.a" -a -f "$toolchain/lib/liblzma.a" -a -f "$toolchain/lib/libbz2.a" \
    -a -f "$toolchain/lib/libzstd.a" -a -f "$toolchain/lib/libmbedtls.a" -a -f "$toolchain/lib/libcurl.a" \
    -a -f "$toolchain/lib/libSDL2.a" -a -f "$toolchain/lib/libarchive.a" \
    || { echo "error: not every port installed its static library" >&2; exit 1; }

mkdir -p "$work"
printf '%s\n' "$version" > "$toolchain/.ports-stamp"
echo "PS4 ports installed into $toolchain ($version)"
