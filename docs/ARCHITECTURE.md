# K93ApplianceKit v1.0.0 Architecture & Hardware Contracts

This document specifies the physical hardware envelopes of the 2012 Apple iPad 2 (`iPad2,4` / `K93aAP`), the 6-layer architecture of `K93ApplianceKit`, and the non-negotiable memory, GPU, VideoToolbox, TLS, and ABI contracts enforced across the SDK and automated gate suite (`scripts/k93_gates.py`).

---

## 1. Target Hardware Envelopes (`iPad2,4` / iOS 8.4.1)

Every architectural decision in `K93ApplianceKit` flows from six measured or specification-derived envelopes of the `iPad2,4` running untethered jailbroken iOS 8.4.1 (`12H321`):

| Subsystem | Hardware / OS Reality | Hard Engineering Ceiling | SDK Design Response |
| :--- | :--- | :--- | :--- |
| **SoC / CPU** | 32 nm Apple A5 (`S5L8942X`), dual-core 1.0 GHz ARM Cortex-A9 (`armv7-a`, 32-bit, NEON SIMD) | Strong NEON DSP and pure-C99 parsers; cannot software-decode 720p VP9/AV1 or compile large C++ templates/Rust | Pure C99 engines, Apple `Accelerate/vDSP` NEON FFT, hardware H.264 only, thin-client offload for multi-GB workloads |
| **GPU & Display** | PowerVR SGX543MP2 (OpenGL ES 2.0, Tile-Based Deferred Renderer); 9.7" 1024x768 132 PPI 1x IPS LCD (4:3, square corners) | 786,432 px/frame (3.00 MB RGBA8888, 1.12 MB NV12); TBDR severely penalizes offscreen FBO passes; live blur disabled on iPad 2 | Zero offscreen CoreAnimation shadows, zero `UIVisualEffectView`, pre-baked 9-slice templates (32 KB), 1x integer pixel snapping, batched GLES2 |
| **Memory & Jetsam** | 512 MB LPDDR2 shared RAM; XNU `memorystatus_jld_eval_period_msecs = 8000` | ~160-200 MB OS/SpringBoard baseline; ~140-180 MB safe ceiling; **target < 25-40 MB steady-state RSS** | 3-Tier `K93MemoryCoordinator`, bounded ring buffers, 1x `ImageIO` thumbnail decode, zeroed `NSURLCache`, clipped 0-KB-retained modal backdrops |
| **Wi-Fi & Radios** | Broadcom BCM4329 dual-band 2.4/5 GHz 802.11a/b/g/n (1x1 SISO, 20 MHz); Bluetooth 2.1+EDR (no BLE 4.0) | 65 Mbps PHY; **~45 Mbps sustainable ceiling** (~5.6 MB/s); 5 GHz strongly preferred for low jitter | H.264 4:2:0 streams (2.8-12 Mbps), single shared encoder for IP camera fan-out, VGA15 MJPEG cap, 1.024 Msps `rtl_tcp` cap |
| **Video & Cameras** | Public `VideoToolbox` & `AVSampleBufferDisplayLayer` (iOS 8.0+); rear 720p30 / front VGA30 | Hardware H.264 decode up to 1080p30 High L4.1, hardware encode up to 720p30 Baseline/Main; zero hardware HEVC/VP9/AV1 | `K93H264Parser` Annex-B -> 4-byte AVCC framing, zero-copy display layer / `CVOpenGLESTextureCache` NV12, `-12909`/`kVTInvalidSessionErr` auto-recovery |
| **OS / ABI / TLS** | iOS 8.4.1 `SecureTransport` (no TLS 1.3, expired roots); 2014 `/usr/lib/libc++.dylib`; no Rust `armv7-apple-ios` | System HTTPS fails on Let's Encrypt/modern TLS 1.3; C++17 runtime symbols crash at `dyld` launch; iOS 9+ APIs missing | Static **Mbed TLS 3.6.8** + updatable Mozilla CA PEM bundle; strict Pure C99 + ObjC ARC (zero C++17); strict iOS 8.0 deployment target |

