# K93ApplianceKit v2.0.0 Cross-Compilation Sysroot & Optional armv7 Libraries

This directory documents and verifies the Linux-to-iOS 8.4.1 (`armv7-apple-ios8.0`) cross-compilation toolchain required by `K93ApplianceKit v2.0.0`, and provides reproducible static `armv7` build + ABI smoke-test recipes for optional heavy libraries used by specialized iPad 2 appliances.

## 1. Required Host Toolchain & iOS Sysroot Layout

All default paths use `$HOME` (never hardcoded usernames) and can be overridden via environment variables or Make arguments (`SDK`, `DARWIN_TOOLS`, `LEGACY_KIT`, `K93_OPT_LIBS_DIR`, `MBEDTLS_DIR`):

| Component | Default Path | Purpose |
| --- | --- | --- |
| iOS SDK | `$HOME/k93a-private/tools/ios-sdks/iPhoneOS9.3.sdk` | System headers & TBD stubs for UIKit, Foundation, CoreText, Accelerate, OpenGLES, VideoToolbox, AudioToolbox, AudioUnit, CoreMIDI, AVFoundation, Security, etc. Targeted with `-miphoneos-version-min=8.0`. |
| Darwin cctools | `$HOME/k93a-private/tools/ios-sdks/darwin-tools/linux/iphone/bin` | Mach-O `ld`, `ar`, `ranlib`, `nm`, `otool`, `strip`, `strings`, `size`, `lipo` (with `LD_LIBRARY_PATH=.../lib`). |
| Ad-hoc Signer | `$HOME/k93a-private/tools/Legacy-iOS-Kit/bin/linux/x86_64/ldid` | Ad-hoc Mach-O signing (`ldid -S`) for untethered jailbroken iOS 8.4.1 (with `LD_LIBRARY_PATH=.../lib`). |
| Mbed TLS 3.6.8 | `$HOME/k93a-private/tools/ios-libs/mbedtls` | Prebuilt static `armv7` TLS 1.2/1.3 & X.509 libraries (`libmbedtls.a`, `libmbedx509.a`, `libmbedcrypto.a`) replacing Apple iOS 8 SecureTransport. |
| Host Tools | System `PATH` | `clang`, `gcc`, `make`, `python3`, `curl`, `git`, `fakeroot`, `dpkg-deb`, `flock`. |

## 2. Verifying Your Sysroot

Run the verification script before building:

```bash
./sysroot/scripts/verify_sysroot.sh
```

It validates:
1. `iPhoneOS9.3.sdk` presence and all 19 core iOS frameworks (`UIKit`, `Foundation`, `Accelerate`, `OpenGLES`, `VideoToolbox`, `AudioToolbox`, `CoreMIDI`, `AVFoundation`, `Security`, etc.).
2. Darwin cctools binaries (`ld`, `ar`, `ranlib`, `nm`, `otool`, `strip`, `strings`, `size`, `lipo`) and executability under `LD_LIBRARY_PATH`.
3. `ldid` ad-hoc signer executability.
4. Mbed TLS 3.6.8 `armv7` static archives (`libmbedtls.a`, `libmbedx509.a`, `libmbedcrypto.a`) and architecture verification via Darwin `lipo`.
5. Host `clang`, `gcc`, `make`, `python3`, `curl`, `git`, `fakeroot`, `dpkg-deb`, and `flock`.
6. Minimal end-to-end `armv7-apple-ios8.0` C99 compile + Darwin `ar`/`ranlib`/`lipo` smoke check.
7. Any installed optional `armv7` sysroot libraries under `$OPT_PREFIX`.

## 3. Optional Heavy `armv7` Static Libraries

The four core C99 libraries (`miniz`, `yyjson`, `md4c`, `libvterm`) are vendored directly under `third_party/` and compile automatically into `build/libK93ThirdParty.a`.

For specialized appliances (SSH terminals, ZIM offline knowledge, modern audio synths, SDR/crypto gateways, embedded Python/WASM scripting), `sysroot/scripts/build_optional_libs.sh` provides clean, flock-serialized, reproducible `armv7-apple-ios8.0` static build and ABI smoke-test recipes installing into `OPT_PREFIX` (default `$HOME/k93a-private/tools/ios-libs`):

