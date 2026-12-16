# K93ApplianceKit v1.0.0 App Cookbook

Concrete, copy-and-adapt blueprints showing how to assemble nine distinct 2026 iPad 2 hardware appliances on top of `K93ApplianceKit` while staying under 18-48 MB RSS and 60 FPS.

---

## Recipe 1: Modern SSH / SFTP / Serial Terminal (`24-35 MB RSS`)

**Kit Modules:** `K93ApplianceShellViewController`, `K93GLESTerminalView`, `K93TerminalCore` (`libvterm`), `K93KeyboardAccessoryBar`, `K93KVStore`, `K93OverlayViewController`
**Optional Sysroot Library:** `libssh 0.12.x` (`WITH_MBEDTLS=ON` + built-in Ed25519 + ChaCha20-Poly1305; see `sysroot/scripts/build_optional_libs.sh`)

### Architecture
1. Scaffold with `--template terminal`:
   ```bash
   python3 scripts/k93-new-app.py --name K93SSH --pkg org.olekkut.k93ssh --out /tmp/K93SSH --template terminal
   ```
2. Enable `K93_USE_GLES2=1 K93_USE_VTERM=1 K93_USE_MBEDTLS=1` in the app `Makefile` and link `libssh.a`.
3. Configure `K93GLESTerminalView` at 128x49 cells (landscape 1024x768, 8x15 px 1x cells) with a 2,000-line scrollback cap (~3 MB RAM) and attach `K93KeyboardAccessoryBar` preset `Terminal` (`ESC`, `TAB`, sticky `CTRL`/`ALT`, arrows, `/`, `|`, `~`).
4. Run `libssh` channel I/O on a dedicated GCD serial queue using non-blocking `poll()`:
   - Incoming SSH stdout bytes -> `k93_terminal_feed()` -> set dirty-row bitmap -> `K93GLESTerminalView` renders in 2 batched GLES2 draw calls at 60 FPS.
   - Touch/accessory-bar/Bluetooth `UIKeyCommand` input -> `k93_terminal_encode_key()` -> `ssh_channel_write()`.
5. For hardware serial racks, swap `libssh` with `K93TLSStream` plain TCP connected to a LAN `ser2net` daemon (or jailbroken 30-pin UART if enabled).
6. Store host profiles in `K93KVStore` and prompt for passphrases using `K93TextInputSheetController` (`secureEntry = YES`).

---

## Recipe 2: Native Claude & Gemini Frontier AI Client (`18-32 MB RSS`)

**Kit Modules:** `K93NetClient` (TLS 1.3 + coalesced SSE), `K93SSEParser`, `K93JSON`, `K93MarkdownRenderer` (`md4c`), `K93RichTextView`, `K93SQLite` (WAL + FTS4 history), `K93ImageDecoder`, `K93AudioEngine`, `K93KeyboardAccessoryBar`

### Architecture
1. **TLS 1.3 + SSE Pipeline**: Post JSON requests via `K93NetClient` (`streamSSE:coalesceHz:onEvent:onComplete:`) with `coalesceHz = 18`. Coalescing incoming token deltas to 15-20 Hz prevents CoreText re-layout thrash while keeping streaming visually silky on 1.0 GHz Cortex-A9.
2. **2026 API Wire Rules**:
   - **Anthropic Claude (`/v1/messages`)**: Send `x-api-key`, `anthropic-version: 2026-10-21`, `"stream": true`. Omit deprecated sampling params (`temperature`, `top_p`, `top_k`) on `2026-10-21`. Parse `content_block_delta` (`text_delta` and `thinking_delta`), take `message_delta.usage.output_tokens` as cumulative (do not sum!), ignore unknown SSE event types, and pass multi-turn `thinking` blocks back unmodified.
   - **Google Gemini (`/v1beta/interactions` or `/v1beta/models/{model}:streamGenerateContent?alt=sse`)**: Send `x-goog-api-key`, target current Gemini 3/4 models (`gemini-3.8-flash`, `gemini-3.5-flash-lite`), and omit deprecated sampling parameters.
3. **Zero-WebView CoreText Rendering**: Feed accumulated Markdown (wrapping `thinking_delta` traces in `<thinking>...</thinking>`) into `K93RichTextView`. `K93MarkdownRenderer` renders headings, GFM tables, collapsible thinking cards, and horizontally scrollable fenced code blocks with 1-tap Copy.
4. **Vision & Voice**: Downscale image attachments to `<= 1024 px` via `K93ImageDecoder` before Base64 encoding (`k93_base64_encode`). Capture 16 kHz mono voice prompts via `K93AudioEngine` into `K93ByteRing`.
5. **Local Searchable History**: Store threads in `K93SQLite` with `k93_sqlite_open_appliance_db(path, 2048, &db)` (2 MB cache cap) and FTS4 indexed via `k93_utf8_fold_ascii()`.

