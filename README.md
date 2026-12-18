# K93ApplianceKit v1.1.0

**Universal C99 + Objective-C SDK, armv7 static library sysroot, build system, scaffolder, and showcase app for turning the 2012 Apple iPad 2 (`iPad2,4` / `K93aAP`, jailbroken iOS 8.4.1) into 60-FPS, sub-40 MB RSS modern hardware appliances.**

---

## Overview

`K93ApplianceKit` distills the proven low-memory, zero-WebKit, zero-FBO engineering patterns of `K93Reader` (18.59 MB peak RSS on physical 512 MB silicon) into a modular, drop-in static SDK for building any single-purpose iPad 2 appliance:

- **Modern TLS 1.3 & Network Protocols** over static Mbed TLS 3.6.8 with an embedded, live-updatable Mozilla Root CA PEM bundle (bypassing iOS 8.4.1's expired SecureTransport trust store).
- **Zero-FBO 60-FPS Specular Glass UI** built on pre-baked 9-slice templates (32 KB RAM), integer-snapped 1x CoreGraphics vector icons (40+ glyphs), clipped one-shot `vImage` frosted backdrops (0 KB retained on dismiss), and a complete `UIAlertController`-free modal suite.
- **CoreText Native Markdown** (`md4c` + recycled `UITableView`) with GFM tables, task lists, collapsible `<thinking>` reasoning cards, and horizontally scrollable code blocks with 1-tap Copy.
- **PowerVR SGX543MP2 OpenGL ES 2.0 Engines** with mandatory background `glFinish()` pause safety: 2-draw-call `libvterm` 128x49 ANSI/256-color/truecolor terminal (256 KB `GL_ALPHA` glyph atlas), `glTexSubImage2D` dirty-rectangle framebuffer renderer, and zero-copy `CVOpenGLESTextureCache` NV12 video renderer.
- **Apple A5 Hardware H.264 VideoToolbox + CoreAudio + CoreMIDI + NEON vDSP** engines for zero-copy hardware decode/encode, Annex-B/AVCC conversion, 188-byte in-memory MPEG-TS muxing, RFC 6184 RTP FU-A packetization, low-latency PCM audio queues, rtpMIDI/OSC, and radix-2 FFT.
- **Strict Pure-C99 Portability Boundary** where every core parser, crypto primitive, ring buffer, network stack, Markdown parser, terminal core, H.264 parser, and DSP routine compiles warning-free on Linux x86_64 (`clang` and `gcc` with `-std=c99 -Wall -Wextra -Werror`) and cross-compiles cleanly to `armv7-apple-ios8.0`.

---

## Architecture Diagram

```
+-----------------------------------------------------------------------------+
|  Your Appliance App  (K93KitDemo.app / SSH / AI / Dashboard / Camera / IDE) |
+-----------------------------------------------------------------------------+
| Layer 6: App Shell & Scaffolding                                            |
|   K93ApplianceShellViewController  |  K93DiagnosticsViewController          |
|   make/k93kit.mk (15-line Makefile)|  scripts/k93-new-app.py & k93_gates.py |
+-----------------------------------------------------------------------------+
| Layer 5: Zero-FBO 60-FPS UI & CoreText Widgets                              |
|   K93Theme / K93ThemeTokens (5 WCAG 2.1 themes) | K93GlassAssetFactory      |
|   K93OverlayViewController (Alert/Menu/NumberPicker/TextInput/Creds/Toast)  |
|   K93RichTextView + K93MarkdownRenderer (md4c)  | K93DashboardGridView 12x8 |
|   K93KeyboardAccessoryBar + K93HardwareKeyRouter                            |
+-----------------------------------------------------------------------------+
| Layer 4: Hardware GPU, VideoToolbox, Audio, MIDI & NEON DSP                 |
|   K93GLESContext (background-safe) | K93GLESTerminalView + K93TerminalCore  |
|   K93GLESFramebufferRenderer       | K93GLESNV12Renderer                    |
|   K93H264Parser (Annex-B/AVCC/TS/RTP) | K93H264Decoder & K93H264Encoder     |
|   K93DSP (vDSP NEON / C99 FFT)     | K93AudioEngine | K93MIDIClient (OSC)   |
+-----------------------------------------------------------------------------+
| Layer 3: Immortal TLS 1.3 & Protocol Networking                             |
|   K93CABundle (Mozilla PEM + validator) | K93TLSStream (Mbed TLS 3.6.8)     |
|   K93HTTPParser (chunked/gzip/multipart/Digest) | K93SSEParser              |
|   K93WebSocket (RFC 6455 WS/WSS)  | K93MQTTClient (3.1.1 QoS 0/1)           |
|   K93LANServer (hardened HTTP/WS + 127.0.0.1 TLS loopback proxy)            |
|   K93NetClient (async GCD + 15-20 Hz SSE delta coalescing)                  |
+-----------------------------------------------------------------------------+
| Layer 2: Jetsam Survival & 24/7 Kiosk Runtime                               |
|   K93MemoryCoordinator (3-Tier + Mach RSS) | K93ImageDecoder (1x LRU cache) |
|   K93KioskController (dimming/battery/backoff) | K93KVStore | K93PluginReg  |
+-----------------------------------------------------------------------------+
| Layer 1: Pure-C99 Portable Core & Vendored Static Libraries                 |
|   K93RingBuffer (Byte + Frame GOP Ring) | K93JSON (DOM/JSON-RPC/NDJSON)     |
|   K93Crypto (SHA/HMAC/AES-256-IGE/GCM/Keenetic) | K93SQLite (WAL/FTS/migr)  |
|   third_party: yyjson | md4c | libvterm | miniz  +  prebuilt Mbed TLS 3.6.8 |
+-----------------------------------------------------------------------------+
| Target Silicon: Apple A5 (S5L8942X, dual Cortex-A9 armv7 NEON), SGX543MP2,  |
|                 512 MB LPDDR2, 1024x768 1x IPS LCD, jailbroken iOS 8.4.1    |
+-----------------------------------------------------------------------------+
```

---

## 60-Second Quickstart

### 1. Verify the Cross-Compilation Sysroot

```bash
./sysroot/scripts/verify_sysroot.sh
```

This checks the iOS 9.3 SDK (`-mios-version-min=8.0`), Darwin `cctools` (`ld`, `ar`, `ranlib`, `nm`, `otool`, `strip`), `ldid`, and prebuilt `armv7` static Mbed TLS 3.6.8 archives.

### 2. Build the SDK, Demo App, and `.deb` Package

```bash
flock /tmp/k93-kit-build.lock make deb
```

Artifacts produced:
- `build/libK93ApplianceKit.a` -- compiled `armv7` static SDK archive
- `build/libK93ThirdParty.a` -- compiled `armv7` static `yyjson` + `md4c` + `libvterm` + `miniz`
- `build/K93KitDemo.app` -- signed reference showcase & self-test app
- `$HOME/k93a-out/k93-appliance-kit/org.olekkut.k93kitdemo_1.1.0_iphoneos-arm.deb`

### 3. Run All Host C99 Unit Tests, Static Gates, and Scaffolder Smoke Test

```bash
flock /tmp/k93-kit-build.lock python3 tests/run_host_tests.py
```

This compiles and executes all 6 C99 unit test suites under **both `clang` and `gcc`** (`-std=c99 -Wall -Wextra -Werror`), runs all 10 static/ABI/anti-slop/privacy/binary gates (`scripts/k93_gates.py`), and scaffolds + cross-compiles a brand-new `armv7` `.app` + `.deb` in a temporary directory.

### 4. Scaffold a New iPad 2 Appliance in One Command

```bash
python3 scripts/k93-new-app.py \
  --name K93Terminal \
  --pkg org.olekkut.k93terminal \
  --out /tmp/K93Terminal \
  --template terminal

cd /tmp/K93Terminal
flock /tmp/k93-kit-build.lock make deb
```

Supported `--template` presets: `shell`, `dashboard`, `terminal`, `kiosk`. Every generated project includes a ~15-line `Makefile` powered by `make/k93kit.mk`, `Info.plist`, `DEBIAN/control`, crisp 1x icons, a ready-to-extend `RootController`, and a local self-test harness.

---

## Feature Matrix

| Layer | Module | Language | Host x86_64 Tested | Key Capabilities |
| :--- | :--- | :---: | :---: | :--- |
| **Core** | `K93RingBuffer` | Pure C99 | Yes (`clang`+`gcc`) | Zero-alloc byte ring + variable-size GOP frame ring with multi-reader cursors |
| **Core** | `K93JSON` | Pure C99 | Yes (`clang`+`gcc`) | `yyjson` DOM/dot-path helpers, JSON-RPC 2.0 codec, bounded NDJSON stream scanner |
| **Core** | `K93Crypto` | Pure C99 | Yes (`clang`+`gcc`) | SHA-256/SHA-1/MD5/HMAC, Base64/Base64URL/Hex, constant-time compare, Keenetic auth hash, AES-256-IGE (MTProto 2.0), AES-256-GCM |
| **Core** | `K93SQLite` | Pure C99 | Yes (`clang`+`gcc`) | WAL + bounded page cache pragmas, transactional `user_version` migrations, UTF-8 ASCII folding, atomic file write |
| **Runtime** | `K93MemoryCoordinator` | ObjC ARC | iOS Silicon | 3-Tier Jetsam defense, Mach RSS + Peak RSS telemetry, auto `NSURLCache` zeroing & SQLite cache release |
| **Runtime** | `K93ImageDecoder` | ObjC ARC | iOS Silicon | 1x `CGImageSourceCreateThumbnailAtIndex` downsampling, opaque BGRX pre-decode, byte-bounded LRU cache |
| **Runtime** | `K93KioskController` | ObjC ARC | iOS Silicon | 24/7 `idleTimerDisabled`, scheduled brightness/blackout, battery 30-80% charge window alerts, jittered backoff, LAN IPv4 |
| **Runtime** | `K93KVStore`, `K93PluginRegistry` | ObjC ARC | iOS Silicon | Power-loss-safe atomic JSON KV store + feature/module toggle registry |
| **Network** | `K93CABundle` | Pure C99 | Yes (`clang`+`gcc`) | Embedded Mozilla CA PEM roots, strict PEM validator, live hot-reload from user cert dir |
| **Network** | `K93TLSStream` | Pure C99 | Yes (`clang`+`gcc`) | TCP + Mbed TLS 3.6.8 TLS 1.2/1.3 client/server, SNI, ALPN, leaf SHA-256 pinning, explicit LAN self-signed opt-in |
| **Network** | `K93HTTPParser` | Pure C99 | Yes (`clang`+`gcc`) | Streaming HTTP/1.1, chunked transfer, `miniz` gzip/deflate, bounded multipart parser, Basic & RFC 7616/2617 Digest auth |
| **Network** | `K93SSEParser` | Pure C99 | Yes (`clang`+`gcc`) | Zero-copy incremental SSE parser for Claude/Gemini streaming with max event cap |
| **Network** | `K93WebSocket` | Pure C99 | Yes (`clang`+`gcc`) | RFC 6455 WS/WSS handshake, masking, fragmented frame reassembly, ping/pong/close |
| **Network** | `K93MQTTClient` | Pure C99 | Yes (`clang`+`gcc`) | MQTT 3.1.1 over TCP/MQTTS: CONNECT/LWT, QoS 0/1 PUBLISH/PUBACK, SUBSCRIBE, `+`/`#` wildcard matching |
| **Network** | `K93LANServer` | Pure C99 | Yes (`clang`+`gcc`) | Hardened POSIX HTTP/WS server, strict path-traversal guard, Bearer auth, `127.0.0.1` -> remote TLS 1.3 loopback proxy |
| **Network** | `K93NetClient` | ObjC ARC | iOS Silicon | Async GCD HTTP client, 15-20 Hz coalesced SSE streaming, atomic CA bundle updater |
| **UI** | `K93ThemeTokens` & `K93Theme` | C99 + ObjC | Yes (`clang`+`gcc`) | 5 calibrated IPS LCD themes (Day, Sepia, E-Ink, Night IPS, Warm Night) with mathematically verified WCAG 2.1 contrast |
| **UI** | `K93GlassAssetFactory` & `K93FrostedBackdrop` | ObjC ARC | iOS Silicon | 32 KB 9-slice specular glass cache, 40+ crisp 1x vector icons, clipped 1/4-res `vImage` modal blur (0 KB post-dismiss) |
| **UI** | `K93OverlayViewController` | ObjC ARC | iOS Silicon | Zero-`UIAlertController` modal system: Alert, Menu, NumberPicker (dark-readable wheel), TextInput, Toast |
| **UI** | `K93ApplianceShellViewController` | ObjC ARC | iOS Silicon | Floating specular capsule tab shell (1..6 tabs), kiosk fullscreen hide/show, hardware `Cmd+1..6` shortcuts |
| **UI** | `K93KeyboardAccessoryBar` | ObjC ARC | iOS Silicon | Programmable 44 px accessory bar (Terminal/Code/AI/Custom presets, sticky CTRL/ALT) + Bluetooth `UIKeyCommand` router |
| **UI** | `K93MarkdownRenderer` & `K93RichTextView` | C99 + ObjC | Yes (`clang`+`gcc`) | `md4c` CommonMark + GFM tables/tasklists + collapsible `<thinking>` + CoreText recycled `UITableView` + 1-tap code Copy |
| **UI** | `K93DashboardGridView` | ObjC ARC | iOS Silicon | Integer-snapped 12x8 grid (`K93MetricTileView`, `K93SparklineView`, `K93ArcGaugeView`, `K93StatusBadgeView`) |
| **UI** | `K93DiagnosticsViewController` | ObjC ARC | iOS Silicon | Drop-in Mach RSS telemetry, Memory Tier stress controls, battery/IP/uptime cards, Immortal TLS CA updater |
| **GPU** | `K93GLESContext` | ObjC ARC | iOS Silicon | Safe `CAEAGLLayer` + GLES2 FBO, `CADisplayLink` frame cap, mandatory `glFinish()` background pause |
| **GPU** | `K93GLESFramebufferRenderer` | ObjC ARC | iOS Silicon | Persistent RGBA8/BGRA8 texture with `glTexSubImage2D` dirty-rect uploads & pan/zoom |
| **GPU** | `K93TerminalCore` & `K93GLESTerminalView` | C99 + ObjC | Yes (`clang`+`gcc`) | `libvterm` VT220/256-color/truecolor, bounded scrollback, 256 KB `GL_ALPHA` glyph atlas, 2-draw-call 60-FPS renderer |
| **GPU** | `K93GLESNV12Renderer` | ObjC ARC | iOS Silicon | Zero-copy `CVOpenGLESTextureCache` Y+UV BT.601/BT.709 NV12 shader renderer |
| **Video** | `K93H264Parser` | Pure C99 | Yes (`clang`+`gcc`) | Annex-B NAL iterator, Annex-B <-> 4-byte AVCC converter, 188-byte MPEG-TS muxer, RFC 6184 RTP Single/FU-A packetizer |
| **Video** | `K93H264Decoder` & `K93H264Encoder` | ObjC ARC | iOS Silicon | Hardware `AVSampleBufferDisplayLayer` + `VTDecompressionSession` + single shared `VTCompressionSession` GOP ring fan-out |
| **Audio/DSP** | `K93DSP` | Pure C99 | Yes (`clang`+`gcc`) | Radix-2 FFT (Apple `Accelerate/vDSP` NEON on iOS, Cooley-Tukey on host), Hann window, dBFS spectrum, resampler, I/Q |
| **Audio/MIDI** | `K93AudioEngine`, `K93MIDIClient` | ObjC ARC | iOS Silicon | CoreAudio `AudioQueue` playback/capture via `K93ByteRing`, CoreMIDI `MIDINetworkSession` (rtpMIDI) + UDP OSC codec |

---

## Live On-Device Testing & Preview Capture

`K93KitDemo.app` supports three runtime modes on physical `iPad2,4` hardware:

```bash
# 1. Interactive 4-tab showcase app (launch from SpringBoard)
# 2. Automated 80+ assertion live silicon self-test suite (prints PASS/FAIL + Peak RSS)
/Applications/K93KitDemo.app/K93KitDemo --self-test

# 3. Headless live UI preview capture (renders 6 1024x768 PNGs covering Day, Night IPS,
#    CoreText Markdown, GLES2 Terminal + Keybar, NumberPicker, and Diagnostics)
/Applications/K93KitDemo.app/K93KitDemo --render-previews /tmp/k93kit-previews
```

---

## Documentation

- [Architecture & Hardware Contracts](docs/ARCHITECTURE.md) -- Apple A5 / SGX543MP2 / 512 MB Jetsam envelopes, 6-layer architecture, and mandatory GPU/VideoToolbox/TLS/Memory rules.
- [Appliance Cookbook](docs/APP_COOKBOOK.md) -- Concrete wiring recipes for SSH/Terminal, Claude & Gemini AI clients, Home Assistant/Prometheus dashboards, Multi-Protocol IP Camera, Keenetic Router, RDP/VNC/Moonlight, Audio/MIDI/SDR, Offline ZIM, and Thin-IDEs.
- [K93Reader Migration Plan](docs/K93READER_MIGRATION.md) -- Low-risk step-by-step roadmap to rebase `K93Reader` onto `K93ApplianceKit` without losing features or regressing its 18.59 MB peak RSS.
- [Sysroot & Optional Static Libraries](sysroot/README.md) -- Toolchain verification and reproducible `armv7` build recipes for `libzstd`, `libssh 0.12.x`, `libcurl`, `libsodium`, `libjpeg-turbo`, `PocketPy v2`, `PicoC`, `Wasm3`, and `TinySoundFont`.
- [Third-Party Provenance Manifest](third_party/MANIFEST.md) -- Pinned upstream versions, licenses, and SHA-256 digests.

---

## Licenses

- **K93ApplianceKit** core SDK, demo, tests, and scripts: MIT License.
- **Vendored pure-C99 libraries** (full license texts in `third_party/<lib>/LICENSE`):
  - `yyjson`: MIT License
  - `md4c`: MIT License
  - `libvterm`: MIT License
  - `miniz`: MIT License
- **External prebuilt TLS library** (linked from sysroot):
  - `Mbed TLS 3.6.8`: Apache-2.0 OR GPL-2.0-or-later (used under Apache-2.0)
- **Embedded Mozilla Root CA Bundle**: MPL-2.0 (derived from Mozilla NSS `certdata.txt`).