| Recipe Name | Pinned Version | `make/k93kit.mk` Flag | Host Build Deps | v2.0.0 armv7 Verification |
| --- | --- | --- | --- | --- |
| `zstd` | `1.5.6` | `K93_USE_ZSTD=1` | `clang` (direct C99, no `cmake`) | Verified `armv7`, iOS 8.0 ABI clean (`436K`) |
| `libsodium` | `1.0.20` | `K93_USE_LIBSODIUM=1` | `clang`, `make` (autotools, `getentropy`/`clock_gettime` disabled) | Verified `armv7`, iOS 8.0 ABI clean (`292K`) |
| `pocketpy` | `v2.2.1` | `K93_USE_POCKETPY=1` | `clang` (C11 amalgamation + iOS 8 `timespec_get` shim) | Verified `armv7`, iOS 8.0 ABI clean (`732K`) |
| `wasm3` | `v0.5.0` | `K93_USE_WASM3=1` | `clang` (direct C99, WASI excluded for 32-bit `armv7` alignment) | Verified `armv7`, iOS 8.0 ABI clean (`148K`) |
| `tinysoundfont` | `master` (`tsf.h`/`tml.h`) | `K93_USE_TSF=1` | `curl` (header-only pure C99) | Verified `armv7`, iOS 8.0 ABI clean (`92K`) |
| `libssh` | `0.12.0` (`WITH_MBEDTLS=ON`) | `K93_USE_LIBSSH=1` | `clang`, `cmake`, Mbed TLS | Recipe dry-run verified (requires host `cmake`) |
| `libjpeg-turbo` | `3.1.0` (NEON SIMD) | `K93_USE_JPEG_TURBO=1` | `clang`, `cmake` | Recipe dry-run verified (requires host `cmake`) |
| `libcurl` | `8.12.1` (Mbed TLS 3.6.8) | `K93_EXTRA_CFLAGS`/`K93_EXTRA_LIBS` | `clang`, `make`, Mbed TLS | Recipe dry-run verified (`clock_gettime`/`getentropy` guarded) |
| `picoc` | `master` | `K93_EXTRA_CFLAGS`/`K93_EXTRA_LIBS` | `clang`, `git` (direct C99) | Recipe dry-run verified |

### Running Optional Recipes & ABI Smoke Tests

```bash
# List available recipes and inspect installed armv7 status:
./sysroot/scripts/build_optional_libs.sh --list
./sysroot/scripts/build_optional_libs.sh --status

# Inspect exact cross-compile commands without downloading:
./sysroot/scripts/build_optional_libs.sh --dry-run zstd wasm3 pocketpy tinysoundfont libsodium

# Cross-compile and install optional armv7 libraries (internally flock-serialized):
./sysroot/scripts/build_optional_libs.sh zstd wasm3 pocketpy tinysoundfont libsodium

# Run full armv7 compile + link + iOS 8.0 ABI smoke test (checks lipo, otool min version 8.0,
# and nm -u banning _getentropy / _clock_gettime / _os_unfair_lock_*):
./sysroot/scripts/build_optional_libs.sh --smoke-test installed
```

### Wiring an Optional Library into Your App Makefile

With `K93ApplianceKit v2.0.0`, `make/k93kit.mk` supports 1-line opt-in flags:

```makefile
K93_USE_ZSTD         := 1
K93_USE_WASM3        := 1
K93_USE_POCKETPY     := 0
K93_USE_TSF          := 0
K93_USE_LIBSODIUM    := 0
K93_USE_LIBSSH       := 0
K93_USE_JPEG_TURBO   := 0
```

Or wire any custom library installed under `K93_OPT_LIBS_DIR` manually:

```makefile
K93_EXTRA_CFLAGS += -I$(K93_OPT_LIBS_DIR)/libcurl/include
K93_EXTRA_LIBS   += -L$(K93_OPT_LIBS_DIR)/libcurl/lib -lcurl
```