---

## Recipe 3: Home Assistant & Prometheus 24/7 Wall Dashboard (`18-28 MB RSS`)

**Kit Modules:** `K93DashboardGridView`, `K93MetricTileView`, `K93SparklineView`, `K93ArcGaugeView`, `K93StatusBadgeView`, `K93WebSocket`, `K93MQTTClient`, `K93NetClient`, `K93JSON`, `K93KioskController`, `K93LANServer`

### Architecture
1. Scaffold with `--template dashboard` (`K93_USE_MBEDTLS=1 K93_USE_YYJSON=1`).
2. **Home Assistant Real-Time Sync**:
   - Connect `K93WebSocket` to `wss://<host>:8123/api/websocket` using a Long-Lived Access Token.
   - Subscribe selectively via `subscribe_events` (`event_type: "state_changed"`) filtered to dashboard entity IDs so the A5 never parses irrelevant household chatter.
   - Trigger switches/scenes via `call_service` JSON payloads built with `K93JSON`.
3. **Prometheus & MQTT Telemetry**:
   - Poll Prometheus `/api/v1/query` over `K93NetClient` every 5-15 seconds and append values into `K93SparklineView` (120-point ring buffer; redraws `CAShapeLayer` only on append) and `K93ArcGaugeView`.
   - Connect `K93MQTTClient` over MQTTS (TLS 1.3) to subscribe to `home/+/telemetry/#` topics using `k93_mqtt_topic_matches()`.
4. **24/7 Wall-Mount Longevity**:
   - Start `K93KioskController` with `idleTimerDisabled = YES`, nighttime screen dimming (`UIScreen.mainScreen.brightness`), and battery charge-window alerts (30%-80%): publish `UIDevice.batteryLevel` back over `K93MQTTClient` so a smart plug cycles charger power to prevent Li-Po swelling.
   - Expose a live JSON layout upload endpoint via `K93LANServer` so you can edit the 12x8 dashboard layout from a desktop browser.

---

## Recipe 4: Multi-Protocol Hardware H.264 IP Camera Server (`32-48 MB RSS`)

**Kit Modules:** `K93H264Encoder`, `K93H264Parser` (Annex-B/AVCC/MPEG-TS/RTP FU-A), `K93FrameRing`, `K93LANServer`, `K93KioskController`, `K93MemoryCoordinator`

### Architecture
1. **One Shared Hardware Encoder**: Start a single `K93H264Encoder` backed by the rear 720p30 camera (or front VGA30) configured at `Baseline 3.1` or `Main AutoLevel`, `RealTime = YES`, `AllowFrameReordering = NO` (zero B-frames), 1.5-3.0 Mbps, 1-2 s IDR interval.
2. **2.25 MB Shared GOP Ring**: Every encoded access unit (with SPS/PPS extracted on IDR frames) is pushed once into a 2.25 MB `K93FrameRing` (~6 seconds of 3 Mbps video).
3. **Zero-Extra-Encode Multi-Protocol Fan-Out** using independent `K93FrameCursor` readers:
   - **In-Memory LL-HLS (Zero NAND Flash Wear)**: Pass cursor frames through `k93_h264_avcc_to_annexb()` -> `k93_ts_write_h264_frame()` into three rotating in-RAM 2-second `.ts` buffers served via `K93LANServer` routes (`/live.m3u8`, `/seg0.ts`..`/seg2.ts`).
   - **RTSP / RTP**: Packetize cursor NALUs via `k93_rtp_packetize_nal()` (Single NAL + FU-A `<= 1400` byte MTU) and publish Base64-encoded SPS/PPS in SDP `sprop-parameter-sets`.
   - **Wi-Fi Envelope**: Keep total concurrent streams well inside BCM4329's 45 Mbps ceiling (4x 720p30 H.264 clients = ~12 Mbps = 26.7% link). If adding an HTTP MJPEG substream, cap it to VGA@15fps (~3.36 Mbps/client) and encode JPEG on demand only while a client is connected.
4. **24/7 Thermal Control**: Use `K93KioskController` to drop display brightness to `0.0` once streaming starts so the IPS backlight adds zero heat.

---

## Recipe 5: Keenetic Router & Homelab Operations Console (`16-24 MB RSS`)

**Kit Modules:** `K93NetClient`, `K93Crypto` (`k93_keenetic_challenge_hash`), `K93HTTPParser` (RFC 7616/2617 Digest), `K93JSON`, `K93DashboardGridView`, `K93OverlayViewController`