---

## 2. Six-Layer SDK Architecture

`K93ApplianceKit` is organized into six strict dependency layers. Lower layers never import higher layers, and Layers 1, 3 (C core), 4 (C core), and 5 (tokens + Markdown) are 100% pure C99 with zero Apple framework imports.

### Layer 1: Pure-C99 Portable Core (`src/core/`, `third_party/`)
- **`K93RingBuffer`**: Lock-free-friendly `K93ByteRing` (overflow-safe `size_t` math, zero heap churn after init) and `K93FrameRing` (bounded GOP/packet ring with `pts_us`, keyframe/SPS-PPS flags, oldest-frame eviction, and multi-reader `K93FrameCursor` fan-out).
- **`K93JSON`**: Thin safe facade over `yyjson` adding typed getters, nested dot-path lookup, JSON-RPC 2.0 request/response/notification framing, and a bounded `K93NDJSONScanner` for streaming TCP/SSE/LSP payloads.
- **`K93Crypto`**: Dual-backend cryptography using Mbed TLS 3.6.8 when `HAVE_MBEDTLS=1` and a standalone pure-C99 implementation on Linux x86_64 host tests. Provides SHA-256, SHA-1, MD5, HMAC-SHA256, constant-time `k93_ct_memcmp`, Hex/Base64/Base64URL, KeeneticOS `<= 5.1.8` challenge hashing, MTProto 2.0 AES-256-IGE, AES-256-GCM authenticated encryption, and CSPRNG bytes.
- **`K93SQLite`**: Standardized appliance SQLite opener (`WAL`, `synchronous=NORMAL`, `temp_store=MEMORY`, negative KiB `cache_size` cap, `foreign_keys=ON`), transactional `PRAGMA user_version` migration runner, memory release helper, UTF-8 ASCII/diacritic folder for FTS4, and `write -> fsync -> rename` atomic file replacement.

### Layer 2: Jetsam Survival & 24/7 Kiosk Runtime (`src/runtime/`)
- **`K93MemoryCoordinator`**: Singleton Jetsam guard tracking live and peak Mach `task_info(MACH_TASK_BASIC_INFO)` RSS against a configurable budget (default 30 MB). Registers named, prioritized cleanup handlers dispatched across three escalation tiers:
  - **Tier 1 (Soft Trim)**: Evict LRU caches (image thumbnails, transient parse caches), drop `NSURLCache`, run `sqlite3_release_memory`.
  - **Tier 2 (Background / Pressure)**: Purge all decoded bitmaps, glass templates, GPU texture caches, and non-active scrollback/buffers.
  - **Tier 3 (Emergency / Imminent Jetsam)**: Release every non-essential allocation and emit warning callbacks so active appliances degrade gracefully instead of being killed.
- **`K93ImageDecoder`**: Enforces 1x decode-time downsampling via `CGImageSourceCreateThumbnailAtIndex` (`kCGImageSourceShouldCache: @NO`, `kCGImageSourceShouldCacheImmediately: @YES`) with optional opaque BGRX bitmap pre-decoding and a byte-budgeted LRU `K93ImageCache` wired to `K93MemoryCoordinator`.
- **`K93KioskController`**: Manages 24/7 wall-mount operation (`idleTimerDisabled`, smooth/scheduled screen dimming & blackout, battery percentage/charging telemetry with 30%-80% Li-Po protection callbacks, exponential reconnect backoff with jitter, `en0` IPv4 discovery, and uptime).
- **`K93KVStore` & `K93PluginRegistry`**: Atomic JSON persistence for appliance settings and modular feature/engine toggles.

