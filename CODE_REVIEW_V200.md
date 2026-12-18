# K93ApplianceKit v2.0.0 — Wave 2 Dedicated Code Review Report

**Scope:** Exhaustive security, memory/ARC/CF/GLES2/AudioUnit/VideoToolbox lifecycle, concurrency/real-time safety, C99 UB/bounds/crypto, iOS 8.4.1 / `armv7` silicon invariant, build/scaffolder/CI/HIL audit of `K93ApplianceKit v2.0.0`.
**Target Platform:** Apple iPad 2 (`iPad2,4` / `K93aAP`, 32-bit `armv7`, Apple A5 + NEON, PowerVR SGX543MP2 OpenGL ES 2.0, 512 MB shared LPDDR2 RAM, iOS 8.4.1 / `-miphoneos-version-min=8.0`).
**Public API Compatibility:** Preserved 100% backward compatibility across `include/K93ApplianceKit.h`, public C99/ObjC headers, `make/k93kit.mk` toolchain defaults, and `libK93KitBase.a` object layout for downstream appliances.

---

## Executive Summary

| Severity | Found | Fixed Directly | Notes |
| :--- | :---: | :---: | :--- |
| **Critical** | 12 | 12 | Secret redaction bypass, RT audio ARC/deadlock/mutex UB, VT async callback UAF/deadlock, Bonjour off-main UAF, fork CSPRNG reuse, CLI/shell command injection, Keychain transient split-brain, GLES texture corruption |
| **High** | 29 | 29 | Telemetry signal-handler & stack-overflow fixes, TLS 1.3 pinned resumption & CA holder TOCTOU, constant-time GF(2^128) & zero-malloc HMAC, SecretStore per-vault CSPRNG key & symlink hardening, VideoToolbox/AudioEngine/GLES2 locking & lifecycle fixes, UI Kit security/layout fixes, Gate/HIL/scaffolder/build fixes |
| **Medium** | 34 | 34 | Buffer clamps, Darwin `poll(-2)`/`AF_UNSPEC` IPv6 fixes, strict RFC 4648 Base64 validation, AudioEngine interruption/sample-rate sync, H.264 truncated AVCC rejection, UI gesture/animation/keyboard fixes, demo lazy theme loading & CI hardening |
| **Low / Hygiene** | 9 | 9 | Stale comments/thresholds, unused variables, placeholder documentation IP (`192.0.2.1`), `check_hex` init, standalone archive docs clarification |

All Critical, High, Medium, and Low findings were resolved directly in the repository, backed by new regression tests across all five v2.0.0 pure-C99 test suites, and verified with clean `armv7` builds (0 warnings), dual-compiler `clang` + `gcc` host test runs (5,500 assertions, 0 failures), ASan + UBSan checks (2,039 assertions, 0 leaks, 0 UB), 10/10 gate checks, 4/4 `armv7` scaffolder builds, HIL self-checks, and sysroot verification.

---

## Findings & Fixes by Severity

### Critical Findings (12/12 Fixed)

1. **`src/core/K93TelemetryCore.c` — Quoted-Key Secret Redaction Bypass (`k93_telemetry_redact_text` / malformed JSON fallback)**
   - **Root Cause:** `k93_telemetry_redact_text` only checked bare unquoted identifiers before `=`/`:`, allowing JSON-like payloads such as `{"password": "secret"}` or malformed JSON strings passed to `k93_telemetry_redact_json` to bypass redaction and persist raw secrets to JSONL logs.
   - **Fix:** Extended key scanning in `k93_telemetry_redact_text` to recognize single- and double-quoted keys followed by optional whitespace and `:`/`=`, preserving surrounding quotes while replacing sensitive values with `[REDACTED]`.

2. **`src/audio/K93AudioEngine.m` — ARC Retain/Release Inside Real-Time RemoteIO Audio Callback**
   - **Root Cause:** Capturing `dispatch_source_t` under ARC inside `k93_au_capture_cb` bridged `void *` to a strong ObjC reference, invoking `objc_retain`/`objc_release` on the real-time CoreAudio I/O thread (priority inversion and audio glitches on Apple A5).
   - **Fix:** Stored the capture dispatch source as `void *` in `K93AudioRTState` and signaled via `(__bridge __unsafe_unretained dispatch_source_t)` so the RT callback performs zero ObjC messaging, zero ARC retain/release, zero locks, and zero allocations.

