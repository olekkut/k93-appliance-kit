#!/usr/bin/env bash
# K93ApplianceKit v1.0.0 - Reproducible Optional armv7-apple-ios8.0 Static Library Recipes
#
# Builds optional third-party libraries into $OPT_PREFIX/<lib>/{include,lib} for
# Apple iPad 2 (armv7, iOS 8.4.1). All heavy network/compile work should be run
# under `flock /tmp/k93-kit-build.lock`.
#
# Recipes supported:
#   zstd          - Facebook Zstandard (pure C99 direct compile, no cmake needed)
#   libssh        - libssh 0.12.x with Mbed TLS 3.6.8 backend (requires cmake)
#   libcurl       - libcurl static client with Mbed TLS 3.6.8 (autotools/configure)
#   libsodium     - libsodium modern crypto static armv7 (autotools/configure)
#   libjpeg-turbo - libjpeg-turbo with ARMv7 NEON SIMD (requires cmake)
#   pocketpy      - PocketPy v2 amalgamated C11 Python interpreter (no cmake)
#   picoc         - PicoC pure C99 embedded C interpreter (no cmake)
#   wasm3         - Wasm3 pure C99 WebAssembly interpreter (no cmake)
#   tinysoundfont - TinySoundFont single-header C99 SF2 synthesizer (header-only)

set -euo pipefail

SDK="${SDK:-$HOME/k93a-private/tools/ios-sdks/iPhoneOS9.3.sdk}"
DARWIN_TOOLS="${DARWIN_TOOLS:-$HOME/k93a-private/tools/ios-sdks/darwin-tools/linux/iphone}"
MBEDTLS_DIR="${MBEDTLS_DIR:-$HOME/k93a-private/tools/ios-libs/mbedtls}"
OPT_PREFIX="${OPT_PREFIX:-$HOME/k93a-private/tools/ios-libs}"
WORK_DIR="${WORK_DIR:-/tmp/k93-opt-libs-build}"

CC_BIN="${CC:-clang}"
AR_BIN="$DARWIN_TOOLS/bin/ar"
RANLIB_BIN="$DARWIN_TOOLS/bin/ranlib"
LD_BIN="$DARWIN_TOOLS/bin/ld"
export LD_LIBRARY_PATH="$DARWIN_TOOLS/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

TARGET_FLAGS="-target armv7-apple-ios8.0 -arch armv7 -miphoneos-version-min=8.0 -isysroot $SDK"
COMMON_CFLAGS="$TARGET_FLAGS -Os -fvisibility=hidden"

# Pinned upstream release versions
ZSTD_VER="1.5.6"
LIBSSH_VER="0.12.0"
CURL_VER="8.12.1"
SODIUM_VER="1.0.20"
JPEG_TURBO_VER="3.1.0"
POCKETPY_VER="v2.0.7"
PICOC_COMMIT="master"
WASM3_VER="v0.5.0"
TSF_COMMIT="master"

DRY_RUN=0

usage() {
    cat << 'EOF'
Usage: build_optional_libs.sh [--list] [--dry-run] <recipe> [recipe...]

Recipes:
  zstd            Facebook Zstandard C99 static library (direct clang)
  libssh          libssh 0.12.x WITH_MBEDTLS=ON (requires host cmake)
  libcurl         libcurl static with Mbed TLS 3.6.8 (configure/make)
  libsodium       libsodium static armv7 (configure/make)
  libjpeg-turbo   libjpeg-turbo static armv7 NEON (requires host cmake)
  pocketpy        PocketPy v2 amalgamated C11 interpreter (direct clang)
  picoc           PicoC pure C99 interpreter (direct clang)
  wasm3           Wasm3 pure C99 WebAssembly interpreter (direct clang)
  tinysoundfont   TinySoundFont single-header C99 SF2 synth (header-only)

Environment overrides:
  SDK, DARWIN_TOOLS, MBEDTLS_DIR, OPT_PREFIX, WORK_DIR
EOF
}