### Layer 3: Immortal TLS 1.3 & Protocol Networking (`src/net/`)
- **`K93CABundle`**: Embedded Mozilla NSS Root CA PEM store decoupled from app-specific directories (`certs_dir` parameter), paired with strict pure-C99 PEM validation (`k93_ca_validate_pem`) before any override swap.
- **`K93TLSStream`**: Unified POSIX TCP + Mbed TLS 3.6.8 TLS 1.2/1.3 client/server socket abstraction supporting SNI, ALPN, custom CA chains, leaf SHA-256 certificate fingerprint inspection/pinning, timeouts, and an explicit opt-in `allow_self_signed` flag (fail-closed by default!).
- **`K93HTTPParser`**: Bounds-checked streaming HTTP/1.1 request/response parser with chunked decoding, `miniz` gzip/deflate decompression, streaming `multipart/form-data` parsing, URL utilities, and Basic + RFC 7616/2617 Digest authorization builders.
- **`K93SSEParser`, `K93WebSocket`, `K93MQTTClient`**: Pure-C99 protocol codecs running directly over `K93TLSStream` with strict max-frame/max-event memory caps.
- **`K93LANServer`**: Hardened embedded POSIX HTTP/1.1 + WebSocket server featuring path-traversal sanitization (`..`, null bytes, backslashes, double-encoding rejection), 16 KB header cap, bounded body cap, per-connection timeouts, optional Bearer authentication, and a **`127.0.0.1` -> remote TLS 1.3 loopback proxy** enabling iOS 8's `AVPlayer` to play modern HTTPS media streams.
- **`K93NetClient`**: Async GCD Objective-C facade offering HTTP requests with redirect caps, **15-20 Hz coalesced SSE delivery** (preventing CoreText layout thrash on fast AI token streams), and zero-restart CA bundle updates.

### Layer 4: Hardware GPU, VideoToolbox, Audio, MIDI & NEON DSP (`src/gpu/`, `src/video/`, `src/audio/`)
- **`K93GLESContext`**: Safe `CAEAGLLayer` (`opaque = YES`, 1.0 scale, RGBA8) + `EAGLContext(kEAGLRenderingAPIOpenGLES2)` manager with `CADisplayLink` frame-rate pacing and **mandatory `glFinish()` + render pause on `UIApplicationWillResignActiveNotification` / `DidEnterBackgroundNotification`**.
- **`K93GLESFramebufferRenderer`**: Single persistent RGBA8/BGRA8 OpenGL ES 2.0 texture updated strictly via `glTexSubImage2D` dirty rectangles, supporting nearest/bilinear filtering and pan/zoom matrices.
- **`K93TerminalCore` & `K93GLESTerminalView`**: Pure-C99 `libvterm` engine (default 128x49 cells, configurable 2,000-line scrollback ~3 MB, dirty-row bitmap) rendered in **2 batched OpenGL ES 2.0 draw calls** from a single **512x512 `GL_ALPHA` (256 KB VRAM)** CoreText monospace glyph atlas.
- **`K93GLESNV12Renderer`**: Zero-copy `CVOpenGLESTextureCacheCreateTextureFromImage` Y (`GL_LUMINANCE`) + UV (`GL_LUMINANCE_ALPHA`) BT.601/BT.709 fragment shader for VideoToolbox NV12 frames.
- **`K93H264Parser`, `K93H264Decoder`, `K93H264Encoder`**: Zero-copy Annex-B NAL parsing, Annex-B <-> 4-byte AVCC conversion, 188-byte in-memory MPEG-TS muxer (zero NAND flash wear for LL-HLS), RFC 6184 Single/FU-A RTP packetizer, dual-mode hardware decoder (`AVSampleBufferDisplayLayer` + `VTDecompressionSession`), and single shared hardware `VTCompressionSession` feeding `K93FrameRing`.
- **`K93DSP`, `K93AudioEngine`, `K93MIDIClient`**: Radix-2 FFT + Hann window + dBFS spectrum + resampler + I/Q converter (Accelerate `vDSP` NEON on iOS, bit-compatible C99 Cooley-Tukey on host), `AudioQueue` playback/capture over `K93ByteRing`, and CoreMIDI `MIDINetworkSession` (rtpMIDI) + UDP OSC codec.