3. **`src/audio/K93AudioEngine.m` — AB-BA / Self-Deadlock in `teardownCaptureCallbackDispatcherLocked`**
   - **Root Cause:** Calling `dispatch_sync(_captureCallbackQueue, ...)` while holding `_lifecycleLock` deadlocked when invoked from inside a capture callback or while a callback block attempted to inspect/stop the engine.
   - **Fix:** Detached the dispatch source under `_lifecycleLock`, cancelled it outside the lock, and executed the draining `dispatch_sync` barrier only outside `_lifecycleLock` and only when `dispatch_get_specific` confirms the caller is not already on `_captureCallbackQueue`.

4. **`src/audio/K93AudioEngine.m` — Uninitialized / Double-Destroyed `pthread_mutex_t` UB on Init Failure**
   - **Root Cause:** `dealloc` unconditionally called `pthread_mutex_destroy` even if an early `init` failure path returned before initializing mutexes.
   - **Fix:** Added `_locksInitialized` guard set only after successful `pthread_mutex_init` and checked in `dealloc`.

5. **`src/video/K93H264Decoder.m` — VideoToolbox Callback Race, `_pendingAsyncFrames` Leak, and Teardown Deadlock**
   - **Root Cause:** Releasing `K93H264DecoderCallbackBox` or clearing weak references after `VTDecompressionSessionWaitForAsynchronousFrames` risked re-entrant callback deadlocks, leaked inflight semaphore permits when decode errors occurred, and could deadlock main-thread memory-warning handlers.
   - **Fix:** Replaced ad-hoc tracking with a per-session 16-slot atomic claim table on `K93H264DecoderCallbackBox` (`sourceFrameRefCon`), cleared `box.decoder = nil` inside `detachVTSessionLocked:` before waiting on `oldSess`, added a thread-local `gK93H264InCallbackKey` guard to prevent re-entrant VT callback deadlocks, and dispatched memory-warning trims onto a background global queue.

6. **`src/net/K93LANDiscovery.m` — Off-Main-Thread `dealloc` UAF & Unsynchronized Collection Mutation**
   - **Root Cause:** `NSNetServiceBrowser` and `NSNetService` delegate callbacks run on the main runloop while `K93LANDiscovery` could be deallocated or mutated from background threads, leaving dangling delegate pointers and unsynchronized dictionary mutations.
   - **Fix:** Introduced a main-thread-owned `K93LANDiscoveryProxy` holding `__weak owner` plus all browsers and resolving services, synchronized all delegate/block/timeout properties with `@synchronized(self)`, and detached resolving services before invoking user callbacks.

7. **`src/core/K93Crypto.c` — Non-Fork-Safe Mbed TLS CTR-DRBG (`k93_random_bytes`)**
   - **Root Cause:** Under `HAVE_MBEDTLS=1`, a child process created via `fork()` inherited identical `mbedtls_ctr_drbg_context` state, risking duplicate AES-GCM / ChaCha20 nonces across processes.
   - **Fix:** Added `pthread_atfork` handlers (`k93_rng_atfork_prepare`/`parent`/`child`) plus `pid_t k93_rng_pid` detection to reinitialize the mutex and reseed DRBG from `/dev/urandom` in child processes.

8. **`src/runtime/K93SecretStore.m` — Transient Keychain Lock Split-Brain & Secret Resurrection**
   - **Root Cause:** Treating transient Keychain lock errors (`errSecInteractionNotAllowed`, `-25308`) as permanent Keychain unavailability silently switched into the encrypted file fallback, causing split-brain reads/writes and resurrecting deleted secrets once unlocked.
   - **Fix:** Restricted `k93_is_keychain_unavailable` strictly to permanent entitlement/availability errors (`-34018`, `errSecNotAvailable`, `errSecUnimplemented`) and reset `_usingEncryptedFileFallback = NO` whenever a Keychain operation succeeds.

