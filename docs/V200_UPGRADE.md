# K93ApplianceKit v2.0.0 Upgrade & Migration Guide

**Target Silicon:** Apple iPad 2 (`iPad2,4` / `K93aAP`), 32-bit `armv7`, Apple A5 1.0 GHz Cortex-A9 + NEON, PowerVR SGX543MP2 (OpenGL ES 2.0), 512 MB shared LPDDR2 RAM, 1024x768 1x IPS LCD, jailbroken iOS 8.4.1 (`-miphoneos-version-min=8.0`).

`K93ApplianceKit v2.0.0` elevates the v1.x SDK into a complete universal appliance platform with deep postmortem observability, zero-plaintext secret storage, keep-alive/resumption/STARTTLS networking, Bonjour/UDP LAN discovery, zero-memmove GPU waterfalls, sub-15 ms RemoteIO audio, leak-hardened VideoToolbox H.264 decoding, reusable Layer 5 app UI primitives, verified optional `armv7` sysroot libraries, GitHub Actions host CI, and 1-command USB Hardware-in-the-Loop (HIL) verification.

---

## 1. What Is New in v2.0.0

### Layer 1 — Pure-C99 Portable Core (`src/core/`)
- **Deep Postmortem Telemetry Core (`K93TelemetryCore.[ch]`):**
  - Thread-safe bounded structured event ring buffer (default 512 slots) + rotating JSONL disk flight recorder (`<baseDir>/K93Telemetry/session_<YYYYMMDD_HHMMSS>.jsonl`), bounded to max 8 sessions / 4 MiB total with atomic file creation/rotation.
  - Automatic secret redaction across both text messages and JSON payloads for sensitive keys (`password`, `passwd`, `secret`, `token`, `api_key`, `auth`, `bearer`, `cookie`, `private_key`, etc.) plus dynamic ephemeral secret registration.
  - Fixed-window performance histograms (`p50`/`p95`/`p99`, `min`/`max`/`mean`) for `fps`, `rtt_ms`, `decode_ms`, `upload_ms`, `mbps`, and `rss_mb`.
  - Async-signal-safe POSIX crash breadcrumb writer (`crash_breadcrumb.json`) with automatic startup recovery.
  - Pure-C99 JSON/JSONL serializer and read-only HTTP request dispatcher for `/api/telemetry/sessions`, `/api/telemetry/latest`, and `/api/telemetry/export/<id|latest|bundle>`.
- **Modern Cryptography (`K93Crypto.[ch]`):**
  - 100% backwards-compatible with v1.x, backed by Mbed TLS 3.6.8 when `HAVE_MBEDTLS=1` and standalone pure-C99 on Linux x86_64 host tests.
  - Adds **PBKDF2-HMAC-SHA256** (RFC 2898 / 6070), **HKDF-SHA256** (RFC 5869), **ChaCha20-Poly1305** AEAD (RFC 8439), **X25519** ECDH (RFC 7748), **Ed25519** signatures (RFC 8032), **HOTP/TOTP** (RFC 4226 / 6238, SHA-1/256/512, 6/8 digits), `k93_secure_zero()`, `k93_ct_equal()`, and AES-256-GCM secret-store envelope primitives (`k93_secret_derive_key`, `k93_secret_envelope_seal`, `k93_secret_envelope_open`).

### Layer 2 — Runtime, Telemetry & Encrypted Secrets (`src/runtime/`)
- **Flight Recorder Wrapper (`K93TelemetryRecorder.[hm]`):**
  - Process-wide `+sharedRecorder` and `+configureSharedRecorderWithAppName:appVersion:baseDirectory:` (defaults to `/var/mobile/Documents/<AppName>/K93Telemetry/`).
  - Captures session lifecycle, state transitions, DNS/TCP/TLS/STARTTLS/auth/protocol errors + `errno`, periodic performance snapshots, memory pressure warnings, `NSSetUncaughtExceptionHandler` + POSIX signal breadcrumbs.
  - Registers read-only LAN HTTP pull routes onto any `K93LANServer` (`-registerRoutesOnLANServer:`), or dispatches directly into custom HTTP servers (`-handleHTTPMethod:path:query:statusCode:contentType:filename:responseBody:`).