run_cmd() {
    if [ "$DRY_RUN" -eq 1 ]; then
        printf "[dry-run] %s\n" "$*"
    else
        eval "$@"
    fi
}

require_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "ERROR: recipe '$2' requires host tool '$1' (not currently installed)." >&2
        echo "Install '$1' on the build host and re-run this recipe." >&2
        return 1
    fi
}

write_ios_cmake_toolchain() {
    local tc_file="$1"
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run] Write CMake iOS 8.0 armv7 toolchain file -> $tc_file"
        return 0
    fi
    cat > "$tc_file" << EOF
set(CMAKE_SYSTEM_NAME Darwin)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_C_COMPILER "$CC_BIN")
set(CMAKE_CXX_COMPILER "clang++")
set(CMAKE_AR "$AR_BIN")
set(CMAKE_RANLIB "$RANLIB_BIN")
set(CMAKE_LINKER "$LD_BIN")
set(CMAKE_OSX_SYSROOT "$SDK")
set(CMAKE_OSX_ARCHITECTURES "armv7")
set(CMAKE_C_FLAGS_INIT "$COMMON_CFLAGS")
set(CMAKE_CXX_FLAGS_INIT "$COMMON_CFLAGS -stdlib=libc++")
set(CMAKE_EXE_LINKER_FLAGS_INIT "$TARGET_FLAGS -fuse-ld=$LD_BIN")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH "$SDK" "$MBEDTLS_DIR" "$OPT_PREFIX")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
EOF
}