9. **`src/gpu/K93GLESFramebufferRenderer.m` — Corrupted Texture Handle & Stale Metadata on Reallocation Failure**
   - **Root Cause:** When `configureWithWidth:height:pixelFormat:` failed while resizing an existing texture (`generatedTex == NO`), the old texture handle and mismatched width/height/format metadata remained live, causing subsequent `glTexSubImage2D` calls to write out-of-bounds.
   - **Fix:** Unconditionally deleted `_textureID` and reset width/height/waterfall metadata on any allocation error regardless of whether the handle was newly generated.

10. **`scripts/hil_verify.py` — Remote Shell Injection & Argument Option Injection**
    - **Root Cause:** Interpolating CLI/app parameters directly into remote SSH shell strings and omitting `--` before paths allowed shell metacharacters or leading-dash paths to execute arbitrary commands on the connected iPad.
    - **Fix:** Strictly validated host/user/app-name/remote-path characters, quoted all remote shell arguments with `shlex.quote`, added `--` separators, hardened `is_safe_remote_command` against shell chains/subshells/redirections, and validated HTTP URL schemes.

11. **`sysroot/scripts/build_optional_libs.sh` — `eval "$@"` and `bash -c "$*"` Command Injection**
    - **Root Cause:** `run_cmd` and `run_locked_cmd` executed concatenated strings via `eval` and `bash -c "$*"`, exposing environment paths (`SDK`, `OPT_PREFIX`, `WORK_DIR`) to shell word-splitting and injection.
    - **Fix:** Eliminated all `eval` and `bash -c "$*"` invocations, switched to bash arrays (`TARGET_FLAGS`, `COMMON_CFLAGS`, `"$@"`), and serialized builds with FD-based `( flock 9; "$@" ) 9>"$LOCK_FILE"`.

12. **`src/runtime/K93TelemetryRecorder.m` — Dangling `__bridge void *self` C Observer Pointer**
    - **Root Cause:** Passing `(__bridge void *)self` as `user_ctx` into `K93TelemetryCore` left a raw unretained pointer that could be invoked concurrently with or after `K93TelemetryRecorder` deallocation.
    - **Fix:** Replaced raw `self` pointers with a locked weak-slot registry (`K93TelemetryWeakSlot` + monotonic token) that safely resolves a strong temporary reference only while the recorder is alive and unregisters cleanly before teardown.

---

### High Findings (29/29 Fixed)

#### Area 1 — Telemetry (`K93TelemetryCore`, `K93TelemetryRecorder`, `K93TelemetryInspectorViewController`)
- **Stack Overflow Risk (6 x ~178 KiB Stack Allocations):** Replaced oversized stack arrays of `K93TelemetryEvent` in `src/core/K93TelemetryCore.c` and `K93TelemetrySessionInfo[64]` in `src/runtime/K93TelemetryRecorder.m` with bounded heap `calloc`/`free` (critical for 512 KB iOS secondary thread stacks).
- **Async-Signal-Safe POSIX Signal Handler Hardening:** Double-buffered `g_sig_meta[2]` with atomic `__sync_lock_test_and_set` publishing, eliminated `memset` inside the signal handler, added `sigprocmask(SIG_UNBLOCK, ...)` before re-raising, and guarded remaining-capacity arithmetic against underflow in `K93TelemetryCore.c`.
- **String Builder Underflow & `snprintf` Clamping:** Fixed `k93_sb_reserve` integer underflow, clamped all `snprintf` return values against buffer size, enlarged summary JSON buffer, fixed huge-double (`1e100`) serialization in `k93_sb_append_double`, and JSON-escaped `app_version`.
- **Ephemeral Secret Scrubbing in `set_last_state` & Dynamic Redaction Buffer:** Scrubbed registered ephemeral secrets in `k93_telemetry_set_last_state`, securely zeroized pre-scrubbed stack buffers via `k93_tel_secure_zero`, and switched `redact_text_for_core` and `-[K93TelemetryRecorder redactString:]` to dynamic heap buffers for long inputs.
- **Symlink / TOCTOU / Export Caps:** Hardened session file reads and exports with `lstat`, `O_NOFOLLOW`, `O_CREAT|O_EXCL`, strict 32-bit export size caps, and strict `strtol` validation for `?limit=`.
- **Stale `session_id` After Auto-Rotation:** Updated event `session_id` generation after size-triggered auto-rotation so events written into the new file carry the new session ID.
- **GCC `-Werror=format-truncation`:** Bounded format widths (`%.64s: %.160s`) in `write_exception_breadcrumb`.