### Layer 5: Zero-FBO 60-FPS UI & CoreText Widgets (`src/ui/`)
- **`K93ThemeTokens.h` & `K93Theme`**: 5 calibrated 1x IPS LCD themes (`Day`, `Sepia`, `E-Ink`, `Night IPS`, `Warm Night`) with universal semantic/chart/code tokens and pure-C99 WCAG 2.1 contrast math verified in CI.
- **`K93GlassAssetFactory` & `K93FrostedBackdrop`**: 32 KB pre-baked 9-slice specular glass cache (`capsule`, `sheet`, `pill`, `card`, `popover`), opaque fallback for E-Ink & Reduce Transparency, 40+ crisp 1x integer-snapped CoreGraphics vector icons, and clipped 1/4-res `vImageBoxConvolve_ARGB8888` modal backdrops (0 KB retained on dismiss).
- **`K93OverlayViewController`**: Drop-in modal hierarchy (`K93AlertSheetController`, `K93MenuSheetController`, `K93NumberPickerSheetController`, `K93TextInputSheetController`, `K93ToastView`) keeping the underlying screen sharp with zero `UIAlertController`.
- **`K93ApplianceShellViewController` & `K93KeyboardAccessoryBar`**: Floating top specular capsule tab bar (1..6 tabs, landscape/portrait safe, `Cmd+1..6` shortcuts) and programmable 44 px keyboard accessory bar with sticky `CTRL`/`ALT` modifiers.
- **`K93MarkdownRenderer` & `K93RichTextView`**: Pure-C99 `md4c` parser producing flat, bounded `K93MDBlock` + `K93MDSpan` arrays rendered natively via CoreText in recycled `UITableView` cells.
- **`K93DashboardGridView` & `K93DiagnosticsViewController`**: Declarative integer-snapped 12x8 dashboard grid (`K93MetricTileView`, `K93SparklineView`, `K93ArcGaugeView`, `K93StatusBadgeView`) and universal Mach RSS / Immortal TLS diagnostics screen.

### Layer 6: Build SDK, Scaffolder & Automated Gates (`make/`, `scripts/`, `sysroot/`)
- **`make/k93kit.mk`**: 15-line drop-in Makefile SDK handling `armv7-apple-ios8.0` compilation, opt-in feature flags (`K93_USE_*`), static library linking, `ldid -S` fake-signing, resource bundling, and `fakeroot dpkg-deb -Zgzip` packaging.
- **`scripts/k93-new-app.py`**: Generates complete, zero-warning `.app` + `.deb` projects across 4 templates (`shell`, `dashboard`, `terminal`, `kiosk`).
- **`scripts/k93_gates.py`**: Automated 10-gate static, ABI, anti-slop, binary (`nm`/`strings`/`otool`), and privacy verification suite.

---

## 3. Non-Negotiable Engineering Contracts

### Memory Contract (512 MB Jetsam Survival)
1. **Steady-State Target**: Stay under **25-40 MB RSS**; demo self-test enforces **Peak RSS < 25.0 MB**.
2. **Decode-Time 1x Downsampling**: Never decode unscaled remote/camera JPEGs/PNGs. All images flow through `K93ImageDecoder` using `CGImageSourceCreateThumbnailAtIndex` with `kCGImageSourceShouldCache: @NO` and `kCGImageSourceShouldCacheImmediately: @YES`. Never use iOS 9's subsample factor key.
3. **Bounded Buffers Everywhere**: Every ring buffer (`K93ByteRing`, `K93FrameRing`), scrollback buffer (`K93TerminalCore`), SSE event accumulator (`K93SSEParser`), WebSocket reassembler, HTTP header/body buffer, and SQLite page cache has an explicit byte ceiling.
4. **Zero Retained Modal Bitmaps**: `K93FrostedBackdrop` crops strictly to the modal card bounds at 1/4 resolution and drops to **0 KB** immediately on dismiss.
5. **Zero Unmanaged System Caches**: `K93MemoryCoordinator` zeroes `[NSURLCache sharedURLCache]` memory capacity and calls `sqlite3_release_memory()` automatically under pressure.

