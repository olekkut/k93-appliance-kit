# Migrating K93Reader onto K93ApplianceKit

This guide defines a low-risk, incremental, phase-by-phase plan to migrate `K93Reader v1.0.0` (87/87 live silicon self-tests PASS, **18.59 MB Peak RSS**, 0 compiler warnings) onto `K93ApplianceKit v1.0.0` without losing a single reader feature or regressing memory, frame rate, or offline reliability.

---

## 1. Migration Principles

1. **Keep Domain Engines in `K93Reader`**: Book format parsers (EPUB, FB2, MOBI/HuffCDIC, RTF, HTML, DOCX, PDF, DjVu, CBZ, Audiobook), `K93CoreTextPaginator`, `K93PageStageController`, `K93InkCore`, `K93StarDictCore`, `K93ScanEnhancer`, `K93PDFCropMath`, `K93ArticleFlow`, `K93ReadingStatsTracker`, and `K93TapZoneConfig` remain exclusively inside `K93Reader`.
2. **Deduplicate Infrastructure into `K93ApplianceKit`**: Build rules, Jetsam memory coordination, Mozilla TLS 1.3 + CA bundle management, embedded HTTP server primitives, specular glass assets, clipped frosted backdrops, modal overlay sheets, theme engine, diagnostics screen, and static `miniz` move to `libK93ApplianceKit.a` + `libK93ThirdParty.a`.
3. **Verify Peak RSS & 87/87 Silicon Self-Tests After Every Step**: Never bundle multiple risky swaps in one commit. Re-run `K93Reader`'s host tests and on-device `--self-test` after each phase and verify Peak RSS stays `<= 19.0 MB`.

---

## 2. Exact Component Mapping (`K93Reader` -> `K93ApplianceKit`)

