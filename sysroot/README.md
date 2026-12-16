# K93ApplianceKit Cross-Compilation Sysroot & Optional armv7 Libraries

This directory documents and verifies the Linux-to-iOS 8.4.1 (`armv7-apple-ios8.0`) cross-compilation toolchain required by `K93ApplianceKit v1.0.0`, and provides reproducible static `armv7` build recipes for optional heavy libraries used by specialized iPad 2 appliances.

## 1. Required Host Toolchain & iOS Sysroot Layout

All default paths use `$HOME` (never hardcoded usernames) and can be overridden via environment variables or Make arguments (`SDK`, `DARWIN_TOOLS`, `LEGACY_KIT`, `MBEDTLS_DIR`):

| Component | Default Path | Purpose |
| --- | --- | --- |
| iOS SDK | `$HOME/k93a-private/tools/ios-sdks/iPhoneOS9.3.sdk` | System headers & TBD stubs for UIKit, Foundation, CoreText, Accelerate, OpenGLES, VideoToolbox, AudioToolbox, CoreMIDI, AVFoundation, etc. Targeted with `-miphoneos-version-min=8.0`. |
| Darwin cctools | `$HOME/k93a-private/tools/ios-sdks/darwin-tools/linux/iphone/bin` | Mach-O `ld`, `ar`, `ranlib`, `nm`, `otool`, `strip`, `strings`, `size`, `lipo` (with `LD_LIBRARY_PATH=.../lib`). |
| Ad-hoc Signer | `$HOME/k93a-private/tools/Legacy-iOS-Kit/bin/linux/x86_64/ldid` | Ad-hoc Mach-O signing (`ldid -S`) for untethered jailbroken iOS 8.4.1 (with `LD_LIBRARY_PATH=.../lib`). |
| Mbed TLS 3.6.8 | `$HOME/k93a-private/tools/ios-libs/mbedtls` | Prebuilt static `armv7` TLS 1.2/1.3 & X.509 libraries (`libmbedtls.a`, `libmbedx509.a`, `libmbedcrypto.a`) replacing Apple iOS 8 SecureTransport (TLS 1.2 max / expired roots). |
| Host Tools | System `PATH` | `clang`, `gcc`, `make`, `python3`, `curl`, `git`, `fakeroot`, `dpkg-deb`, `flock`. |

## 2. Verifying Your Sysroot

Run the verification script before building:

```bash
./sysroot/scripts/verify_sysroot.sh
```

It validates:
1. `iPhoneOS9.3.sdk` presence and core frameworks (`UIKit`, `Foundation`, `Accelerate`, `OpenGLES`, `VideoToolbox`, `AudioToolbox`, `CoreMIDI`, `AVFoundation`).
2. Darwin cctools binaries (`ld`, `ar`, `ranlib`, `nm`, `otool`, `strip`) and executability under `LD_LIBRARY_PATH`.
3. `ldid` ad-hoc signer executability.
4. Mbed TLS 3.6.8 `armv7` static archives (`libmbedtls.a`, `libmbedx509.a`, `libmbedcrypto.a`) and architecture verification via Darwin `otool`/`lipo`.
5. Host `clang`, `gcc`, `make`, `python3`, `fakeroot`, `dpkg-deb`, and `flock`.
6. Minimal end-to-end `armv7-apple-ios8.0` C99 compile check.

## 3. Optional Heavy `armv7` Static Libraries

The four core C99 libraries (`miniz`, `yyjson`, `md4c`, `libvterm`) are vendored directly under `third_party/` and compile automatically into `build/libK93ThirdParty.a`.

For specialized appliances (SSH terminals, ZIM offline knowledge, modern audio synths, SDR/crypto gateways, embedded scripting), `sysroot/scripts/build_optional_libs.sh` provides clean, reproducible `armv7-apple-ios8.0` static build recipes installing into `OPT_PREFIX` (default `$HOME/k93a-private/tools/ios-libs`):

| Recipe Name | Upstream | Primary Appliance Use Cases | Notes |
| --- | --- | --- | --- |
| `zstd` | Facebook `zstd` (single-file/direct C99 `lib/`) | Offline Wikipedia/ZIM archives, compressed telemetry, fast asset caching | Pure C99 direct compile, no `cmake` required |
| `libssh` | `libssh` 0.12.x (`WITH_MBEDTLS`) | Native SSHv2 / SFTP / port-forwarding terminal over `K93GLESTerminalView` | Links against prebuilt Mbed TLS 3.6.8; requires `cmake` on host if building upstream CMakeLists |
| `libcurl` | `curl` (Mbed TLS backend) | Advanced FTP/IMAP/SMTP/HTTP2 clients | Cross-compiles with `MBEDTLS_DIR`; uses `--with-mbedtls` |
| `libsodium` | `libsodium` | WireGuard/Noise/Ed25519/X25519/ChaCha20-Poly1305 appliances | Static `armv7` compile with `--disable-asm` or NEON |
| `libjpeg-turbo` | `libjpeg-turbo` | High-throughput MJPEG / comic / photo decoders with ARMv7 NEON SIMD | Requires `cmake` on host for upstream build |
| `pocketpy` | PocketPy v2 (amalgamated C11) | On-device Python scripting & automation console | Single-header/amalgamation C11 build, zero `cmake` |
| `picoc` | PicoC (pure C99) | Lightweight C99 REPL & hardware test scripting | Direct `clang -std=c99` compile, zero `cmake` |
| `wasm3` | Wasm3 (pure C99 WebAssembly interpreter) | Sandboxed appliance plugins (50 KB footprint, zero JIT needed on iOS 8) | Direct `clang -std=c99` compile, zero `cmake` |
| `tinysoundfont` | TinySoundFont (`tsf.h` single-header C99) | Low-latency SoundFont2 (`.sf2`) synthesizer with `K93AudioEngine` & `K93MIDIClient` | Header-only pure C99 library |

### Running Optional Recipes

```bash
# List available recipes and toolchain prerequisites:
./sysroot/scripts/build_optional_libs.sh --list

# Inspect exact cross-compile commands without downloading:
./sysroot/scripts/build_optional_libs.sh --dry-run zstd wasm3 tinysoundfont

# Build and install one or more optional libraries under flock:
flock /tmp/k93-kit-build.lock ./sysroot/scripts/build_optional_libs.sh zstd wasm3 tinysoundfont
```

### Wiring an Optional Library into Your App Makefile

```makefile
K93_EXTRA_CFLAGS += -I$(HOME)/k93a-private/tools/ios-libs/zstd/include
K93_EXTRA_LIBS   += -L$(HOME)/k93a-private/tools/ios-libs/zstd/lib -lzstd
```