#### Area 2 — TLS & NetClient (`K93TLSStream`, `K93NetClient`)
- **TLS 1.3 PSK Resumption Breaking Certificate Pinning:** Disabled session ticket resumption whenever `cfg->fingerprint_cb != NULL` in `src/net/K93TLSStream.c` (and only attached `fingerprint_cb` in `K93NetClient.m` when a pin is actually configured), preventing TLS 1.3 PSK `peer_cert == NULL` false `K93_STREAM_ERR_TLS_PIN` failures while guaranteeing live leaf-cert verification on pinned connections.
- **Cross-CA / Cross-ALPN TLS Session Ticket Isolation:** Derived automatic `session_cache_tag` fingerprints from `ca_pem` SHA-256, `shared_ca` identity, `certs_dir` SHA-256, and full `alpn_protocols` list SHA-256 whenever callers omit an explicit tag.
- **Thread-Unsafe `strerror()`:** Replaced all `strerror()` calls with portable XSI/GNU `strerror_r()` (`k93_format_errno_str`).
- **Blocking `close_notify` Hang in `k93_stream_close()`:** Bounded `mbedtls_ssl_close_notify()` behind a non-blocking `poll(POLLOUT, 0)` readiness probe and 150 ms `SO_SNDTIMEO`.
- **Global Telemetry Sink Symmetry on `IO_ERROR`:** Routed both `k93_stream_read` and `k93_stream_write` `IO_ERROR` events through `k93_has_telemetry_sink()` so global callbacks receive I/O errors even when per-stream `telemetry_cb == NULL`.
- **`K93SharedCAHolder` TOCTOU UAF Window:** Re-checked `k93_current_ca_gen() != caGen` in `src/net/K93NetClient.m` after `k93_stream_pool_release` so reloaded CA contexts cannot be freed while a stream still references them.
- **Non-Idempotent Stale-Socket Retry & Atomic Download Temp Files:** Restricted stale keep-alive socket retry to idempotent HTTP methods (`GET`, `HEAD`, `OPTIONS`, `PUT`, `DELETE`), opened download temp files atomically via `open(O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW, 0600)` + `fdopen`, and zeroed `basic[512]` credential buffers on all error paths.

#### Area 3 — UDP & Bonjour Discovery (`K93UDPSocket`, `K93LANDiscovery`)
- **Darwin `poll()` `EINVAL` on Negative Timeouts (`<= -2`):** Normalized `wait_ms = (timeout_ms < 0) ? -1 : timeout_ms` in `k93_udp_poll_fd`.
- **IPv6 `k93_udp_disconnect` Sizing & Darwin Semantics:** Used `struct sockaddr_storage` sized to `sizeof(struct sockaddr_in6)` for IPv6, set Darwin `ss_len`, handled `EADDRNOTAVAIL`, and refreshed `local_port` via `getsockname`.
- **Buffer Bounds & Atomic `SOCK_CLOEXEC`:** Verified NUL termination in `k93_udp_address_to_sockaddr`, validated minimum `ai_addrlen` in `k93_udp_resolve_to_sockaddr`, enabled atomic `SOCK_CLOEXEC` when supported, and made `k93_udp_build_wol_packet` alias-safe.
- **Bonjour Resolution Stale-Sender & Multicast Filtering:** Guarded `netServiceDidResolveAddress:`/`didNotResolve:` against stale senders, rejected multicast/broadcast addresses (`priority 0`), preserved IPv6 link-local `%ifname` scope via `if_indextoname`, and ensured synchronous state updates in `upsertDiscoveredService:`/`removeDiscoveredServiceWithKey:` for accurate off-main `BOOL` return values.