| `K93Reader` File(s) | `K93ApplianceKit` Replacement | Migration Strategy & Risk |
| :--- | :--- | :--- |
| `Makefile` toolchain/signing/deb boilerplate | `make/k93kit.mk` (`K93_KIT_DIR`, `K93_USE_MBEDTLS=1`, `K93_USE_MINIZ=1`) | **Low risk.** Keep `K93Reader`'s DjVuLibre optional flags (`HAVE_DJVULIBRE`) and custom font bundling as thin app-level additions after `include $(K93_KIT_DIR)/make/k93kit.mk`. |
| `third_party/miniz/` | `libK93ThirdParty.a` (same pinned `miniz`) | **Trivial.** Delete duplicate copy once linking `libK93ThirdParty.a`. |
| `src/core/K93MemoryCoordinator.{h,m}` | `src/runtime/K93MemoryCoordinator.{h,m}` | **Low risk.** Register `K93Reader`'s existing subsystem trimmers (PDF/DjVu tile caches, cover cache, chapter cache, SQLite) as named prioritized handlers on the kit's coordinator. Preserves Tier 1/2/3 semantics and Mach RSS tracking. |
| `src/core/K93ModuleRegistry.{h,m}` | `src/runtime/K93PluginRegistry.{h,m}` | **Low risk.** Wrap `K93PluginRegistry` behind a thin `K93ReaderModuleAdapter` preserving `K93ModuleId*` keys and existing `NSUserDefaults` migration on first launch so user toggles are never reset. |
| `src/net/K93CABundle.{h,c}` | `src/net/K93CABundle.{h,c}` | **Low risk.** Pass `K93Reader`'s `/var/mobile/Documents/K93Reader/certs` path into `certs_dir` so user-updated `cacert.pem` files continue working seamlessly. |
| `src/net/K93HTTPClient.{h,m}` | `src/net/K93NetClient.{h,m}` + `K93TLSStream` + `K93HTTPParser` | **Medium risk.** Migrate OPDS, Discover, KoSync, WikDict, and CA bundle updater calls onto `K93NetClient`. Keep `K93HTTPClient` as a 40-line compatibility shim during transition if helpful. |
| `src/net/K93WiFiServer.{h,m}` & `K93KOReaderServer.{h,c}` | Built on `src/net/K93LANServer.{h,c}` | **Medium risk.** Keep `K93CenterHTML.c`, `K93ExportFormatter`, and OPDS/kosync business logic in `K93Reader`, while delegating POSIX accept loop, header/body caps, path-traversal sanitization, and chunked streaming to `K93LANServer`. |
| `src/ui/K93ThemeTokens.h` & `K93Theme.{h,m}` | `src/ui/K93ThemeTokens.h` & `K93Theme.{h,m}` | **Low risk.** Kit's 5 themes (`Day`, `Sepia`, `E-Ink`, `Night IPS`, `Warm Night`) preserve calibrated IPS LCD values and add semantic/code tokens. Extend `K93Theme` via an Objective-C category `K93Theme+ReaderColors` for any reader-only aliases (e.g., `inkHighlighterColors`, `sepiaPageTone`). |
| `src/ui/K93GlassAssetFactory.{h,m}` | `src/ui/K93GlassAssetFactory.{h,m}` | **Low risk.** Kit already includes 40+ universal vector icons and the 32 KB 9-slice specular cache. Add any book-specific icons (e.g., bookmark ribbon, crop frame, ink pen) in a small `K93ReaderIcons` helper. |
| `src/ui/K93FrostedBackdrop.{h,m}` | `src/ui/K93FrostedBackdrop.{h,m}` | **Trivial.** Identical 1/4-res `vImage` clipped backdrop contract with 0 KB retained post-dismiss. |
| `src/ui/K93OverlayViewController.{h,m}` | `src/ui/K93OverlayViewController.{h,m}` | **Low risk.** Rebase `K93SettingsPanel`, `K93CustomizeSheetViewController`, `K93NoteEditorViewController`, `K93CollectionsPopoverController`, and `K93TOCBookmarksViewController` on kit's `K93OverlayViewController`, and replace `K93ThemedNumberPickerController` with `K93NumberPickerSheetController`. |
| `src/ui/K93RootShellViewController.{h,m}` | `src/ui/K93ApplianceShellViewController.{h,m}` | **Low risk.** Instantiate `K93ApplianceShellViewController` with `K93Reader`'s 5 tab items (`Home`, `Library`, `Discover`, `Web Server`, `Settings/Modules`) instead of maintaining duplicate floating capsule layout code. |
| `src/ui/K93DiagnosticsViewController.{h,m}` | `src/ui/K93DiagnosticsViewController.{h,m}` | **Low risk.** Use kit's universal diagnostics VC and attach `K93Reader`'s Storage Inspector / Library DB stats as a custom footer section. |
| `src/engines/K93Database.{h,m}` + `K93SQLiteSchema.{h,c}` | Calls `k93_sqlite_open_appliance_db`, `k93_sqlite_release_memory`, `k93_utf8_fold_ascii` | **Low risk.** Keep `K93Reader`'s v0..v7 schema tables intact while delegating WAL/cache pragmas, memory release, and FTS4 folding to `K93SQLite`. |
| Cover & CBZ image decoding | `src/runtime/K93ImageDecoder.{h,m}` | **Low risk.** Route `K93BookCoverGenerator` and `K93CBZDocument` thumbnail/page decodes through `K93ImageDecoder` (`opaque:YES`, bounded 4 MB LRU cache auto-trimmed on Tier 1). |

---

## 3. Step-by-Step Low-Risk Migration Plan

### Phase 1: Build System & Static Archive Linking (Zero Behavioral Change)
1. Point `K93Reader/Makefile` at `K93_KIT_DIR ?= ../k93-appliance-kit` and include `$(K93_KIT_DIR)/make/k93kit.mk`.
2. Link `libK93ApplianceKit.a` and `libK93ThirdParty.a`, removing `K93Reader`'s duplicate `third_party/miniz/`.
3. Verify: `make clean && make deb` produces 0 warnings, and all 9 existing `K93Reader` host gates pass.