### PowerVR SGX543MP2 GPU Contract
1. **Zero Offscreen FBO Passes in Scrolling UI**: CoreAnimation drop shadows and dynamic `masksToBounds + cornerRadius` on scrolling cells trigger full-tile render-target switches on TBDR silicon. Use `K93GlassAssetFactory` pre-baked 9-slice assets and opaque layer backgrounds instead.
2. **Zero Live Blur**: Never instantiate Apple's visual effect blur views (iPad 2 disables hardware blur on iOS 8 and falls back poorly).
3. **Zero WebKit**: Never embed legacy or modern WebView engines for Markdown, dashboards, or terminals. Use CoreText (`K93RichTextView`), `CAShapeLayer` (`K93DashboardGridView`), or OpenGL ES 2.0 (`K93GLESTerminalView`, `K93GLESFramebufferRenderer`).
4. **Mandatory Background `glFinish()`**: Every OpenGL ES 2.0 view MUST pause its `CADisplayLink` and flush via `glFinish()` inside `UIApplicationWillResignActiveNotification` / `DidEnterBackgroundNotification`. Issuing a single GLES draw call from the background causes iOS 8 to terminate the process with a GPU execution fault.

### VideoToolbox Hardware H.264 Contract
1. **Strict AVCC Framing**: Annex-B start codes (`00 00 01` / `00 00 00 01`) MUST be rewritten into 4-byte big-endian AVCC length headers via `K93H264Parser` before building `CMBlockBuffer` / `CMSampleBuffer` (raw Annex-B fails with `-12909` `kVTVideoDecoderBadDataErr`).
2. **Zero B-Frames for Low Latency**: `K93H264Encoder` configures `RealTime = YES` and `AllowFrameReordering = NO` (`Baseline 3.1` or `Main AutoLevel`), extracting SPS/PPS on every IDR frame for mid-stream client joins.
3. **Foreground Session Recovery**: iOS 8 invalidates VideoToolbox hardware sessions across background/foreground transitions (`kVTInvalidSessionErr` / `-12909`). `K93H264Decoder` automatically tears down and rebuilds the session on the next SPS/PPS + IDR.
4. **Single-Encoder Fan-Out**: Multi-protocol IP camera apps share ONE `VTCompressionSession` writing into one `K93FrameRing` (e.g. 2.25 MB for 6 seconds at 3 Mbps), consumed independently by RTSP, LL-HLS, RTMP, and WebRTC cursors.

### Immortal TLS & Security Contract
1. **Fail-Closed Verification by Default**: `K93TLSStream` verifies server certificates against the Mbed TLS 3.6.8 Mozilla CA chain and hostname SNI unless the caller explicitly sets `allow_self_signed = true` for a LAN homelab device.
2. **Validated Atomic CA Hot-Reload**: `K93NetClient` validates downloaded PEM bundles with `k93_ca_validate_pem()` (minimum cert count + valid X.509 DER structure) before atomic file swap and live Mbed TLS chain reload.
3. **Hardened Embedded Server**: `K93LANServer` rejects `..`, backslashes, null bytes, and double-encoded path traversals, caps headers at 16 KB, caps request bodies, and applies per-connection timeouts.
4. **32-Bit ARMv7 Safety**: All C99 parsers check `size_t` arithmetic against 32-bit overflow before allocation, avoid unaligned packed pointer casts, and compile cleanly with `-std=c99 -Wall -Wextra -Werror` on both `clang` and `gcc`.