#### Area 4 — Crypto & SecretStore (`K93Crypto`, `K93SecretStore`)
- **Constant-Time AES-GCM `GF(2^128)` Multiplication:** Replaced data-dependent branches in `k93_gf_mul` and `k93_gcm_mul_block` with branchless constant-time masks, and enforced NIST SP 800-38D IV/AAD/payload length bounds before `#if HAVE_MBEDTLS`.
- **Zero-Malloc Streaming HMAC Fallback & Aliasing Safety:** Implemented streaming `K93SHA256FallbackCtx`, `K93SHA1FallbackCtx`, and `k93_hmac_sha256_streaming_kblock`, eliminating heap `malloc` failures that could previously return silent all-zero HMAC digests and making fallback PBKDF2 / HKDF-Expand safe when output aliases input.
- **SHA-512 Bounds UB & Ed25519 Error/Aliasing Safety:** Made `k93_sha512_ctx_finish` return `int` with bounds-checked `memset` (eliminating one-past-end UB), propagated SHA-512 failures in `k93_ed25519_sign`/`verify`, and staged `r_enc[32]` for alias safety.
- **Complete Sensitive Stack & Output Buffer Zeroization:** Zeroized `t[4]` (AES key schedule), `t[31]` (`k93_fe_mul`), `a..t` (`k93_ed_point_add`), `_explicitMasterKeyMaterial` in `K93SecretStore`, and `out_buf` on ALL `k93_secret_envelope_open` error paths (including bad magic / short envelope).
- **Per-Vault 256-bit CSPRNG Sidecar Key & Vault I/O Hardening:** Added `<vault>.key` (`0600`, backup-excluded, `NSFileProtectionCompleteUntilFirstUserAuthentication`, legacy-vault compatible), prevented `chmod("/tmp", 0700)` via `k93_ensure_vault_parent_dir`, used single-fd `open(O_RDONLY|O_NOFOLLOW|O_CLOEXEC)` + `fstat` (`S_ISREG`, rejecting 0-byte files as corrupted), enforced an 8 MiB write cap, stopped masking non-`ENOENT` `stat()` errors, filtered non-`NSString` keys before sorting in `migratePlaintextSecrets:`, and retried `fsync` on `EINTR`.

#### Area 5 — GPU, Audio, Video (`K93GLESFramebufferRenderer`, `K93AudioEngine`, `K93H264Decoder`)
- **GLES2 Thread Safety & Background Protection:** Added `NSRecursiveLock *_glLock` and real-time main-thread `UIApplicationStateBackground` checks, saved/restored `[EAGLContext currentContext]` in `invalidateGLResources`, guarded `renderNow`/`snapshotImage` on `_renderer.textureID != 0`, and reset `GL_TEXTURE0` / `GL_SCISSOR_TEST` / `GL_CULL_FACE` plus `glGetError()` validation in `updateDirtyRect:`.
- **Lock-Free SPSC Ring Concurrent Overtake Clamping & Cacheline Separation:** Added 60-byte cacheline padding between producer/consumer positions and used signed `int32_t` delta clamping in `k93_audio_lf_ring_available` so transient concurrent reads never misreport an empty ring as full.
- **AudioEngine Interruption, Sample-Rate, and Teardown Hardening:** Prevented wedged state on non-resuming interruptions and stopped-stream resurrection, synchronized duplex hardware sample rate on RemoteIO bus 1, made `_rt->backend_mode` and underrun/overrun counters atomic, validated AudioComponent before tearing down active playback, held `_lifecycleLock` across media-reset AudioQueue restart, released old callback blocks outside `_cbLock`, and added overflow-safe frame-aligned PCM read/write.
- **H.264 Decoder Session Reuse, Split SPS/PPS & AVCC Truncation:** Closed TOCTOU session reuse check (`(uintptr_t)_vtSession == existingSessId`), fixed split-packet SPS/PPS mismatch, eliminated double error callbacks on failed non-IDR frames, flushed `AVSampleBufferDisplayLayer` on become-active, converted PTS via exact integer arithmetic, clamped `k93_h264_staging_acquire` initial cap to `keep_max`, and enforced exact consumed-byte validation (`consumed_bytes != len`) in `k93_h264_scan_avcc_au` and `k93_h264_pack_avcc_vcl`.