### Phase 2: Core Runtime & Memory Coordinator Swap
1. Replace `src/core/K93MemoryCoordinator.{h,m}` with kit's `K93MemoryCoordinator`.
2. Register reader-specific eviction blocks at launch inside `K93AppDelegate`:
   - Priority 10 (Tier 1): `K93BookCoverGenerator`, `K93ImageDecoder` LRU cache, `K93CBZDocument` page cache.
   - Priority 20 (Tier 2): `K93PDFDocument` / `K93DjVuDocument` caches, `K93GlassAssetFactory clearCache`.
   - Priority 30 (Tier 3): Active chapter cache + `k93_sqlite_release_memory()`.
3. Delegate `K93Database` pragma setup and FTS4 ASCII folding to `K93SQLite`.
4. Verify: Run `K93Reader --self-test` on iPad 2; confirm Peak RSS remains `<= 19.0 MB` and Tier 1/2/3 assertions pass.

### Phase 3: Immortal TLS 1.3 & Hardened Networking Swap
1. Switch `K93CABundle` to kit's `K93CABundle` configured with `K93Reader`'s existing `certs/` directory path.
2. Migrate `K93HTTPClient` internals to `K93NetClient` + `K93TLSStream` + `K93HTTPParser` (keeping OPDS, Discover, KoSync, and WikDict external APIs untouched).
3. Rebase `K93WiFiServer` and `K93KOReaderServer` socket loops onto `K93LANServer` while keeping `K93CenterHTML.c` and book export routes in `K93Reader`.
4. Verify: Run host `test_center_html`, `test_net`, and on-device Wi-Fi upload/OPDS/kosync self-tests.

### Phase 4: Theme, Specular Glass, Overlays & Shell Swap
1. Switch `K93ThemeTokens.h` / `K93Theme` to kit's versions + a small `K93Theme+Reader` category for reader-only semantic aliases.
2. Switch `K93GlassAssetFactory`, `K93FrostedBackdrop`, and `K93OverlayViewController` (including `K93AlertSheetController`, `K93MenuSheetController`, `K93NumberPickerSheetController`, `K93ToastView`) to kit's classes.
3. Rebase `K93RootShellViewController` onto `K93ApplianceShellViewController` and `K93DiagnosticsViewController` onto kit's diagnostics VC.
4. Verify: Run `K93Reader --render-previews` and visually compare all 6 rendered PNGs against v1.0.0 baseline screenshots (confirming crisp unblurred background behind overlays, zero clipped rows, readable dark-theme number picker, and exact 0 KB retained backdrop post-dismiss).

### Phase 5: Cleanup & Regression Certification
1. Remove now-unused duplicate files from `K93Reader/src/` (expected reduction: **~4,500-6,000 LOC** eliminated from `K93Reader`!).
2. Run `scripts/k93_gates.py` against `K93Reader` to verify all 10 kit gates pass on the migrated binary.
3. Run full 87/87 on-device `--self-test` on `iPad2,4` and certify:
   - 87/87 PASS, 0 FAIL
   - Peak RSS `<= 19.0 MB` (no regression from 18.59 MB baseline)
   - Binary size does not regress (`K93Reader` links only the kit object files it references from `libK93ApplianceKit.a`; unused GPU/VideoToolbox/MIDI/vterm objects are dead-stripped cleanly by Darwin `ld`!).

---

## 4. Dead-Code Stripping Guarantee (Keeping `K93Reader` Lean)

Because `make/k93kit.mk` automatically selects modular static archives (`libK93KitBase.a`, `libK93KitGLES2.a`, `libK93KitVTerm.a`, `libK93KitVideo.a`, `libK93KitAudio.a`) based on opt-in flags and `K93Reader` sets:
```makefile
K93_USE_MBEDTLS      := 1
K93_USE_MINIZ        := 1
K93_USE_GLES2        := 0
K93_USE_VIDEOTOOLBOX := 0
K93_USE_AUDIO_MIDI   := 0
K93_USE_VTERM        := 0
K93_USE_MD4C         := 0
K93_USE_YYJSON       := 0
```
the Darwin linker links only `libK93KitBase.a` (and `-Wl,-dead_strip` drops unused C helpers), pulling **zero** OpenGL ES 2.0, VideoToolbox, `libvterm`, `md4c`, or `CoreMIDI` object code or frameworks into `K93Reader`. `K93Reader` pays zero binary size and zero RAM overhead for appliance subsystems it does not use.