- **Encrypted Secret Storage (`K93SecretStore.[hm]`):**
  - Thread-safe 1-line iOS 8 Keychain (`SecItem*`) wrapper scoped by service namespace and account key (`NSString` & `NSData`).
  - Automatic AES-256-GCM encrypted file vault fallback (0600 permissions, atomic writes, fresh 96-bit nonces, PBKDF2+HKDF key derivation, zero plaintext on disk) when Keychain is unavailable (e.g. headless jailbreak CLI `-34018` / `-25291`).
  - Non-destructive migration helpers (`-migratePlaintextSecret:forAccount:service:error:`, `-migratePlaintextSecrets:service:error:`, `-resolveOrMigratePlaintextSecret:forAccount:service:didMigrate:error:`).

### Layer 3 — Networking, Keep-Alive, Resumption, STARTTLS & LAN Discovery (`src/net/`)
- **STARTTLS, TLS-Aware Poll, Session Resumption & Keep-Alive Pool (`K93TLSStream.[ch]`):**
  - `k93_stream_upgrade_tls()`: mid-stream plain TCP -> Mbed TLS 1.2/1.3 upgrade for RDP NLA, VNC VeNCrypt, IMAP/SMTP, and Postgres; detects plaintext-vs-TLS mismatch via `K93_STREAM_ERR_TLS_MISMATCH` (`-14`) and `k93_tls_error_is_plaintext_mismatch()`.
  - `k93_stream_wait_readable()`: inspects `mbedtls_ssl_get_bytes_avail()` / `mbedtls_ssl_check_pending()` BEFORE calling `poll()` so buffered TLS records never stall.
  - `k93_stream_get_peer_pk_der()`: extracts peer SPKI DER bytes for CredSSP NLA.
  - Pure-C99 `K93TLSSessionCache` (32 entries, 300s TTL, LRU, secure-zeroed) and `K93StreamPool` (6 idle sockets, 30s TTL, non-blocking health probe, MRU/LRU).
  - Stage latency telemetry hooks (`DNS`, `TCP_CONNECT`, `TLS_HANDSHAKE`, `STARTTLS`, `IO_ERROR`, `CLOSE`).
- **HTTP/1.1 Keep-Alive & TLS Resumption (`K93NetClient.[hm]`):**
  - Bounded keep-alive connection pool (up to 6 idle sockets, 30s TTL) + TLS session ticket resumption (5-10x faster polling, OPDS feeds, and API calls on Apple A5), auto-draining on memory warnings, backgrounding, and CA reload.
  - Optional `-attachTelemetryRecorder:` and `telemetryHandler` emitting sanitized stage timings (`dnsMs`, `tcpMs`, `tlsMs`, `ttfbMs`, `totalMs`, `reusedConnection`, `tlsSessionResumed`).
- **Shared UDP / Multicast / Wake-on-LAN (`K93UDPSocket.[ch]`):**
  - Pure-C99 IPv4/IPv6 UDP engine with non-blocking `poll()` helpers, `SO_REUSEADDR`/`SO_BROADCAST`/`SO_REUSEPORT`, IPv4/IPv6 multicast join/leave, and IEEE 802 Wake-on-LAN (`k93_udp_parse_mac`, `k93_udp_build_wol_packet`, `k93_udp_send_wol`).
- **Bonjour / mDNS LAN Discovery (`K93LANDiscovery.[hm]`):**
  - Multi-service `NSNetServiceBrowser` + `NSNetService` IPv4/IPv6 resolution with built-in presets (`_k93beam._tcp.`, `_rfb._tcp.`, `_rdp._tcp.`, `_nvstream._tcp.`, `_ssh._tcp.`, `_http._tcp.`, `_mqtt._tcp.`), immutable `K93LANDiscoveredService` model, RFC 6763 TXT lookup, weak delegate + block callbacks on main thread, and deterministic deduplication.

### Layer 4 — GPU Waterfall, RemoteIO Audio & Leak-Hardened VideoToolbox (`src/gpu/`, `src/audio/`, `src/video/`)
- **Zero-`memmove` Circular Waterfall (`K93GLESFramebufferRenderer.[hm]`):**
  - Adds fragment shader uniform `uRowOffset` (`fract(v_uv.y + uRowOffset)`), `uploadWaterfallRow:`, `resetWaterfall`, and `trimScratchBuffer` for 60-FPS SDR/audio waterfalls without CPU buffer shifting.
  - Fixes texture leak on failed reconfigure and excess scratch buffer retention across shrinks.
