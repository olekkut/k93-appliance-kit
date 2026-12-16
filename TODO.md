# K93ApplianceKit — Roadmap & TODO

> **Current Status:** `v1.0.0` certified on physical Apple iPad 2 (`iPad2,4` / `K93aAP`, iOS 8.4.1) — `106/106` live silicon self-tests PASS (`10.28 MB` Peak RSS), `1,372/1,372` dual-compiler (`clang` + `gcc`) C99 host tests PASS, `10/10` static/ABI/privacy gates PASS, `4/4` `armv7` scaffolder templates PASS, and pure-UIKit `K93WheelRollerView` verified on hardware.

---

## Near-Term (v1.1.0 — Polish & Developer Ergonomics)
- [ ] **GitHub Actions CI (Linux x86_64):** Add `.github/workflows/host-tests.yml` running `python3 tests/run_host_tests.py` (dual-compiler `clang` + `gcc` `-std=c99 -Wall -Wextra -Werror` + static/ABI/anti-slop/privacy gates) on every push and PR.
- [ ] **Portrait Layout Polish (`768x1024`):** Audit `K93DashboardGridView` top padding and tile stacking in portrait orientation under the floating top capsule + status bar so top-row tiles never crowd the capsule.
- [ ] **Optional Sysroot Prebuilds (`sysroot/scripts/build_optional_libs.sh`):**
  - [ ] Cross-compile & verify `libssh 0.12.x` (`WITH_MBEDTLS=ON`, built-in Ed25519 + ChaCha20-Poly1305) for native SSH/SFTP/Mosh & Thin-IDE apps.
  - [ ] Cross-compile & verify `libzstd` (for offline OpenZIM Wikipedia/DevDocs reader and compressed backups).
  - [ ] Cross-compile & verify `PocketPy v2` (C11) & `Wasm3` (C99) for on-device Mini Python / Rust-WASM IDE appliances.
  - [ ] Cross-compile & verify `TinySoundFont` (`tsf.h`) for tabletop SoundFont2 MIDI synth appliance.
- [ ] **Hardware Keyboard Polish:** Add discoverable keyboard shortcut HUD overlay (triggered on `Cmd+/` or long-press) inside `K93ApplianceShellViewController`.
- [ ] **Automated Live Silicon HIL Runner:** Add a `scripts/hil_verify.py` helper to push `.deb`, run `--self-test --render-previews`, and pull PNGs over Wi-Fi SSH or USB `iproxy` in one command.

---

## Future Refactor: Migrating `K93Reader` onto `K93ApplianceKit`
See [docs/K93READER_MIGRATION.md](docs/K93READER_MIGRATION.md) for the full 5-phase plan (~5,000–6,000 duplicated LOC removed, zero binary/RAM bloat via `libK93KitBase.a` + `-Wl,-dead_strip`):
- [ ] **Phase 1:** Switch `K93Reader/Makefile` to `include $(K93_KIT_DIR)/make/k93kit.mk` (`K93_USE_GLES2=0`, `K93_USE_VIDEOTOOLBOX=0`, `K93_USE_VTERM=0`, `K93_USE_AUDIO_MIDI=0`, keeping `HAVE_DJVULIBRE`) and drop duplicate `third_party/miniz/`.
- [ ] **Phase 2:** Swap `K93MemoryCoordinator` & `K93SQLite` helpers; re-certify `87/87` live self-tests & Peak RSS `<= 19.0 MB`.
- [ ] **Phase 3:** Swap `K93CABundle` & `K93HTTPClient` internals onto `K93NetClient` (evaluate `K93WiFiServer` → `K93LANServer` migration last due to high surface area).
- [ ] **Phase 4:** Swap `K93Theme` (+ `K93Theme+Reader` category), `K93GlassAssetFactory`, `K93FrostedBackdrop`, `K93OverlayViewController` (including `K93WheelRollerView`), `K93ApplianceShellViewController`, and `K93DiagnosticsViewController`.

---

## Future Single-Purpose iPad 2 Appliance Ideas (Built on `K93ApplianceKit`)
- [x] **`K93Desk`** — Universal Multi-Protocol Remote Desktop & Wireless Monitor (`olekkut/k93-desk`)
- [ ] **`K93Term`** — Modern SSH + SFTP + Mosh + `ser2net` Serial Console (`libssh 0.12.x` + `K93GLESTerminalView` + `K93KeyboardAccessoryBar`)
- [ ] **`K93AI`** — Native Claude (2026-10-21 Messages SSE) + Gemini (Interactions / `streamGenerateContent` SSE) + Voice (`K93AudioEngine`) AI Client (`K93NetClient` + `K93RichTextView` + `K93SQLite` FTS4)
- [ ] **`K93Dash`** — 24/7 Wall-Mount Smart Home & Homelab Kiosk (Home Assistant WebSocket + Prometheus + MQTT + Klipper/Moonraker + Keenetic RCI + `K93KioskController` 30–80% battery guard)
- [ ] **`K93Cam`** — Multi-Protocol Hardware H.264 IP Camera Server (`K93H264Encoder` single shared `VTCompressionSession` → RTSP/RTP + in-memory LL-HLS + RTMP Push + ONVIF)
- [ ] **`K93ZIM`** — Offline Wikipedia / WikiMed / DevDocs `.zim` Reader (`libzstd` + CoreText)
- [ ] **`K93Synth` / `K93SDR`** — Tabletop SoundFont2 MIDI Synth (`TinySoundFont` + `K93MIDIClient`) or `rtl_tcp` 60-FPS Waterfall SDR Receiver (`K93DSP` NEON FFT + `K93GLESFramebufferRenderer`)
