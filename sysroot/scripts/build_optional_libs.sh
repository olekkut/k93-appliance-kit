#!/usr/bin/env bash
# K93ApplianceKit v2.0.0 - Reproducible Optional armv7-apple-ios8.0 Static Library Recipes
#
# Builds & smoke-tests optional third-party libraries into $OPT_PREFIX/<lib>/{include,lib}
# for Apple iPad 2 (armv7, iOS 8.4.1). All compiler/archiver/linker invocations are
# serialized under `flock /tmp/k93-kit-build.lock` (deadlock-safe) with -j2 max.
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
OPT_PREFIX="${OPT_PREFIX:-${K93_OPT_LIBS_DIR:-$HOME/k93a-private/tools/ios-libs}}"
WORK_DIR_EXPLICIT="${WORK_DIR:-}"
WORK_DIR="$WORK_DIR_EXPLICIT"
LOCK_FILE="${K93_LOCK_FILE:-/tmp/k93-kit-build.lock}"

CC_BIN="${CC:-clang}"
AR_BIN="$DARWIN_TOOLS/bin/ar"
RANLIB_BIN="$DARWIN_TOOLS/bin/ranlib"
LD_BIN="$DARWIN_TOOLS/bin/ld"
LIPO_BIN="$DARWIN_TOOLS/bin/lipo"
NM_BIN="$DARWIN_TOOLS/bin/nm"
OTOOL_BIN="$DARWIN_TOOLS/bin/otool"
DARWIN_LD_PATH="$DARWIN_TOOLS/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

TARGET_FLAGS=(-target armv7-apple-ios8.0 -arch armv7 -miphoneos-version-min=8.0 -isysroot "$SDK")
COMMON_CFLAGS=("${TARGET_FLAGS[@]}" -Os -fvisibility=hidden)
TARGET_FLAGS_STR="-target armv7-apple-ios8.0 -arch armv7 -miphoneos-version-min=8.0 -isysroot $SDK"
COMMON_CFLAGS_STR="$TARGET_FLAGS_STR -Os -fvisibility=hidden"

# Pinned upstream release versions
ZSTD_VER="1.5.6"
LIBSSH_VER="0.12.0"
CURL_VER="8.12.1"
SODIUM_VER="1.0.20"
JPEG_TURBO_VER="3.1.0"
POCKETPY_VER="v2.2.1"
PICOC_COMMIT="master"
WASM3_VER="v0.5.0"
TSF_COMMIT="master"

ALL_RECIPES=(zstd libssh libcurl libsodium libjpeg-turbo pocketpy picoc wasm3 tinysoundfont)

DRY_RUN=0
DO_SMOKE=0
_TEMP_WORK_DIR=""
_TEMP_SMOKE_DIR=""

cleanup_temps() {
    if [ -n "$_TEMP_SMOKE_DIR" ] && [ -d "$_TEMP_SMOKE_DIR" ]; then
        rm -rf "$_TEMP_SMOKE_DIR"
    fi
    if [ -n "$_TEMP_WORK_DIR" ] && [ -d "$_TEMP_WORK_DIR" ]; then
        rm -rf "$_TEMP_WORK_DIR"
    fi
}
trap cleanup_temps EXIT

usage() {
    cat << 'EOF'
Usage: build_optional_libs.sh [options] <recipe> [recipe...]

Options:
  --list           Print supported recipe names and exit
  --status         Inspect installed optional armv7 libraries under OPT_PREFIX
  --dry-run        Print commands without downloading or compiling
  --smoke-test     Run armv7-apple-ios8.0 compile/link/ABI smoke tests on target
                   recipes (or pass 'installed' to test all installed libs)
  -h, --help       Show this help message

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
  SDK, DARWIN_TOOLS, MBEDTLS_DIR, OPT_PREFIX (or K93_OPT_LIBS_DIR), WORK_DIR, K93_LOCK_FILE
EOF
}

is_lock_held() {
    [ -e "$LOCK_FILE" ] || return 1
    local ino pid
    ino=$(stat -c %i "$LOCK_FILE" 2>/dev/null) || return 1
    pid=$$
    while [ -n "$pid" ] && [ "$pid" -gt 1 ] 2>/dev/null; do
        if awk -v p="$pid" -v i="$ino" '$1 ~ /^[0-9]+:/ && $2 == "FLOCK" && $5 == p && $6 ~ (":" i "$") { found=1 } END { exit !found }' /proc/locks 2>/dev/null; then
            return 0
        fi
        pid=$(awk '/^PPid:/ { print $2 }' "/proc/$pid/status" 2>/dev/null || true)
    done
    return 1
}