- **Low-Latency `AudioUnit` RemoteIO (`K93AudioEngine.[hm]`):**
  - Adds `K93AudioBackendModeAudioUnit` (`< 15 ms` latency, 256-frame / ~5.8 ms I/O buffer) backed by a lock-free SPSC `K93AudioLockFreeRing` (zero locks, zero ObjC, zero malloc on the real-time audio thread) alongside classic `K93AudioBackendModeAudioQueue`.
- **Leak-Hardened H.264 Decoder (`K93H264Decoder.[hm]`):**
  - Eliminates sustained streaming RSS growth via bounded reusable C99 AVCC staging buffer (256 KB soft cap, transient alloc+free for outlier keyframes), zero-alloc SPS/PPS dedup, synchronous default decode (`asynchronousDecompression = NO`, max-2 inflight semaphore if enabled), explicit `kCVPixelBufferIOSurfacePropertiesKey`, `CVPixelBufferPoolFlush`, `-trimMemory`, and `@autoreleasepool` across decode/callback paths.

### Layer 5 — Universal App UI Primitives (`src/ui/`)
All strictly iOS 8.4.1 / armv7 safe (zero `UIAlertController`, zero `UIVisualEffectView`, zero `UIPickerView`, zero offscreen FBO drop shadows, zero iOS 9+ APIs):
- **`K93TelemetryInspectorViewController.[hm]`:** Postmortem summary card, live searchable & filterable event stream (`All`, `Warn+`, `Errors Only`, `Perf`, `Net`), session switcher, and 1-tap Export JSONL Bundle.
- **`K93SettingsFormViewController.[hm]`:** Declarative schema-driven form builder (`K93FormSection`, `K93FormRow`, `K93OptionPickerSheetController`) supporting Toggle, Picker (`K93WheelRollerView` sheet/inline), Text, Secret (masked + reveal), Segmented, Number, Action, and Info rows with validation and keyboard inset handling.
- **`K93SplitViewController.[hm]`:** Adaptive master-detail container (landscape side-by-side with 1px theme divider; portrait slide-over drawer with dim scrim and left-edge swipe gesture).
- **`K93ShortcutHUDView.[hm]`:** `Cmd+/` hardware keyboard shortcut cheat-sheet HUD overlay with iOS 8-safe `UIKeyCommand` helpers (zero `discoverabilityTitle`).
- **`K93DashboardGridView.[hm]`:** Portrait top-padding overlap fix with automatic shell chrome top-inset clearance (`topContentInset`, `portraitGridInsets`, `effectiveGridInsets`, `isPortraitLayout`).

---

## 2. Build System, Modular Archives & `K93_USE_*` Flags

### Static Archive Layout (`build/`)
`flock /tmp/k93-kit-build.lock make kit` produces:
- **Unified archives:**
  - `build/libK93ApplianceKit.a` — Complete Kit archive (all modules, zero duplicate objects)
  - `build/libK93ThirdParty.a` — Vendored C99 libs (`miniz`, `yyjson`, `md4c`, `libvterm`)
- **Modular archives (`build/modules/`):**
  - `libK93KitBase.a` — Core, Runtime (incl. Telemetry, SecretStore, Crypto v2), Net (incl. TLS/Keep-Alive/STARTTLS, UDP, Bonjour Discovery), and Layer 5 UI (used by `make/k93kit.mk` and selective non-`-ObjC` linkers such as `K93Reader`)
  - `libK93KitGLES2.a` — OpenGL ES 2.0 context, framebuffer/waterfall & NV12 renderers (`K93_USE_GLES2=1`)
  - `libK93KitVTerm.a` — `libvterm` terminal core & GLES2 terminal view (`K93_USE_VTERM=1`)
  - `libK93KitVideo.a` — H.264 parser, VideoToolbox decoder & encoder (`K93_USE_VIDEOTOOLBOX=1`)
  - `libK93KitAudio.a` — NEON DSP, AudioQueue/AudioUnit RemoteIO engine & CoreMIDI/OSC (`K93_USE_AUDIO_MIDI=1`)
  - Standalone convenience slices (strictly for custom apps that do NOT link `libK93KitBase.a` or `-ObjC`; never combine a slice with `libK93KitBase.a` under `-ObjC` or `-force_load` to avoid duplicate Objective-C class symbols):
    - `libK93KitTelemetry.a` (`K93TelemetryCore.o`, `K93TelemetryRecorder.o`, `K93TelemetryInspectorViewController.o`; note that `K93TelemetryRecorder`/`K93TelemetryInspectorViewController` reference base LAN server/UI/memory symbols when those methods are linked)
    - `libK93KitDiscovery.a` (`K93UDPSocket.o`, `K93LANDiscovery.o`)
    - `libK93KitSecrets.a` (`K93Crypto.o`, `K93SecretStore.o`)