### Architecture
1. **Triple Auth Compatibility**:
   - **KeeneticOS >= 5.1.9 / 5.2+**: Send persistent Access Token in the `X-NDMA-TKN` header.
   - **KeeneticOS <= 5.1.8**: On `GET /auth` HTTP 401, extract `X-NDM-Realm` and `X-NDM-Challenge`, compute `k93_keenetic_challenge_hash(login, realm, password, challenge, outHex)` (`SHA256(challenge + MD5(login:realm:password))`), and `POST /auth`.
   - **KeenDNS Proxy (`https://<name>.keenetic.pro`)**: Static Mbed TLS 3.6.8 validates modern certificates; if the reverse proxy challenges with `WWW-Authenticate: Digest`, build the header with `k93_http_build_digest_auth()`.
2. **Native RCI Telemetry**: Poll `POST /rci/` (`{"show":{"interface":{"stat":[...]}}}`) every 1-2 s, parse with `K93JSON`, and feed WAN/LAN/WireGuard throughput directly into `K93SparklineView` and `K93MetricTileView`.
3. **Device Actions**: Present client controls (Wake-on-LAN, speed cap, block) via `K93MenuSheetController` and numeric speed limits via `K93NumberPickerSheetController`. Pair with an optional `K93GLESTerminalView` tab over `libssh` for raw NDMS/Entware CLI.

---

## Recipe 6: Remote Desktop & Wireless Monitor (VNC / RDP / Moonlight) (`20-48 MB RSS`)

**Kit Modules:** `K93GLESFramebufferRenderer` (dirty rects), `K93H264Decoder` (`AVSampleBufferDisplayLayer` + `VTDecompressionSession`), `K93GLESNV12Renderer`, `K93H264Parser`, `K93TLSStream`, `K93KeyboardAccessoryBar`
**Optional Sysroot Libraries:** `libjpeg-turbo` (NEON), `FreeRDP` (`WITH_MBEDTLS=ON`), or `moonlight-common-c`

### Architecture
1. **VNC / Dirty-Rect Path (`20-26 MB RSS`)**:
   - Allocate one persistent 1024x768 RGBA8 texture inside `K93GLESFramebufferRenderer`.
   - Decode incoming RFB Tight/ZRLE/Raw rectangles (using NEON `libjpeg-turbo` for JPEG tiles) and upload ONLY modified rectangles with `[renderer updateDirtyRect:rect pixels:buf stride:stride]` (`glTexSubImage2D`). At 15% screen churn @ 30 FPS this uses 13.5 MB/s instead of 90 MB/s.
2. **Hardware H.264 Wireless Monitor / RDPGFX AVC420 (`26-48 MB RSS`)**:
   - Configure the host virtual monitor (Windows MttVDD/Parsec VDD, Linux EVDI/krfb-virtualmonitor, macOS BetterDisplay) to exact **1024x768 1x** so pixels map 1:1 with zero scaling blur.
   - Force **H.264 8-bit SDR** (no HEVC/AV1/HDR; no dual-stream AVC444) over **5 GHz 802.11n** (6 Mbps @ 30 FPS or 12 Mbps @ 60 FPS).
   - Convert incoming Annex-B NALUs via `k93_h264_annexb_to_avcc()` and feed directly into `K93H264Decoder` in zero-copy `AVSampleBufferDisplayLayer` mode (or `VTDecompressionSession` -> `K93GLESNV12Renderer`).
   - Add a 1-tap toggle to lossless VNC on the same virtual display when editing tiny colored source code where 4:2:0 chroma subsampling softens 1 px text.

---

## Recipe 7: Audio Synth, DAW/OBS MIDI Controller & Networked SDR Waterfall (`18-32 MB RSS`)

**Kit Modules:** `K93AudioEngine`, `K93MIDIClient` (rtpMIDI + UDP OSC), `K93DSP` (`Accelerate/vDSP` NEON FFT), `K93GLESFramebufferRenderer`, `K93ByteRing`, `K93TLSStream`
**Optional Sysroot Library:** `TinySoundFont` (`tsf.h`, single-header MIT C)