darwin_exec() {
    LD_LIBRARY_PATH="$DARWIN_LD_PATH" "$@"
}

run_cmd() {
    if [ "$DRY_RUN" -eq 1 ]; then
        printf "[dry-run]"
        printf " %q" "$@"
        printf "\n"
    else
        "$@"
    fi
}

with_build_lock() {
    if [ "$DRY_RUN" -eq 1 ]; then
        "$@"
        return $?
    fi
    if command -v flock >/dev/null 2>&1 && ! is_lock_held; then
        (
            flock 9
            "$@"
        ) 9>"$LOCK_FILE"
    else
        "$@"
    fi
}

run_locked_cmd() {
    if [ "$DRY_RUN" -eq 1 ]; then
        printf "[dry-run/flock]"
        printf " %q" "$@"
        printf "\n"
    else
        with_build_lock "$@"
    fi
}

require_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        if [ "$DRY_RUN" -eq 1 ]; then
            echo "[dry-run/note] recipe '$2' requires host tool '$1' (not installed on this host)."
            return 0
        fi
        echo "ERROR: recipe '$2' requires host tool '$1' (not currently installed)." >&2
        echo "Install '$1' on the build host and re-run this recipe." >&2
        return 1
    fi
}

require_mbedtls() {
    local recipe="$1"
    if [ ! -f "$MBEDTLS_DIR/lib/libmbedtls.a" ] || [ ! -f "$MBEDTLS_DIR/include/mbedtls/ssl.h" ]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            echo "[dry-run/note] recipe '$recipe' requires Mbed TLS at '$MBEDTLS_DIR'."
            return 0
        fi
        echo "ERROR: recipe '$recipe' requires Mbed TLS armv7 static libs under '$MBEDTLS_DIR'." >&2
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
set(CMAKE_C_FLAGS_INIT "$COMMON_CFLAGS_STR")
set(CMAKE_CXX_FLAGS_INIT "$COMMON_CFLAGS_STR -stdlib=libc++")
set(CMAKE_EXE_LINKER_FLAGS_INIT "$TARGET_FLAGS_STR -fuse-ld=$LD_BIN")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH "$SDK" "$MBEDTLS_DIR" "$OPT_PREFIX")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
EOF
}