#### Area 6 — UI Kit Pro (`K93SettingsFormViewController`, `K93SplitViewController`, `K93ShortcutHUDView`, `K93DashboardGridView`)
- **Secret Field Clipboard/Auto-Remask Hardening:** Added `K93FormSecureTextField` blocking `copy:`, `cut:`, `_share:`, `_define:`, `_lookup:`, disabled spellchecking, set `secureTextEntry` before assigning `.text`, auto-remasked revealed secrets on `viewWillDisappear:` and `UIApplicationWillResignActiveNotification`, and implemented `prepareForReuse` on reusable form cells.
- **Settings Picker Drag Hijack & Block Retain Cycle:** Fixed `K93OptionPickerSheetController` wheel-scroll drag hijacking and cleared `onConfirm`/`onCancel` blocks on dismiss.
- **Build/Gate/Scaffolder Correctness:** Fixed static link ordering (`K93_OPT_SYSLIBS` / `K93_EXTRA_LIBS` before `K93_MBEDTLS_LIBS -lz -lm`), propagated `K93_USE_MBEDTLS` in `kit-libs`, added `-MMD -MP` header dependency tracking, fixed `ldid` check and empty `fonts/*` chmod in `make/k93kit.mk`, hardened `scripts/k93_gates.py` (added `loadViewIfNeeded|viewIfLoaded` to Gate 3, `include/` to Gates 1–6, case-insensitive/key-prefix/generic-home checks to Gate 7, 3-state `#else` + umbrella C99 compile check to Gate 8, iOS 10+ `nm -u` symbols to Gate 9, unmanifested files to Gate 10), and fixed `scripts/k93-new-app.py` (`--self-test` interception, `endSessionWithReason:metadata:` selector, `AppDelegate` double-observation guard, `--version`/`--pkg` validation, terminal layout inset, and `.key` cleanup).

---

### Medium Findings (34/34 Fixed)

- **Telemetry (`K93TelemetryRecorder.m`, `K93TelemetryInspectorViewController.m`):** Synchronized crash handler globals, added UTF-8 nonnull fallback & `respondsToSelector:` guards, added `-setRecorder:` re-subscription, clamped `filterMode`, and made `-applyTheme:` nil-safe.
- **NetClient (`K93NetClient.m`):** Emitted `Content-Length: 0` on empty `POST`/`PUT`/`PATCH` requests; snapshotted `req` and copied `destPath`/`completion` in `downloadURLString:`.
- **Clock Guard (`K93TLSStream.c`, `K93UDPSocket.c`):** Guarded `tv.tv_sec < 0` in `gettimeofday()` helpers while strictly preserving Gate 3/Gate 8 pure-C99 portability.
- **Bonjour Discovery (`K93LANDiscovery.m`):** Cleaned up failed browsers in `didNotSearch:`, pruned orphaned service types on restart, optimized `k93_hex_encode_data` to single allocation, and properly cleared TXT records when empty.
- **Crypto (`K93Crypto.c`):** Enforced RFC 4648 §3.5 canonical Base64 trailing-bit and padding checks in `k93_b64_decode_impl`.
- **SecretStore (`K93SecretStore.m`):** Wrapped `hasSecretForAccount:` in `@autoreleasepool`, preferred `NSApplicationSupportDirectory` with backup exclusion, used `O_DIRECTORY|O_CLOEXEC`, and added defensive `CFRelease` guards.
- **GLES2 Math (`K93GLESFramebufferMath.c`):** Clamped float rounding to `< 1.0f` in `k93_gles_normalize_row_offset` and `k93_gles_waterfall_wrap_v`, and enabled zero-copy single-row (`height == 1`) dirty-rect packing even when `stride_bytes > row_bytes`.
- **Settings Form (`K93SettingsFormViewController.m`):** Added `isValidTableIndexPath:` bounds checks, fixed iOS 8 Bluetooth keyboard `CGRectZero` inset via `CGRectIntersection`, reloaded table across the 440 pt segmented stacking threshold, prevented expanding empty-option inline pickers, and fixed `validateAllRows` `firstErrorPath` for empty keys.
- **Split View (`K93SplitViewController.m`):** Detached foreign parent VCs cleanly before adding children, closed drawer when `masterViewController` is set to `nil`, preserved pre-load `drawerOpen` on initial portrait layout, moved hidden `dividerView` offscreen left, cancelled active pan gestures on size transitions, and called `endEditing:YES` on drag start with `isDraggingDrawer` state gating.
- **Shortcut HUD (`K93ShortcutHUDView.m`):** Added `animationGeneration` counter to eliminate hide-completion race, overrode `didMoveToWindow` for pre-window `becomeFirstResponder`, prevented narrow-row `summaryLabel` overlap, and preserved non-empty `initWithFrame:`.
- **Dashboard Grid (`K93DashboardGridView.m`):** Initialized sparkline/gauge labels (`"--"` / `"0%"`), wrapped CALayer updates in `CATransaction setDisableActions:YES`, fixed arc gauge presentation-layer animation + `animated:NO` cleanup, guarded non-finite/inverted/single-sample sparklines, fixed `innerH` with `scrollTopInset > 0.5f`, and deduplicated `addTileView:` / copied `tileViews`.
- **Demo (`demo/main.m`, `demo/K93KitDemoAppDelegate.m`, `demo/K93KitDemoShell.m`, `demo/K93KitSelfTest.m`):** Wired CLI telemetry session start/end in `demo/main.m`, removed unreachable CLI code in `K93KitDemoAppDelegate.m`, added `if (!self.isViewLoaded) return;` guards to all 5 demo `applyTheme:` methods to stop eager tab loading, moved VideoToolbox loopback probes off the main thread with weak-self checks, prevented concurrent self-test runs via `selfTestRunning`, checked `K93SecretStore` write errors in workspace submit, synced scan button state on `viewWillDisappear:`, guarded waterfall failure/accessory input, made `tmpRoot` unique per run, and validated exact RFC 6070 PBKDF2-SHA256 & RFC 5869 HKDF-SHA256 output bytes in `K93KitSelfTest.m`.
- **Sysroot, HIL & CI (`sysroot/scripts/*.sh`, `scripts/hil_verify.py`, `.github/workflows/ci.yml`):** Fixed `set -euo pipefail` false failures on `ldid`/`lipo`/`otool` pipes, scoped `LD_LIBRARY_PATH` to Darwin tools only (not host `curl`/`git`/`tar`), honored `K93_OPT_LIBS_DIR`, added `MobileCoreServices` to required frameworks, serialized smoke builds under `flock`, added Mbed TLS pre-checks for `libssh`/`libcurl`, added `peak_rss_mb`, staging dir, `PubkeyAcceptedAlgorithms=+ssh-rsa`, and camelCase/list/JWT/header secret auditing to `hil_verify.py`, added `timeout-minutes: 15`, `mktemp` cleanup, `sys.argv[1]` plist checks, all 9 dry-run recipes, and opt-out scaffold testing to `.github/workflows/ci.yml`.

