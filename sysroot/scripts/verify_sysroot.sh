#!/usr/bin/env bash
# K93ApplianceKit v1.0.0 - Sysroot & Cross-Toolchain Verifier
# Verifies iPhoneOS9.3.sdk, Darwin cctools, ldid, Mbed TLS 3.6.8 armv7 static
# archives, and host build/packaging dependencies.

set -euo pipefail

SDK="${SDK:-$HOME/k93a-private/tools/ios-sdks/iPhoneOS9.3.sdk}"
DARWIN_TOOLS="${DARWIN_TOOLS:-$HOME/k93a-private/tools/ios-sdks/darwin-tools/linux/iphone}"
LEGACY_KIT="${LEGACY_KIT:-$HOME/k93a-private/tools/Legacy-iOS-Kit/bin/linux/x86_64}"
MBEDTLS_DIR="${MBEDTLS_DIR:-$HOME/k93a-private/tools/ios-libs/mbedtls}"

PASS_COUNT=0
FAIL_COUNT=0

pass() {
    PASS_COUNT=$((PASS_COUNT + 1))
    printf "[PASS] %s\n" "$1"
}

fail() {
    FAIL_COUNT=$((FAIL_COUNT + 1))
    printf "[FAIL] %s\n" "$1" >&2
}

echo "=== K93ApplianceKit Sysroot Verification ==="

# 1. Check iPhoneOS9.3.sdk and essential frameworks
if [ -d "$SDK/System/Library/Frameworks" ]; then
    pass "iOS SDK directory exists: $SDK"
else
    fail "iOS SDK missing: $SDK"
fi

REQ_FRAMEWORKS=(
    Foundation CoreFoundation UIKit Accelerate CoreGraphics CoreText
    ImageIO QuartzCore CFNetwork Security SystemConfiguration
    OpenGLES VideoToolbox CoreMedia CoreVideo AVFoundation
    AudioToolbox CoreAudio CoreMIDI
)
MISSING_FW=()
for fw in "${REQ_FRAMEWORKS[@]}"; do
    if [ ! -d "$SDK/System/Library/Frameworks/${fw}.framework" ]; then
        MISSING_FW+=("$fw")
    fi
done
if [ "${#MISSING_FW[@]}" -eq 0 ]; then
    pass "All ${#REQ_FRAMEWORKS[@]} required iOS frameworks present in SDK"
else
    fail "Missing iOS frameworks: ${MISSING_FW[*]}"
fi

# 2. Check Darwin cctools (ld, ar, ranlib, nm, otool, strip)
REQ_DARWIN=(ld ar ranlib nm otool strip strings size lipo)
MISSING_DT=()
for tool in "${REQ_DARWIN[@]}"; do
    if [ ! -x "$DARWIN_TOOLS/bin/$tool" ]; then
        MISSING_DT+=("$tool")
    fi
done
if [ "${#MISSING_DT[@]}" -eq 0 ]; then
    pass "All Darwin cctools present (${REQ_DARWIN[*]})"
else
    fail "Missing Darwin cctools in $DARWIN_TOOLS/bin: ${MISSING_DT[*]}"
fi

if LD_LIBRARY_PATH="$DARWIN_TOOLS/lib" "$DARWIN_TOOLS/bin/ld" -v >/dev/null 2>&1; then
    pass "Darwin ld64 executes cleanly under LD_LIBRARY_PATH"
else
    fail "Darwin ld64 failed to execute"
fi

# 3. Check ldid ad-hoc signer
if [ -x "$LEGACY_KIT/ldid" ]; then
    # ldid prints usage and exits non-zero with no args; check --help or output text
    if LD_LIBRARY_PATH="$LEGACY_KIT/lib" "$LEGACY_KIT/ldid" 2>&1 | grep -qi "usage"; then
        pass "ldid ad-hoc Mach-O signer executable ($LEGACY_KIT/ldid)"
    else
        fail "ldid exists but failed sanity execution check"
    fi