build_zstd() {
    local dst="$OPT_PREFIX/zstd"
    local src="$WORK_DIR/zstd-$ZSTD_VER"
    echo "=== Building libzstd $ZSTD_VER (armv7-apple-ios8.0, pure C99 direct compile) ==="
    run_cmd "mkdir -p '$WORK_DIR' '$dst/include' '$dst/lib'"
    run_cmd "curl -fsSL 'https://github.com/facebook/zstd/releases/download/v${ZSTD_VER}/zstd-${ZSTD_VER}.tar.gz' -o '$WORK_DIR/zstd.tar.gz'"
    run_cmd "tar -xzf '$WORK_DIR/zstd.tar.gz' -C '$WORK_DIR'"
    run_cmd "mkdir -p '$src/build_armv7'"
    run_cmd "for f in '$src'/lib/common/*.c '$src'/lib/compress/*.c '$src'/lib/decompress/*.c; do
        b=\$(basename \"\$f\" .c);
        $CC_BIN $COMMON_CFLAGS -std=c99 -DZSTD_DISABLE_ASM -I'$src/lib' -I'$src/lib/common' -c \"\$f\" -o '$src/build_armv7/'\"\$b.o\";
    done"
    run_cmd "'$AR_BIN' rcs '$dst/lib/libzstd.a' '$src'/build_armv7/*.o"
    run_cmd "'$RANLIB_BIN' '$dst/lib/libzstd.a'"
    run_cmd "cp -f '$src/lib/zstd.h' '$src/lib/zdict.h' '$src/lib/zstd_errors.h' '$dst/include/'"
    echo "Installed libzstd -> $dst"
}

build_libssh() {
    require_cmd cmake libssh || [ "$DRY_RUN" -eq 1 ]
    local dst="$OPT_PREFIX/libssh"
    local src="$WORK_DIR/libssh-$LIBSSH_VER"
    local tc="$WORK_DIR/ios-armv7.cmake"
    echo "=== Building libssh $LIBSSH_VER (armv7-apple-ios8.0, WITH_MBEDTLS=ON) ==="
    run_cmd "mkdir -p '$WORK_DIR' '$dst'"
    write_ios_cmake_toolchain "$tc"
    run_cmd "curl -fsSL 'https://www.libssh.org/files/0.12/libssh-${LIBSSH_VER}.tar.xz' -o '$WORK_DIR/libssh.tar.xz'"
    run_cmd "tar -xJf '$WORK_DIR/libssh.tar.xz' -C '$WORK_DIR'"
    run_cmd "cmake -S '$src' -B '$src/build_armv7' \
        -DCMAKE_TOOLCHAIN_FILE='$tc' \
        -DCMAKE_INSTALL_PREFIX='$dst' \
        -DBUILD_SHARED_LIBS=OFF \
        -DWITH_MBEDTLS=ON \
        -DMBEDTLS_INCLUDE_DIR='$MBEDTLS_DIR/include' \
        -DMBEDTLS_CRYPTO_LIBRARY='$MBEDTLS_DIR/lib/libmbedcrypto.a' \
        -DMBEDTLS_X509_LIBRARY='$MBEDTLS_DIR/lib/libmbedx509.a' \
        -DMBEDTLS_SSL_LIBRARY='$MBEDTLS_DIR/lib/libmbedtls.a' \
        -DWITH_ZLIB=ON \
        -DWITH_SFTP=ON \
        -DWITH_SERVER=OFF \
        -DWITH_GSSAPI=OFF \
        -DWITH_EXAMPLES=OFF \
        -DUNIT_TESTING=OFF"
    run_cmd "cmake --build '$src/build_armv7' -j2"
    run_cmd "cmake --install '$src/build_armv7'"
    echo "Installed libssh -> $dst"
}

build_libcurl() {
    local dst="$OPT_PREFIX/libcurl"
    local src="$WORK_DIR/curl-$CURL_VER"
    echo "=== Building libcurl $CURL_VER (armv7-apple-ios8.0, Mbed TLS 3.6.8) ==="
    run_cmd "mkdir -p '$WORK_DIR' '$dst'"
    run_cmd "curl -fsSL 'https://curl.se/download/curl-${CURL_VER}.tar.gz' -o '$WORK_DIR/curl.tar.gz'"
    run_cmd "tar -xzf '$WORK_DIR/curl.tar.gz' -C '$WORK_DIR'"
    run_cmd "(cd '$src' && \
        CC='$CC_BIN' AR='$AR_BIN' RANLIB='$RANLIB_BIN' \
        CFLAGS='$COMMON_CFLAGS -I$MBEDTLS_DIR/include' \
        LDFLAGS='$TARGET_FLAGS -fuse-ld=$LD_BIN -L$MBEDTLS_DIR/lib' \
        LIBS='-lmbedtls -lmbedx509 -lmbedcrypto' \
        ./configure \
            --host=arm-apple-darwin \
            --prefix='$dst' \
            --enable-static --disable-shared \
            --with-mbedtls='$MBEDTLS_DIR' \
            --without-libpsl --without-libidn2 --without-nghttp2 \
            --without-zstd --without-brotli \
            --disable-ldap --disable-ldaps --disable-manual --disable-docs && \
        make -j2 && make install)"
    echo "Installed libcurl -> $dst"
}

build_libsodium() {
    local dst="$OPT_PREFIX/libsodium"
    local src="$WORK_DIR/libsodium-$SODIUM_VER"
    echo "=== Building libsodium $SODIUM_VER (armv7-apple-ios8.0) ==="
    run_cmd "mkdir -p '$WORK_DIR' '$dst'"
    run_cmd "curl -fsSL 'https://download.libsodium.org/libsodium/releases/libsodium-${SODIUM_VER}.tar.gz' -o '$WORK_DIR/libsodium.tar.gz'"
    run_cmd "tar -xzf '$WORK_DIR/libsodium.tar.gz' -C '$WORK_DIR'"
    run_cmd "(cd '$src' && \
        CC='$CC_BIN' AR='$AR_BIN' RANLIB='$RANLIB_BIN' \
        CFLAGS='$COMMON_CFLAGS' \
        LDFLAGS='$TARGET_FLAGS -fuse-ld=$LD_BIN' \
        ./configure \
            --host=arm-apple-darwin \
            --prefix='$dst' \
            --enable-static --disable-shared --enable-minimal && \
        make -j2 && make install)"
    echo "Installed libsodium -> $dst"
}

build_libjpeg_turbo() {
    require_cmd cmake libjpeg-turbo || [ "$DRY_RUN" -eq 1 ]
    local dst="$OPT_PREFIX/libjpeg-turbo"
    local src="$WORK_DIR/libjpeg-turbo-$JPEG_TURBO_VER"
    local tc="$WORK_DIR/ios-armv7.cmake"
    echo "=== Building libjpeg-turbo $JPEG_TURBO_VER (armv7-apple-ios8.0, NEON SIMD) ==="
    run_cmd "mkdir -p '$WORK_DIR' '$dst'"
    write_ios_cmake_toolchain "$tc"
    run_cmd "curl -fsSL 'https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/${JPEG_TURBO_VER}/libjpeg-turbo-${JPEG_TURBO_VER}.tar.gz' -o '$WORK_DIR/libjpeg-turbo.tar.gz'"
    run_cmd "tar -xzf '$WORK_DIR/libjpeg-turbo.tar.gz' -C '$WORK_DIR'"
    run_cmd "cmake -S '$src' -B '$src/build_armv7' \
        -DCMAKE_TOOLCHAIN_FILE='$tc' \
        -DCMAKE_INSTALL_PREFIX='$dst' \
        -DENABLE_SHARED=OFF -DENABLE_STATIC=ON \
        -DWITH_TURBOJPEG=ON -DWITH_SIMD=ON"
    run_cmd "cmake --build '$src/build_armv7' -j2"
    run_cmd "cmake --install '$src/build_armv7'"
    echo "Installed libjpeg-turbo -> $dst"
}

build_pocketpy() {
    local dst="$OPT_PREFIX/pocketpy"
    local src="$WORK_DIR/pocketpy"
    echo "=== Building PocketPy $POCKETPY_VER (armv7-apple-ios8.0, C11 amalgamation) ==="
    run_cmd "mkdir -p '$src' '$dst/include' '$dst/lib'"
    run_cmd "curl -fsSL 'https://github.com/pocketpy/pocketpy/releases/download/${POCKETPY_VER}/pocketpy.h' -o '$dst/include/pocketpy.h'"
    run_cmd "curl -fsSL 'https://github.com/pocketpy/pocketpy/releases/download/${POCKETPY_VER}/pocketpy.c' -o '$src/pocketpy.c'"
    run_cmd "$CC_BIN $COMMON_CFLAGS -std=c11 -I'$dst/include' -c '$src/pocketpy.c' -o '$src/pocketpy.o'"
    run_cmd "'$AR_BIN' rcs '$dst/lib/libpocketpy.a' '$src/pocketpy.o'"
    run_cmd "'$RANLIB_BIN' '$dst/lib/libpocketpy.a'"
    echo "Installed PocketPy -> $dst"
}

build_picoc() {
    local dst="$OPT_PREFIX/picoc"
    local src="$WORK_DIR/picoc"
    echo "=== Building PicoC (armv7-apple-ios8.0, pure C99 direct compile) ==="
    run_cmd "mkdir -p '$WORK_DIR' '$dst/include' '$dst/lib'"
    run_cmd "rm -rf '$src' && git clone --depth 1 --branch '$PICOC_COMMIT' https://gitlab.com/zsaleeba/picoc.git '$src'"
    run_cmd "mkdir -p '$src/build_armv7'"
    run_cmd "for f in table.c lex.c parse.c expression.c heap.c type.c variable.c clibrary.c platform.c include.c debug.c platform/platform_unix.c platform/library_unix.c cstdlib/stdio.c cstdlib/math.c cstdlib/string.c cstdlib/stdlib.c cstdlib/time.c cstdlib/errno.c cstdlib/ctype.c cstdlib/stdbool.c cstdlib/unistd.c; do
        b=\$(echo \"\$f\" | tr '/.' '__');
        $CC_BIN $COMMON_CFLAGS -std=c99 -DUNIX_HOST -DNO_FP=0 -I'$src' -c '$src/'\"\$f\" -o '$src/build_armv7/'\"\$b.o\";
    done"
    run_cmd "'$AR_BIN' rcs '$dst/lib/libpicoc.a' '$src'/build_armv7/*.o"
    run_cmd "'$RANLIB_BIN' '$dst/lib/libpicoc.a'"
    run_cmd "cp -f '$src/picoc.h' '$src/interpreter.h' '$src/platform.h' '$dst/include/'"
    echo "Installed PicoC -> $dst"
}

build_wasm3() {
    local dst="$OPT_PREFIX/wasm3"
    local src="$WORK_DIR/wasm3-${WASM3_VER#v}"
    echo "=== Building Wasm3 $WASM3_VER (armv7-apple-ios8.0, pure C99 direct compile) ==="
    run_cmd "mkdir -p '$WORK_DIR' '$dst/include' '$dst/lib'"
    run_cmd "curl -fsSL 'https://github.com/wasm3/wasm3/archive/refs/tags/${WASM3_VER}.tar.gz' -o '$WORK_DIR/wasm3.tar.gz'"
    run_cmd "tar -xzf '$WORK_DIR/wasm3.tar.gz' -C '$WORK_DIR'"
    run_cmd "mkdir -p '$src/build_armv7'"
    run_cmd "for f in '$src'/source/*.c; do
        b=\$(basename \"\$f\" .c);
        $CC_BIN $COMMON_CFLAGS -std=c99 -Dd_m3HasWASI=0 -I'$src/source' -c \"\$f\" -o '$src/build_armv7/'\"\$b.o\";
    done"
    run_cmd "'$AR_BIN' rcs '$dst/lib/libwasm3.a' '$src'/build_armv7/*.o"
    run_cmd "'$RANLIB_BIN' '$dst/lib/libwasm3.a'"
    run_cmd "cp -f '$src/source/wasm3.h' '$src/source/m3_config.h' '$src/source/m3_config_platforms.h' '$dst/include/'"
    echo "Installed Wasm3 -> $dst"
}

build_tinysoundfont() {
    local dst="$OPT_PREFIX/tinysoundfont"
    echo "=== Installing TinySoundFont (header-only pure C99) ==="
    run_cmd "mkdir -p '$dst/include'"
    run_cmd "curl -fsSL 'https://raw.githubusercontent.com/schellingb/TinySoundFont/${TSF_COMMIT}/tsf.h' -o '$dst/include/tsf.h'"
    run_cmd "curl -fsSL 'https://raw.githubusercontent.com/schellingb/TinySoundFont/${TSF_COMMIT}/tml.h' -o '$dst/include/tml.h'"
    run_cmd "curl -fsSL 'https://raw.githubusercontent.com/schellingb/TinySoundFont/${TSF_COMMIT}/LICENSE' -o '$dst/LICENSE'"
    echo "Installed TinySoundFont -> $dst"
}

if [ $# -eq 0 ]; then
    usage
    exit 0
fi

TARGETS=()
while [ $# -gt 0 ]; do
    case "$1" in
        -h|--help)
            usage
            exit 0
            ;;
        --list)
            printf "zstd\nlibssh\nlibcurl\nlibsodium\nlibjpeg-turbo\npocketpy\npicoc\nwasm3\ntinysoundfont\n"
            exit 0
            ;;
        --dry-run)
            DRY_RUN=1
            ;;
        *)
            TARGETS+=("$1")
            ;;
    esac
    shift
done

if [ "${#TARGETS[@]}" -eq 0 ]; then
    usage
    exit 0
fi

for target in "${TARGETS[@]}"; do
    case "$target" in
        zstd|libzstd)          build_zstd ;;
        libssh)                build_libssh ;;
        libcurl|curl)          build_libcurl ;;
        libsodium|sodium)      build_libsodium ;;
        libjpeg-turbo|jpeg)    build_libjpeg_turbo ;;
        pocketpy)              build_pocketpy ;;
        picoc)                 build_picoc ;;
        wasm3)                 build_wasm3 ;;
        tinysoundfont|tsf)     build_tinysoundfont ;;
        *)
            echo "ERROR: Unknown recipe '$target'. Run --list to see valid recipes." >&2
            exit 1
            ;;
    esac
done