---

### Low / Hygiene Findings (9/9 Fixed)

- Replaced private RFC 1918 placeholder IP (`192.168.1.1`) in `demo/K93KitDemoShell.m` with RFC 5737 documentation IP (`192.0.2.1`).
- Initialized `char hex[512] = {0};` in `tests/test_crypto_v2.c` (`check_hex`).
- Updated stale comments and raised self-test assertion threshold from `>= 80` to `>= 115` in `demo/K93KitSelfTest.m`.
- Removed unused `MBED_OK` variable in `sysroot/scripts/verify_sysroot.sh` and eliminated `ERROR:` stderr noise during `--dry-run` in `sysroot/scripts/build_optional_libs.sh`.
- Clarified standalone convenience slice linking constraints (`libK93KitTelemetry.a` / `libK93KitDiscovery.a` / `libK93KitSecrets.a` vs `libK93KitBase.a` under `-ObjC`) in `Makefile` and `docs/V200_UPGRADE.md`.

---

## Regression Tests Added

New targeted regression test suites (`test_v200_review_regressions`) were added across all five v2.0.0 C99 test binaries:

1. **`tests/test_telemetry.c`:** Quoted JSON-like secret keys in `redact_text`, malformed JSON fallback redaction, `set_last_state` ephemeral secret scrubbing before crash breadcrumb write, huge double (`1e100`) & escaped `app_version` JSON serialization, post-auto-rotation `session_id` consistency, invalid `?limit=garbage` handling, and symlinked session export rejection (`O_NOFOLLOW`).
2. **`tests/test_tls_keepalive.c`:** Global telemetry sink receiving `K93_STREAM_STAGE_IO_ERROR` with thread-safe `strerror_r` error detail when per-stream `telemetry_cb == NULL`, plus session key isolation across ALPN tags and ports.
3. **`tests/test_udp_socket.c`:** Negative `timeout_ms` (`-2`, `-42`) normalization, unterminated `K93UDPAddress.ip` rejection without OOB read, aliased `k93_udp_build_wol_packet(buf, buf)` overlap safety, and IPv6 `connect` + `disconnect` with `getsockname()` port sync and post-disconnect `sendto`.
4. **`tests/test_crypto_v2.c`:** RFC 4648 §3.5 non-canonical Base64/Base64URL trailing-bit and unpadded std Base64 rejection, streaming zero-malloc HMAC-SHA256 & HMAC-SHA1 on >512 B payloads, aliasing safety (`out == in`) for PBKDF2-SHA256, HKDF-Expand, and Ed25519 sign, and `k93_secret_envelope_open` zeroing `out_buf` on early bad-magic and short-buffer failures.
5. **`tests/test_gpu_audio_video.c`:** Tiny negative float offset (`-1e-8f`) strictly wrapping into `[0.0f, 1.0f)`, single-row (`height == 1`) zero-copy dirty-rect packing with padded stride, `k93_h264_staging_acquire` honoring `keep_max < 4096`, `k93_h264_scan_avcc_au` rejecting truncated trailing AVCC NAL units, and `k93_audio_lf_ring_available` clamping negative overtake deltas to empty (`0`).