else
    fail "ldid missing at $LEGACY_KIT/ldid"
fi

# 4. Check Mbed TLS 3.6.8 armv7 static libraries & headers
if [ -f "$MBEDTLS_DIR/include/mbedtls/ssl.h" ] && [ -f "$MBEDTLS_DIR/include/mbedtls/build_info.h" ]; then
    MBED_VER=$(awk '/#define[[:space:]]+MBEDTLS_VERSION_STRING[[:space:]]+"/{gsub(/"/,"",$3); print $3; exit}' "$MBEDTLS_DIR/include/mbedtls/build_info.h" "$MBEDTLS_DIR/include/mbedtls/version.h" 2>/dev/null || true)
    pass "Mbed TLS headers present (version: ${MBED_VER:-unknown})"
else
    fail "Mbed TLS headers missing under $MBEDTLS_DIR/include/mbedtls"
fi

REQ_MBED_LIBS=(libmbedtls.a libmbedx509.a libmbedcrypto.a)
MBED_OK=1
for lib in "${REQ_MBED_LIBS[@]}"; do
    libpath="$MBEDTLS_DIR/lib/$lib"
    if [ ! -f "$libpath" ]; then
        fail "Missing Mbed TLS archive: $libpath"
        MBED_OK=0
    else
        if LD_LIBRARY_PATH="$DARWIN_TOOLS/lib" "$DARWIN_TOOLS/bin/lipo" -info "$libpath" 2>&1 | grep -q "armv7"; then
            pass "Mbed TLS archive verified armv7: $lib"
        else
            fail "Mbed TLS archive is not armv7: $libpath"
            MBED_OK=0
        fi
    fi
done

# 5. Check host compilers and packaging utilities
REQ_HOST=(clang gcc make python3 curl git fakeroot dpkg-deb flock)
for cmd in "${REQ_HOST[@]}"; do
    if command -v "$cmd" >/dev/null 2>&1; then
        pass "Host tool available: $cmd ($(command -v "$cmd"))"
    else
        fail "Host tool missing: $cmd"
    fi
done

# 6. End-to-end armv7-apple-ios8.0 C99 smoke compile + Darwin ar/ranlib check
TMPD=$(mktemp -d /tmp/k93-sysroot-check.XXXXXX)
trap 'rm -rf "$TMPD"' EXIT
cat > "$TMPD/smoke.c" << 'EOF'
#include <stdint.h>
uint32_t k93_sysroot_smoke_fn(uint32_t x) { return (x * 2654435761u) ^ 0x5a5a5a5au; }
EOF

if clang -target armv7-apple-ios8.0 -arch armv7 -miphoneos-version-min=8.0 -isysroot "$SDK" \
    -Os -std=c99 -Wall -Wextra -Werror -c "$TMPD/smoke.c" -o "$TMPD/smoke.o"; then
    if LD_LIBRARY_PATH="$DARWIN_TOOLS/lib" "$DARWIN_TOOLS/bin/ar" rcs "$TMPD/libsmoke.a" "$TMPD/smoke.o" && \
       LD_LIBRARY_PATH="$DARWIN_TOOLS/lib" "$DARWIN_TOOLS/bin/ranlib" "$TMPD/libsmoke.a" && \
       LD_LIBRARY_PATH="$DARWIN_TOOLS/lib" "$DARWIN_TOOLS/bin/lipo" -info "$TMPD/libsmoke.a" 2>&1 | grep -q "armv7"; then
        pass "End-to-end armv7-apple-ios8.0 clang + Darwin ar/ranlib smoke build"
    else
        fail "Darwin ar/ranlib smoke archive failed"
    fi
else
    fail "armv7-apple-ios8.0 clang smoke compile failed"
fi

echo "=== Summary: $PASS_COUNT passed, $FAIL_COUNT failed ==="
if [ "$FAIL_COUNT" -ne 0 ]; then
    exit 1
fi
exit 0