### Architecture
1. **Tabletop SoundFont2 Synth & DAW Control Surface**:
   - Render `TinySoundFont` voices on a producer thread into `K93ByteRing`, drained by `K93AudioEngine` (`44.1 kHz` stereo PCM out the iPad 2's clean 3.5 mm analog jack).
   - Receive/send MIDI notes and CC messages over Wi-Fi via `K93MIDIClient` (`MIDINetworkSession` rtpMIDI) or 30-pin CCK USB MIDI, and dispatch OBS/DAW UDP OSC packets with `k93_osc_encode()` / `[midiClient sendOSCAddress:@"/fader/1" args:args count:1 toHost:host port:8000 error:&err]`.
2. **Networked `rtl_tcp` SDR Receiver & 60-FPS Waterfall**:
   - Connect `K93TLSStream` (plain TCP) to a wired Raspberry Pi running `rtl_tcp` at **1.024 Msps** (16.38 Mbps, 36.4% of BCM4329 ceiling -- avoid 2.400 Msps which saturates Wi-Fi!).
   - Convert unsigned 8-bit I/Q chunks via `k93_dsp_iq_u8_to_float()`, apply `k93_dsp_hann_window()`, run `k93_dsp_fft_forward()` (Apple `Accelerate/vDSP` NEON), and compute dBFS bins via `k93_dsp_power_spectrum_db()`.
   - Map 1024-bin spectrum rows to RGBA8 and upload a 1-row dirty rect per frame (`1024 x 1` px = 4 KB/frame = 120 KB/s @ 30 FPS) into `K93GLESFramebufferRenderer` for an effortless 60-FPS waterfall while streaming demodulated audio to `K93AudioEngine`.

---

## Recipe 8: Offline Knowledge (`.zim` Wikipedia / DevDocs) & Proxy Media (`22-40 MB RSS`)

**Kit Modules:** `K93SQLite`, `K93RichTextView`, `K93MarkdownRenderer`, `K93ImageDecoder`, `K93LANServer` (loopback TLS 1.3 proxy), `K93MemoryCoordinator`
**Optional Sysroot Library:** `libzstd` (see `sysroot/scripts/build_optional_libs.sh`)

### Architecture
1. **Offline OpenZIM v5/v6 Reader (`< 30 MB RSS`)**:
   - Parse the compact OpenZIM header (`magic 72173914`), binary-search 4-byte title pointers for `O(log N)` autocomplete without loading the index into RAM, and decompress only the target ~1 MB Zstandard cluster via static `libzstd`.
   - Convert article text into `K93MDBlock` / CoreText rows rendered by `K93RichTextView`, downscaling embedded article illustrations strictly at 1x via `K93ImageDecoder`.
2. **Loopback TLS 1.3 Proxy for Modern Media (`32-48 MB RSS`)**:
   - Point a self-hosted LAN extractor (e.g. Invidious + companion or `yt-dlp` + `bgutil-pot`, selecting H.264 `avc1` + AAC `mp4a` streams at 720p30 ~2.8 Mbps) at `K93LANServer`'s `k93_server_proxy_to_tls` route on `127.0.0.1`.
   - iOS 8 `AVPlayer` connects to `http://127.0.0.1:<port>/stream`, while `K93LANServer` bridges Range requests upstream over Mbed TLS 3.6.8 TLS 1.3 with zero SecureTransport errors.

---

## Recipe 9: Local Scratchpad & Remote SSH/LSP Thin-IDE (`18-36 MB RSS`)

**Kit Modules:** `K93ApplianceShellViewController`, `K93JSON` (JSON-RPC 2.0 + `K93NDJSONScanner`), `K93GLESTerminalView`, `K93KeyboardAccessoryBar` (`Code` preset), `K93KVStore`, `K93SQLite`
**Optional Sysroot Libraries:** `PocketPy v2` (Python 3 subset), `PicoC` (C99 scratchpad), `Wasm3` (WebAssembly interpreter), `libssh 0.12.x`

### Architecture
1. **Instant On-Device Scratchpads (`18-32 MB RSS`)**:
   - Embed **PocketPy v2** (pure C11, MIT) for instant offline Python scripting, or **PicoC** (pure C, ~3,500 LOC) for C99 snippets, routing stdout/stderr directly into a split `K93GLESTerminalView` drawer.
2. **Remote Rust / C++20 Thin-IDE (`22-36 MB RSS`)**:
   - Local `rustc` and template-heavy `clang++` exceed 512 MB LPDDR2 RAM (and Rust removed `armv7-apple-ios` in 1.74). Instead, run `rust-analyzer` or `clangd` on a remote Linux/macOS/VPS host over a `libssh 0.12.x` exec channel.
   - Exchange `Content-Length`-framed **JSON-RPC 2.0** messages (`textDocument/didChange`, `completion`, `hover`, `publishDiagnostics`) using `k93_jsonrpc_build_request()` and `k93_jsonrpc_parse_message()`.
   - Run `cargo test` / `cmake --build` inside the bottom `K93GLESTerminalView` pane, or cross-compile Rust to `wasm32-wasip1`, pull the tiny `.wasm` binary over SFTP, and execute it locally in **Wasm3** (~64 KB RAM, zero JIT required).