### Feature Flags in `make/k93kit.mk`

| Flag | Default | Effect |
| :--- | :---: | :--- |
| `K93_USE_MBEDTLS` | auto (`1` if present) | Links prebuilt `armv7` Mbed TLS 3.6.8 (`-DHAVE_MBEDTLS=1`) |
| `K93_USE_TELEMETRY` | `1` | Exports `-DK93_USE_TELEMETRY=1` |
| `K93_USE_SECRET_STORE` | `1` | Exports `-DK93_USE_SECRET_STORE=1` |
| `K93_USE_DISCOVERY` | `1` | Exports `-DK93_USE_DISCOVERY=1` |
| `K93_USE_GLES2` | `0` | Links `libK93KitGLES2.a` + `OpenGLES`, `CoreVideo` |
| `K93_USE_VTERM` | `0` | Links `libK93KitVTerm.a` (implies `K93_USE_GLES2=1`) |
| `K93_USE_VIDEOTOOLBOX` | `0` | Links `libK93KitVideo.a` + `VideoToolbox`, `CoreMedia`, `CoreVideo`, `AVFoundation` |
| `K93_USE_AUDIO_MIDI` | `0` | Links `libK93KitAudio.a` + `AudioToolbox`, `CoreAudio`, `CoreMIDI`, `AVFoundation` |
| `K93_USE_ZSTD` | `0` | Wires optional prebuilt `armv7` `libzstd.a` (`$K93_OPT_LIBS_DIR/zstd`) |
| `K93_USE_WASM3` | `0` | Wires optional prebuilt `armv7` `libwasm3.a` (`$K93_OPT_LIBS_DIR/wasm3`) |
| `K93_USE_POCKETPY` | `0` | Wires optional prebuilt `armv7` `libpocketpy.a` (`$K93_OPT_LIBS_DIR/pocketpy`) |
| `K93_USE_TSF` | `0` | Wires optional header-only TinySoundFont (`$K93_OPT_LIBS_DIR/tinysoundfont`) |
| `K93_USE_LIBSODIUM` | `0` | Wires optional prebuilt `armv7` `libsodium.a` (`$K93_OPT_LIBS_DIR/libsodium`) |
| `K93_USE_LIBSSH` | `0` | Wires optional prebuilt `armv7` `libssh.a` (requires host `cmake` to build) |
| `K93_USE_JPEG_TURBO` | `0` | Wires optional prebuilt `armv7` `libturbojpeg.a` (requires host `cmake` to build) |

---

## 3. Migration Guide (v1.x -> v2.0.0)

`K93ApplianceKit v2.0.0` is source-compatible with v1.0.0 / v1.1.0 consumers:

1. **Rebuild Kit archives:**
   ```bash
   flock /tmp/k93-kit-build.lock make clean && flock /tmp/k93-kit-build.lock make kit
   ```
2. **Umbrella header (`#import <K93ApplianceKit.h>`):**
   Automatically exports all new v2.0.0 C99 and Objective-C headers and updates `K93_APPLIANCE_KIT_VERSION_STRING` to `"2.0.0"`.
3. **Adopt Deep Telemetry (recommended for every appliance):**
   ```objc
   K93TelemetryRecorder *rec =
       [K93TelemetryRecorder configureSharedRecorderWithAppName:@"MyApp"
                                                     appVersion:@"1.0.0"
                                                  baseDirectory:nil];
   [rec installCrashAndExceptionHandlers];
   [rec startObservingMemoryAndLifecycle];
   [rec startSessionWithMetadata:@{@"kit": @K93_APPLIANCE_KIT_VERSION_STRING}];
   [[K93NetClient sharedClient] attachTelemetryRecorder:rec];
   ```