_compile_zstd_locked() {
    local src="$1"
    local dst="$2"
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run/flock] Compile zstd C99 sources ($src/lib/{common,compress,decompress}/*.c) -> $dst/lib/libzstd.a"
        return 0
    fi
    local objs=()
    local f rel b obj
    for f in "$src"/lib/common/*.c "$src"/lib/compress/*.c "$src"/lib/decompress/*.c; do
        rel="${f#"$src"/lib/}"
        b=$(printf '%s' "$rel" | tr '/.' '__')
        obj="$src/build_armv7/${b}.o"
        darwin_exec "$CC_BIN" "${COMMON_CFLAGS[@]}" -std=c99 -DZSTD_DISABLE_ASM \
            -I"$src/lib" -I"$src/lib/common" -c "$f" -o "$obj"
        objs+=("$obj")
    done
    rm -f "$dst/lib/libzstd.a"
    darwin_exec "$AR_BIN" rcs "$dst/lib/libzstd.a" "${objs[@]}"
    darwin_exec "$RANLIB_BIN" "$dst/lib/libzstd.a"
}

build_zstd() {
    local dst="$OPT_PREFIX/zstd"
    local src="$WORK_DIR/zstd-$ZSTD_VER"
    echo "=== Building libzstd $ZSTD_VER (armv7-apple-ios8.0, pure C99 direct compile) ==="
    run_cmd mkdir -p "$WORK_DIR" "$dst/include" "$dst/lib"
    run_cmd curl -fsSL "https://github.com/facebook/zstd/releases/download/v${ZSTD_VER}/zstd-${ZSTD_VER}.tar.gz" -o "$WORK_DIR/zstd.tar.gz"
    run_cmd rm -rf "$src"
    run_cmd tar -xzf "$WORK_DIR/zstd.tar.gz" -C "$WORK_DIR"
    run_cmd mkdir -p "$src/build_armv7"
    with_build_lock _compile_zstd_locked "$src" "$dst"
    run_cmd cp -f "$src/lib/zstd.h" "$src/lib/zdict.h" "$src/lib/zstd_errors.h" "$dst/include/"
    echo "Installed libzstd -> $dst"
}

_cmake_build_libssh_locked() {
    local src="$1"
    local dst="$2"
    local tc="$3"
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" cmake -S "$src" -B "$src/build_armv7" \
        -DCMAKE_TOOLCHAIN_FILE="$tc" \
        -DCMAKE_INSTALL_PREFIX="$dst" \
        -DBUILD_SHARED_LIBS=OFF \
        -DWITH_MBEDTLS=ON \
        -DMBEDTLS_INCLUDE_DIR="$MBEDTLS_DIR/include" \
        -DMBEDTLS_CRYPTO_LIBRARY="$MBEDTLS_DIR/lib/libmbedcrypto.a" \
        -DMBEDTLS_X509_LIBRARY="$MBEDTLS_DIR/lib/libmbedx509.a" \
        -DMBEDTLS_SSL_LIBRARY="$MBEDTLS_DIR/lib/libmbedtls.a" \
        -DWITH_ZLIB=ON \
        -DWITH_SFTP=ON \
        -DWITH_SERVER=OFF \
        -DWITH_GSSAPI=OFF \
        -DWITH_EXAMPLES=OFF \
        -DUNIT_TESTING=OFF
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" cmake --build "$src/build_armv7" -j2
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" cmake --install "$src/build_armv7"
}

build_libssh() {
    require_cmd cmake libssh
    require_mbedtls libssh
    local dst="$OPT_PREFIX/libssh"
    local src="$WORK_DIR/libssh-$LIBSSH_VER"
    local tc="$WORK_DIR/ios-armv7.cmake"
    echo "=== Building libssh $LIBSSH_VER (armv7-apple-ios8.0, WITH_MBEDTLS=ON) ==="
    run_cmd mkdir -p "$WORK_DIR" "$dst"
    write_ios_cmake_toolchain "$tc"
    run_cmd curl -fsSL "https://www.libssh.org/files/0.12/libssh-${LIBSSH_VER}.tar.xz" -o "$WORK_DIR/libssh.tar.xz"
    run_cmd rm -rf "$src"
    run_cmd tar -xJf "$WORK_DIR/libssh.tar.xz" -C "$WORK_DIR"
    with_build_lock _cmake_build_libssh_locked "$src" "$dst" "$tc"
    echo "Installed libssh -> $dst"
}

_configure_build_libcurl_locked() {
    local src="$1"
    local dst="$2"
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run/flock] (cd $src && ./configure --host=arm-apple-darwin --prefix=$dst --with-mbedtls=$MBEDTLS_DIR && make -j2 && make install)"
        return 0
    fi
    (
        cd "$src"
        LD_LIBRARY_PATH="$DARWIN_LD_PATH" \
        CC="$CC_BIN" AR="$AR_BIN" RANLIB="$RANLIB_BIN" \
        CFLAGS="$COMMON_CFLAGS_STR -I$MBEDTLS_DIR/include" \
        LDFLAGS="$TARGET_FLAGS_STR -fuse-ld=$LD_BIN -L$MBEDTLS_DIR/lib" \
        LIBS="-lmbedtls -lmbedx509 -lmbedcrypto" \
        ac_cv_func_clock_gettime=no ac_cv_func_getentropy=no \
        ./configure \
            --host=arm-apple-darwin \
            --prefix="$dst" \
            --enable-static --disable-shared \
            --with-mbedtls="$MBEDTLS_DIR" \
            --without-libpsl --without-libidn2 --without-nghttp2 \
            --without-zstd --without-brotli \
            --disable-ldap --disable-ldaps --disable-manual --disable-docs
        LD_LIBRARY_PATH="$DARWIN_LD_PATH" make -j2
        LD_LIBRARY_PATH="$DARWIN_LD_PATH" make install
    )
}

build_libcurl() {
    require_mbedtls libcurl
    local dst="$OPT_PREFIX/libcurl"
    local src="$WORK_DIR/curl-$CURL_VER"
    echo "=== Building libcurl $CURL_VER (armv7-apple-ios8.0, Mbed TLS 3.6.8) ==="
    run_cmd mkdir -p "$WORK_DIR" "$dst"
    run_cmd curl -fsSL "https://curl.se/download/curl-${CURL_VER}.tar.gz" -o "$WORK_DIR/curl.tar.gz"
    run_cmd rm -rf "$src"
    run_cmd tar -xzf "$WORK_DIR/curl.tar.gz" -C "$WORK_DIR"
    with_build_lock _configure_build_libcurl_locked "$src" "$dst"
    echo "Installed libcurl -> $dst"
}

_configure_build_libsodium_locked() {
    local src="$1"
    local dst="$2"
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run/flock] (cd $src && ./configure --host=arm-apple-darwin --prefix=$dst --enable-static --disable-shared --enable-minimal && make -j2 && make install)"
        return 0
    fi
    (
        cd "$src"
        LD_LIBRARY_PATH="$DARWIN_LD_PATH" \
        CC="$CC_BIN" AR="$AR_BIN" RANLIB="$RANLIB_BIN" \
        CFLAGS="$COMMON_CFLAGS_STR" \
        LDFLAGS="$TARGET_FLAGS_STR -fuse-ld=$LD_BIN" \
        ac_cv_func_getentropy=no ac_cv_func_clock_gettime=no \
        ./configure \
            --host=arm-apple-darwin \
            --prefix="$dst" \
            --enable-static --disable-shared --enable-minimal
        LD_LIBRARY_PATH="$DARWIN_LD_PATH" make -j2
        LD_LIBRARY_PATH="$DARWIN_LD_PATH" make install
    )
}

build_libsodium() {
    local dst="$OPT_PREFIX/libsodium"
    local src="$WORK_DIR/libsodium-$SODIUM_VER"
    echo "=== Building libsodium $SODIUM_VER (armv7-apple-ios8.0, iOS 8 ABI safe) ==="
    run_cmd mkdir -p "$WORK_DIR" "$dst"
    run_cmd curl -fsSL "https://download.libsodium.org/libsodium/releases/libsodium-${SODIUM_VER}.tar.gz" -o "$WORK_DIR/libsodium.tar.gz"
    run_cmd rm -rf "$src"
    run_cmd tar -xzf "$WORK_DIR/libsodium.tar.gz" -C "$WORK_DIR"
    with_build_lock _configure_build_libsodium_locked "$src" "$dst"
    echo "Installed libsodium -> $dst"
}

_cmake_build_libjpeg_turbo_locked() {
    local src="$1"
    local dst="$2"
    local tc="$3"
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" cmake -S "$src" -B "$src/build_armv7" \
        -DCMAKE_TOOLCHAIN_FILE="$tc" \
        -DCMAKE_INSTALL_PREFIX="$dst" \
        -DENABLE_SHARED=OFF -DENABLE_STATIC=ON \
        -DWITH_TURBOJPEG=ON -DWITH_SIMD=ON
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" cmake --build "$src/build_armv7" -j2
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" cmake --install "$src/build_armv7"
}

build_libjpeg_turbo() {
    require_cmd cmake libjpeg-turbo
    local dst="$OPT_PREFIX/libjpeg-turbo"
    local src="$WORK_DIR/libjpeg-turbo-$JPEG_TURBO_VER"
    local tc="$WORK_DIR/ios-armv7.cmake"
    echo "=== Building libjpeg-turbo $JPEG_TURBO_VER (armv7-apple-ios8.0, NEON SIMD) ==="
    run_cmd mkdir -p "$WORK_DIR" "$dst"
    write_ios_cmake_toolchain "$tc"
    run_cmd curl -fsSL "https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/${JPEG_TURBO_VER}/libjpeg-turbo-${JPEG_TURBO_VER}.tar.gz" -o "$WORK_DIR/libjpeg-turbo.tar.gz"
    run_cmd rm -rf "$src"
    run_cmd tar -xzf "$WORK_DIR/libjpeg-turbo.tar.gz" -C "$WORK_DIR"
    with_build_lock _cmake_build_libjpeg_turbo_locked "$src" "$dst" "$tc"
    echo "Installed libjpeg-turbo -> $dst"
}

_compile_pocketpy_locked() {
    local src="$1"
    local dst="$2"
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" \
        "$CC_BIN" "${COMMON_CFLAGS[@]}" -std=c11 \
        -include "$src/ios8_timespec_shim.h" -I"$dst/include" \
        -c "$src/pocketpy.c" -o "$src/pocketpy.o"
    run_cmd rm -f "$dst/lib/libpocketpy.a"
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" "$AR_BIN" rcs "$dst/lib/libpocketpy.a" "$src/pocketpy.o"
    run_locked_cmd env LD_LIBRARY_PATH="$DARWIN_LD_PATH" "$RANLIB_BIN" "$dst/lib/libpocketpy.a"
}

build_pocketpy() {
    local dst="$OPT_PREFIX/pocketpy"
    local src="$WORK_DIR/pocketpy"
    echo "=== Building PocketPy $POCKETPY_VER (armv7-apple-ios8.0, C11 amalgamation) ==="
    run_cmd mkdir -p "$src" "$dst/include" "$dst/lib"
    run_cmd curl -fsSL "https://github.com/pocketpy/pocketpy/releases/download/${POCKETPY_VER}/pocketpy.h" -o "$dst/include/pocketpy.h"
    run_cmd curl -fsSL "https://github.com/pocketpy/pocketpy/releases/download/${POCKETPY_VER}/pocketpy.c" -o "$src/pocketpy.c"
    if [ "$DRY_RUN" -eq 0 ]; then
        cat > "$src/ios8_timespec_shim.h" << 'EOF'
#ifndef K93_IOS8_TIMESPEC_SHIM_H
#define K93_IOS8_TIMESPEC_SHIM_H
#include <sys/time.h>
#include <time.h>
#ifndef TIME_UTC
#define TIME_UTC 1
static inline int timespec_get(struct timespec *ts, int base) {
    if (base != TIME_UTC || !ts) return 0;
    struct timeval tv;
    if (gettimeofday(&tv, 0) != 0) return 0;
    ts->tv_sec = tv.tv_sec;
    ts->tv_nsec = (long)tv.tv_usec * 1000L;
    return base;
}
#endif
#endif
EOF
    fi
    with_build_lock _compile_pocketpy_locked "$src" "$dst"
    echo "Installed PocketPy -> $dst"
}

_compile_picoc_locked() {
    local src="$1"
    local dst="$2"
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run/flock] Compile PicoC C99 sources -> $dst/lib/libpicoc.a"
        return 0
    fi
    local sources=(
        table.c lex.c parse.c expression.c heap.c type.c variable.c
        clibrary.c platform.c include.c debug.c
        platform/platform_unix.c platform/library_unix.c
        cstdlib/stdio.c cstdlib/math.c cstdlib/string.c cstdlib/stdlib.c
        cstdlib/time.c cstdlib/errno.c cstdlib/ctype.c cstdlib/stdbool.c cstdlib/unistd.c
    )
    local objs=()
    local f b obj
    for f in "${sources[@]}"; do
        b=$(printf '%s' "$f" | tr '/.' '__')
        obj="$src/build_armv7/${b}.o"
        darwin_exec "$CC_BIN" "${COMMON_CFLAGS[@]}" -std=c99 -DUNIX_HOST -DNO_FP=0 \
            -I"$src" -c "$src/$f" -o "$obj"
        objs+=("$obj")
    done
    rm -f "$dst/lib/libpicoc.a"
    darwin_exec "$AR_BIN" rcs "$dst/lib/libpicoc.a" "${objs[@]}"
    darwin_exec "$RANLIB_BIN" "$dst/lib/libpicoc.a"
}

build_picoc() {
    local dst="$OPT_PREFIX/picoc"
    local src="$WORK_DIR/picoc"
    echo "=== Building PicoC (armv7-apple-ios8.0, pure C99 direct compile) ==="
    run_cmd mkdir -p "$WORK_DIR" "$dst/include" "$dst/lib"
    run_cmd rm -rf "$src"
    run_cmd git clone --depth 1 --branch "$PICOC_COMMIT" https://gitlab.com/zsaleeba/picoc.git "$src"
    run_cmd mkdir -p "$src/build_armv7"
    with_build_lock _compile_picoc_locked "$src" "$dst"
    run_cmd cp -f "$src/picoc.h" "$src/interpreter.h" "$src/platform.h" "$dst/include/"
    echo "Installed PicoC -> $dst"
}

_compile_wasm3_locked() {
    local src="$1"
    local dst="$2"
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run/flock] Compile Wasm3 C99 sources ($src/source/*.c) -> $dst/lib/libwasm3.a"
        return 0
    fi
    local objs=()
    local f b obj
    for f in "$src"/source/*.c; do
        b=$(basename "$f" .c)
        case "$b" in
            m3_api_wasi|m3_api_uvwasi|m3_api_meta_wasi) continue ;;
        esac
        obj="$src/build_armv7/${b}.o"
        darwin_exec "$CC_BIN" "${COMMON_CFLAGS[@]}" -std=c99 -Dd_m3HasWASI=0 \
            -I"$src/source" -c "$f" -o "$obj"
        objs+=("$obj")
    done
    rm -f "$dst/lib/libwasm3.a"
    darwin_exec "$AR_BIN" rcs "$dst/lib/libwasm3.a" "${objs[@]}"
    darwin_exec "$RANLIB_BIN" "$dst/lib/libwasm3.a"
}

build_wasm3() {
    local dst="$OPT_PREFIX/wasm3"
    local src="$WORK_DIR/wasm3-${WASM3_VER#v}"
    echo "=== Building Wasm3 $WASM3_VER (armv7-apple-ios8.0, pure C99 direct compile) ==="
    run_cmd mkdir -p "$WORK_DIR" "$dst/include" "$dst/lib"
    run_cmd curl -fsSL "https://github.com/wasm3/wasm3/archive/refs/tags/${WASM3_VER}.tar.gz" -o "$WORK_DIR/wasm3.tar.gz"
    run_cmd rm -rf "$src"
    run_cmd tar -xzf "$WORK_DIR/wasm3.tar.gz" -C "$WORK_DIR"
    run_cmd mkdir -p "$src/build_armv7"
    with_build_lock _compile_wasm3_locked "$src" "$dst"
    run_cmd cp -f "$src/source/wasm3.h" "$src/source/wasm3_defs.h" "$src/source/m3_config.h" "$src/source/m3_config_platforms.h" "$dst/include/"
    echo "Installed Wasm3 -> $dst"
}

build_tinysoundfont() {
    local dst="$OPT_PREFIX/tinysoundfont"
    echo "=== Installing TinySoundFont (header-only pure C99) ==="
    run_cmd mkdir -p "$dst/include"
    run_cmd curl -fsSL "https://raw.githubusercontent.com/schellingb/TinySoundFont/${TSF_COMMIT}/tsf.h" -o "$dst/include/tsf.h"
    run_cmd curl -fsSL "https://raw.githubusercontent.com/schellingb/TinySoundFont/${TSF_COMMIT}/tml.h" -o "$dst/include/tml.h"
    run_cmd curl -fsSL "https://raw.githubusercontent.com/schellingb/TinySoundFont/${TSF_COMMIT}/LICENSE" -o "$dst/LICENSE"
    echo "Installed TinySoundFont -> $dst"
}

recipe_artifact_path() {
    case "$1" in
        zstd)          echo "$OPT_PREFIX/zstd/lib/libzstd.a" ;;
        libssh)        echo "$OPT_PREFIX/libssh/lib/libssh.a" ;;
        libcurl)       echo "$OPT_PREFIX/libcurl/lib/libcurl.a" ;;
        libsodium)     echo "$OPT_PREFIX/libsodium/lib/libsodium.a" ;;
        libjpeg-turbo) echo "$OPT_PREFIX/libjpeg-turbo/lib/libturbojpeg.a" ;;
        pocketpy)      echo "$OPT_PREFIX/pocketpy/lib/libpocketpy.a" ;;
        picoc)         echo "$OPT_PREFIX/picoc/lib/libpicoc.a" ;;
        wasm3)         echo "$OPT_PREFIX/wasm3/lib/libwasm3.a" ;;
        tinysoundfont) echo "$OPT_PREFIX/tinysoundfont/include/tsf.h" ;;
        *)             echo "" ;;
    esac
}

print_status() {
    echo "=== K93ApplianceKit Optional armv7 Sysroot Status ==="
    for r in "${ALL_RECIPES[@]}"; do
        local art
        art=$(recipe_artifact_path "$r")
        if [ -f "$art" ]; then
            local sz arch_info lipo_out
            sz=$(du -h "$art" | awk '{print $1}')
            if [[ "$art" == *.a ]]; then
                lipo_out=$(darwin_exec "$LIPO_BIN" -info "$art" 2>/dev/null || true)
                arch_info=$(printf '%s\n' "$lipo_out" | sed 's/.*: //')
                [ -n "$arch_info" ] || arch_info="unknown"
            else
                arch_info="header-only C99"
            fi
            printf "  [INSTALLED] %-15s %-8s (%s)\n" "$r" "$sz" "$arch_info"
        else
            printf "  [absent]    %-15s\n" "$r"
        fi
    done
}

check_ios8_abi_symbols() {
    local bin="$1"
    local label="$2"
    local undef lipo_out otool_out
    undef=$(darwin_exec "$NM_BIN" -u "$bin" 2>/dev/null || true)
    for bad in _getentropy _clock_gettime _os_unfair_lock_lock _os_unfair_lock_unlock; do
        if printf '%s\n' "$undef" | grep -qE "(^|[[:space:]])${bad}$"; then
            echo "[FAIL] $label: forbidden iOS 10+ undefined symbol $bad" >&2
            return 1
        fi
    done
    lipo_out=$(darwin_exec "$LIPO_BIN" -info "$bin" 2>/dev/null || true)
    if ! printf '%s\n' "$lipo_out" | grep -q "armv7"; then
        echo "[FAIL] $label: linked binary is not armv7" >&2
        return 1
    fi
    otool_out=$(darwin_exec "$OTOOL_BIN" -l "$bin" 2>/dev/null || true)
    if ! printf '%s\n' "$otool_out" | grep -A3 LC_VERSION_MIN_IPHONEOS | grep -q "version 8\."; then
        echo "[FAIL] $label: min iOS deployment version is not 8.x" >&2
        return 1
    fi
    return 0
}

_compile_smoke_locked() {
    local tmpd="$1"
    local cstd="$2"
    shift 2
    local inc_flags=()
    local lib_flags=()
    local in_libs=0
    local arg
    for arg in "$@"; do
        if [ "$arg" = "--LIBS--" ]; then
            in_libs=1
            continue
        fi
        if [ "$in_libs" -eq 0 ]; then
            inc_flags+=("$arg")
        else
            lib_flags+=("$arg")
        fi
    done
    darwin_exec "$CC_BIN" "${TARGET_FLAGS[@]}" -Os "-std=$cstd" "${inc_flags[@]}" \
        -c "$tmpd/smoke.c" -o "$tmpd/smoke.o"
    darwin_exec "$CC_BIN" "${TARGET_FLAGS[@]}" "-fuse-ld=$LD_BIN" -Wl,-dead_strip \
        "$tmpd/smoke.o" "${lib_flags[@]}" -o "$tmpd/smoke_bin"
}

smoke_test_recipe() {
    local r="$1"
    local art
    art=$(recipe_artifact_path "$r")
    if [ ! -f "$art" ]; then
        echo "[FAIL] smoke-test '$r': artifact not installed ($art)" >&2
        return 1
    fi

    if [[ "$art" == *.a ]]; then
        local lipo_out
        lipo_out=$(darwin_exec "$LIPO_BIN" -info "$art" 2>/dev/null || true)
        if ! printf '%s\n' "$lipo_out" | grep -q "armv7"; then
            echo "[FAIL] smoke-test '$r': archive is not armv7 ($art)" >&2
            return 1
        fi
    fi

    local tmpd
    tmpd=$(mktemp -d /tmp/k93-opt-smoke.XXXXXX)
    _TEMP_SMOKE_DIR="$tmpd"
    local rc=0
    local cstd="c99"
    local inc_flags=()
    local lib_flags=()

    case "$r" in
        zstd)
            cat > "$tmpd/smoke.c" << 'EOF'
#include <stddef.h>
#include "zstd.h"
int main(void) {
    unsigned v = ZSTD_versionNumber();
    size_t b = ZSTD_compressBound(1024);
    return (v >= 10500 && b >= 1024) ? 0 : 1;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/zstd/include")
            lib_flags=(-L"$OPT_PREFIX/zstd/lib" -lzstd)
            ;;
        wasm3)
            cat > "$tmpd/smoke.c" << 'EOF'
#include "wasm3.h"
int main(void) {
    IM3Environment env = m3_NewEnvironment();
    if (!env) return 1;
    m3_FreeEnvironment(env);
    return 0;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/wasm3/include")
            lib_flags=(-L"$OPT_PREFIX/wasm3/lib" -lwasm3 -lm)
            ;;
        tinysoundfont)
            cat > "$tmpd/smoke.c" << 'EOF'
#define TSF_IMPLEMENTATION
#include "tsf.h"
int main(void) {
    tsf *f = tsf_load_memory(0, 0);
    if (f) tsf_close(f);
    return 0;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/tinysoundfont/include")
            lib_flags=(-lm)
            ;;
        pocketpy)
            cstd="c11"
            cat > "$tmpd/smoke.c" << 'EOF'
#include "pocketpy.h"
int main(void) {
    py_initialize();
    py_finalize();
    return 0;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/pocketpy/include")
            lib_flags=(-L"$OPT_PREFIX/pocketpy/lib" -lpocketpy -lm)
            ;;
        libsodium)
            cat > "$tmpd/smoke.c" << 'EOF'
#include "sodium.h"
int main(void) {
    return (sodium_init() >= 0) ? 0 : 1;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/libsodium/include")
            lib_flags=(-L"$OPT_PREFIX/libsodium/lib" -lsodium)
            ;;
        libssh)
            cat > "$tmpd/smoke.c" << 'EOF'
#include "libssh/libssh.h"
int main(void) {
    const char *v = ssh_version(0);
    return v ? 0 : 1;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/libssh/include" -I"$MBEDTLS_DIR/include")
            lib_flags=(-L"$OPT_PREFIX/libssh/lib" -lssh -L"$MBEDTLS_DIR/lib" -lmbedtls -lmbedx509 -lmbedcrypto -lz)
            ;;
        libcurl)
            cat > "$tmpd/smoke.c" << 'EOF'
#include "curl/curl.h"
int main(void) {
    const char *v = curl_version();
    return v ? 0 : 1;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/libcurl/include" -I"$MBEDTLS_DIR/include")
            lib_flags=(-L"$OPT_PREFIX/libcurl/lib" -lcurl -L"$MBEDTLS_DIR/lib" -lmbedtls -lmbedx509 -lmbedcrypto -lz)
            ;;
        libjpeg-turbo)
            cat > "$tmpd/smoke.c" << 'EOF'
#include "turbojpeg.h"
int main(void) {
    tjhandle h = tjInitDecompress();
    if (!h) return 1;
    tjDestroy(h);
    return 0;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/libjpeg-turbo/include")
            lib_flags=(-L"$OPT_PREFIX/libjpeg-turbo/lib" -lturbojpeg)
            ;;
        picoc)
            cat > "$tmpd/smoke.c" << 'EOF'
#include "picoc.h"
int main(void) {
    Picoc pc;
    PicocInitialise(&pc, 65536);
    PicocCleanup(&pc);
    return 0;
}
EOF
            inc_flags=(-I"$OPT_PREFIX/picoc/include")
            lib_flags=(-L"$OPT_PREFIX/picoc/lib" -lpicoc -lm)
            ;;
        *)
            echo "[FAIL] Unknown smoke-test recipe '$r'" >&2
            rm -rf "$tmpd"
            _TEMP_SMOKE_DIR=""
            return 1
            ;;
    esac

    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run/flock] Compile & link armv7 smoke test for '$r'"
    elif with_build_lock _compile_smoke_locked "$tmpd" "$cstd" "${inc_flags[@]}" --LIBS-- "${lib_flags[@]}"; then
        if check_ios8_abi_symbols "$tmpd/smoke_bin" "$r"; then
            local sz
            sz=$(du -h "$art" | awk '{print $1}')
            printf "[PASS] smoke-test %-14s (armv7, iOS 8.0 ABI clean, artifact=%s)\n" "$r" "$sz"
        else
            rc=1
        fi
    else
        echo "[FAIL] smoke-test '$r': armv7 compile/link failed" >&2
        rc=1
    fi

    rm -rf "$tmpd"
    _TEMP_SMOKE_DIR=""
    return $rc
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
            printf "%s\n" "${ALL_RECIPES[@]}"
            exit 0
            ;;
        --status)
            print_status
            exit 0
            ;;
        --dry-run)
            DRY_RUN=1
            ;;
        --smoke-test)
            DO_SMOKE=1
            ;;
        *)
            TARGETS+=("$1")
            ;;
    esac
    shift
done

if [ "$DO_SMOKE" -eq 1 ]; then
    if [ "${#TARGETS[@]}" -eq 0 ] || [ "${TARGETS[0]}" = "installed" ]; then
        TARGETS=()
        for r in "${ALL_RECIPES[@]}"; do
            art=$(recipe_artifact_path "$r")
            if [ -f "$art" ]; then
                TARGETS+=("$r")
            fi
        done
        if [ "${#TARGETS[@]}" -eq 0 ]; then
            echo "No optional armv7 libraries installed under OPT_PREFIX."
            exit 0
        fi
    fi
    FAILS=0
    for target in "${TARGETS[@]}"; do
        case "$target" in
            zstd|libzstd)          smoke_test_recipe zstd || FAILS=$((FAILS + 1)) ;;
            libssh)                smoke_test_recipe libssh || FAILS=$((FAILS + 1)) ;;
            libcurl|curl)          smoke_test_recipe libcurl || FAILS=$((FAILS + 1)) ;;
            libsodium|sodium)      smoke_test_recipe libsodium || FAILS=$((FAILS + 1)) ;;
            libjpeg-turbo|jpeg)    smoke_test_recipe libjpeg-turbo || FAILS=$((FAILS + 1)) ;;
            pocketpy)              smoke_test_recipe pocketpy || FAILS=$((FAILS + 1)) ;;
            picoc)                 smoke_test_recipe picoc || FAILS=$((FAILS + 1)) ;;
            wasm3)                 smoke_test_recipe wasm3 || FAILS=$((FAILS + 1)) ;;
            tinysoundfont|tsf)     smoke_test_recipe tinysoundfont || FAILS=$((FAILS + 1)) ;;
            *)
                echo "ERROR: Unknown recipe '$target'. Run --list to see valid recipes." >&2
                exit 1
                ;;
        esac
    done
    exit "$FAILS"
fi

if [ "${#TARGETS[@]}" -eq 0 ]; then
    usage
    exit 0
fi

if [ -z "$WORK_DIR" ]; then
    if [ "$DRY_RUN" -eq 1 ]; then
        WORK_DIR="/tmp/k93-opt-libs-build"
    else
        WORK_DIR=$(mktemp -d /tmp/k93-opt-libs-build.XXXXXX)
        _TEMP_WORK_DIR="$WORK_DIR"
    fi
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