---

## Verification Results

All build and compilation steps were executed under `flock /tmp/k93-kit-build.lock` with `-j2` max:

| Verification Check | Result | Details |
| :--- | :---: | :--- |
| Clean `armv7` Kit + Demo `.deb` (`make clean && make -j2 deb`) | **PASS** | **0 compiler warnings** (`-Wall -Wextra -Werror`, `armv7-apple-ios8.0`), `K93KitDemo` (2.2 MB, `ldid -S` signed), `.deb` (1.1 MB) |
| Host C99 Unit Tests — `clang -std=c99 -Wall -Wextra -Werror` | **PASS** | **11/11 suites, 2,750 passed, 0 failed, 0 warnings** |
| Host C99 Unit Tests — `gcc -std=c99 -Wall -Wextra -Werror` | **PASS** | **11/11 suites, 2,750 passed, 0 failed, 0 warnings** |
| ASan + UBSan (`gcc -std=c99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all`) | **PASS** | **5/5 v2.0.0 suites (`test_telemetry`: 274, `test_tls_keepalive`: 198, `test_udp_socket`: 230, `test_crypto_v2`: 1,232, `test_gpu_audio_video`: 105) — 2,039/2,039 passed, 0 leaks, 0 UB, 0 warnings** |
| Static API & Contract Checks (`tests/run_host_tests.py`) | **PASS** | `K93WheelRollerView`, umbrella, GPU/Audio/Video, `@autoreleasepool` verified |
| 10-Gate Verifier (`scripts/k93_gates.py --require-binary`) | **PASS** | **10/10 PASS, 0 violations** (including `CODE_REVIEW_V200.md` under Gate 7 and umbrella C99 under Gate 8) |
| Scaffolder End-to-End `armv7` Smoke (`shell`, `dashboard`, `terminal`, `kiosk`) | **PASS** | **4/4 templates cross-compiled with 0 warnings, `.deb` built, 10/10 gates each** |
| HIL Verifier Self-Check (`scripts/hil_verify.py --self-check`) | **PASS** | **8/8 checks passed** |
| Sysroot Verification (`sysroot/scripts/verify_sysroot.sh`) | **PASS** | **24/24 checks passed, 0 failed** |
| Optional Sysroot Recipes Dry-Run (`build_optional_libs.sh --dry-run` all 9) | **PASS** | **9/9 recipes validated cleanly (`bash -n` + dry-run)** |

---

## Downstream Integration Note

Because static library archives (`build/libK93ApplianceKit.a` and `build/modules/libK93Kit*.a`) were updated with all Wave 2 fixes while preserving full public header/ABI compatibility, downstream apps (`k93-desk`, `k93-reader`) should relink against the rebuilt archives prior to Wave 3 verification and USB HIL deployment.