4. **Migrate Plaintext Secrets to `K93SecretStore`:**
   Use `resolveOrMigratePlaintextSecret:forAccount:service:didMigrate:error:` on load and scrub plaintext fields from JSON/plist only after `didMigrate == YES`.
5. **Check `K93H264Decoder` Ownership Contract:**
   `onDecodedPixelBuffer` now runs synchronously by default (`asynchronousDecompression = NO`) to prevent `CVPixelBufferPool` RSS growth on 512 MB devices. The `CVPixelBufferRef` parameter is borrowed for the duration of the callback; if retained for async GPU rendering, pair `CVPixelBufferRetain`/`CVPixelBufferRelease` and call `[decoder trimMemory]` on memory pressure.
6. **Check `K93DashboardGridView` Portrait Insets:**
   Portrait top padding now automatically clears floating shell chrome (`automaticallyAdjustsForShellChrome = YES`); manual workarounds can be simplified to setting `gridView.topContentInset = self.topContentInset`.
7. **Update Scaffolded Projects:**
   New projects generated via `scripts/k93-new-app.py` include Telemetry & SecretStore opt-in by default (`--with-telemetry`, `--with-secret-store`; disable with `--without-telemetry`, `--without-secret-store`).

---

## 4. Telemetry, CI & USB Hardware-in-the-Loop (HIL) Workflow

### Host CI (`.github/workflows/ci.yml`)
Runs automatically on push / PR on `ubuntu-latest` (no private SDK needed):
- **Dual-compiler C99 matrix (`clang` + `gcc`):** Verifies `include/K93ApplianceKit.h` as pure C99 and compiles + runs all 11 pure-C99 test suites (`-std=c99 -Wall -Wextra -Werror`, 22 binary executions).
- **Static, Privacy & iOS 8 API Gates:** Runs `scripts/k93_gates.py --repo .` (Gates 1-8 & 10) and v2.0.0 static contract checks.
- **Scaffolder & Tooling Smoke:** Validates Python/Bash syntax, runs `scripts/hil_verify.py --self-check`, dry-runs optional sysroot recipes, and generates + gate-checks all 4 scaffolder templates (`shell`, `dashboard`, `terminal`, `kiosk`).

### 1-Command USB iPad 2 HIL Verification (`scripts/hil_verify.py`)
Performs non-destructive deployment (`dpkg -i` + `su mobile -c uicache` — never deletes user documents, books, dicts, fonts, SQLite libraries, or saved host profiles), runs `--self-test` with Peak RSS enforcement, runs `--render-previews` and pulls PNGs, and pulls `/var/mobile/Documents/<AppName>/K93Telemetry/*.jsonl` for automated schema + secret-redaction auditing:

```bash
# Full USB HIL run over iproxy (configure credentials via env vars or SSH key):
K93_HIL_HOST=127.0.0.1 K93_HIL_PORT=2224 K93_HIL_USER=root \
python3 scripts/hil_verify.py \
    --iproxy \
    --app-name K93KitDemo \
    --deb "$HOME/k93a-out/k93-appliance-kit/org.olekkut.k93kitdemo_2.0.0_iphoneos-arm.deb" \
    --max-rss-mb 25.0 \
    --previews-out /tmp/k93_previews \
    --telemetry-out /tmp/k93_telemetry \
    --require-telemetry \
    --report-json /tmp/k93_hil_report.json

# Offline JSONL secret-redaction & schema audit:
python3 scripts/hil_verify.py --audit-jsonl /tmp/k93_telemetry/

# Offline unit self-check (used in CI):
python3 scripts/hil_verify.py --self-check
```

### Pulling Telemetry Over LAN HTTP
When an appliance registers telemetry routes on `K93LANServer` (or dispatches via `handleHTTPMethod:...`):
```bash
curl -s http://<device-lan-ip>:<port>/api/telemetry/sessions
curl -s "http://<device-lan-ip>:<port>/api/telemetry/latest?limit=100"
curl -s http://<device-lan-ip>:<port>/api/telemetry/export/latest -o session.jsonl
python3 scripts/hil_verify.py --audit-jsonl session.jsonl
```
