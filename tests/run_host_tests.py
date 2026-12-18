#!/usr/bin/env python3
"""
K93ApplianceKit v2.0.0 - Host C99 Unit Test, 10-Gate & Scaffolder Smoke Runner.

1. Compiles and runs all 11 pure-C99 unit test suites under BOTH clang and gcc
   with strict `-std=c99 -Wall -Wextra -Werror` (22 binary executions total).
2. Runs `scripts/k93_gates.py` (all 10 static, ABI, anti-slop, privacy,
   pure-C99 boundary, Mach-O binary, and third_party manifest gates) plus
   v2.0.0 API/contract checks and `scripts/hil_verify.py --self-check`.
3. Runs end-to-end Scaffolder Smoke Test via `scripts/k93-new-app.py` (with
   v2.0.0 Telemetry & SecretStore opt-in) in a temporary directory,
   cross-compiling generated armv7-apple-ios8.0 `.app` and `.deb` bundles with
   0 warnings and passing all 10 gates.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BUILD_LOCK = "/tmp/k93-kit-build.lock"

# ABI-compatible sqlite3.h header fallback when host lacks libsqlite3-dev headers
SQLITE3_SHIM_H = r"""#ifndef K93_HOST_SQLITE3_SHIM_H
#define K93_HOST_SQLITE3_SHIM_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
typedef struct sqlite3_backup sqlite3_backup;
typedef long long sqlite3_int64;
typedef void (*sqlite3_destructor_type)(void *);
#define SQLITE_STATIC    ((sqlite3_destructor_type)0)
#define SQLITE_TRANSIENT ((sqlite3_destructor_type)-1)
#define SQLITE_OK         0
#define SQLITE_ERROR      1
#define SQLITE_INTERNAL   2
#define SQLITE_PERM       3
#define SQLITE_ABORT      4
#define SQLITE_BUSY       5
#define SQLITE_LOCKED     6
#define SQLITE_NOMEM      7
#define SQLITE_READONLY   8
#define SQLITE_CORRUPT   11
#define SQLITE_FULL      13
#define SQLITE_CANTOPEN  14
#define SQLITE_CONSTRAINT 19
#define SQLITE_MISMATCH  20
#define SQLITE_MISUSE    21
#define SQLITE_ROW      100
#define SQLITE_DONE     101
#define SQLITE_OPEN_READONLY   0x00000001
#define SQLITE_OPEN_READWRITE  0x00000002
#define SQLITE_OPEN_CREATE     0x00000004
int sqlite3_open(const char *filename, sqlite3 **ppDb);
int sqlite3_open_v2(const char *filename, sqlite3 **ppDb, int flags, const char *zVfs);
int sqlite3_close(sqlite3 *db);
int sqlite3_close_v2(sqlite3 *db);
int sqlite3_exec(sqlite3 *db, const char *sql,
                 int (*callback)(void *, int, char **, char **),
                 void *arg, char **errmsg);
void sqlite3_free(void *ptr);
int sqlite3_errcode(sqlite3 *db);
const char *sqlite3_errmsg(sqlite3 *db);
int sqlite3_prepare_v2(sqlite3 *db, const char *zSql, int nByte,
                       sqlite3_stmt **ppStmt, const char **pzTail);
int sqlite3_reset(sqlite3_stmt *pStmt);
int sqlite3_clear_bindings(sqlite3_stmt *pStmt);
int sqlite3_bind_null(sqlite3_stmt *pStmt, int idx);
int sqlite3_bind_int(sqlite3_stmt *pStmt, int idx, int val);
int sqlite3_bind_int64(sqlite3_stmt *pStmt, int idx, sqlite3_int64 val);
int sqlite3_bind_double(sqlite3_stmt *pStmt, int idx, double val);
int sqlite3_bind_text(sqlite3_stmt *pStmt, int idx, const char *val, int nBytes,
                      sqlite3_destructor_type destructor);
int sqlite3_bind_blob(sqlite3_stmt *pStmt, int idx, const void *val, int nBytes,
                      sqlite3_destructor_type destructor);
int sqlite3_step(sqlite3_stmt *pStmt);
int sqlite3_changes(sqlite3 *db);
sqlite3_int64 sqlite3_last_insert_rowid(sqlite3 *db);
int sqlite3_column_count(sqlite3_stmt *pStmt);
int sqlite3_column_type(sqlite3_stmt *pStmt, int iCol);
int sqlite3_column_bytes(sqlite3_stmt *pStmt, int iCol);
int sqlite3_column_int(sqlite3_stmt *pStmt, int iCol);
sqlite3_int64 sqlite3_column_int64(sqlite3_stmt *pStmt, int iCol);
double sqlite3_column_double(sqlite3_stmt *pStmt, int iCol);
const unsigned char *sqlite3_column_text(sqlite3_stmt *pStmt, int iCol);
const void *sqlite3_column_blob(sqlite3_stmt *pStmt, int iCol);
int sqlite3_finalize(sqlite3_stmt *pStmt);
int sqlite3_busy_timeout(sqlite3 *db, int ms);
int sqlite3_sleep(int ms);
int sqlite3_db_release_memory(sqlite3 *db);
int sqlite3_release_memory(int n);
#ifdef __cplusplus
}
#endif
#endif
"""


def _is_build_lock_held() -> bool:
    try:
        ino = os.stat(BUILD_LOCK).st_ino
    except OSError:
        return False
    try:
        locks_lines = Path("/proc/locks").read_text(encoding="utf-8", errors="ignore").splitlines()
    except OSError:
        return False
    pid = os.getpid()
    ancestors = set()
    while pid > 1 and pid not in ancestors:
        ancestors.add(pid)
        try:
            status = Path(f"/proc/{pid}/status").read_text(encoding="utf-8", errors="ignore")
        except OSError:
            break
        m = re.search(r"^PPid:\s*(\d+)", status, flags=re.MULTILINE)
        if not m:
            break
        pid = int(m.group(1))
    suffix = f":{ino}"
    for line in locks_lines:
        parts = line.split()
        if len(parts) >= 6 and parts[1] == "FLOCK" and parts[5].endswith(suffix):
            try:
                if int(parts[4]) in ancestors:
                    return True
            except ValueError:
                continue
    return False


def _flock_prefix() -> list[str]:
    if shutil.which("flock") and not _is_build_lock_held():
        return ["flock", BUILD_LOCK]
    return []


def run_cmd(cmd: list[str], cwd: Path | None = None, timeout: int = 120, env=None) -> subprocess.CompletedProcess:
    res = subprocess.run(cmd, cwd=str(cwd) if cwd else None, text=True, capture_output=True, timeout=timeout, env=env)
    if res.returncode != 0:
        print(f"COMMAND FAILED (rc={res.returncode}): {' '.join(map(str, cmd))}", file=sys.stderr)
        if res.stdout:
            print("STDOUT:\n" + res.stdout, file=sys.stderr)
        if res.stderr:
            print("STDERR:\n" + res.stderr, file=sys.stderr)
        sys.exit(1)
    return res


def find_sqlite3_lib() -> str:
    candidates = [
        "/usr/lib/x86_64-linux-gnu/libsqlite3.so",
        "/usr/lib/x86_64-linux-gnu/libsqlite3.so.0",
        "/lib/x86_64-linux-gnu/libsqlite3.so.0",
        "/usr/lib64/libsqlite3.so",
        "/usr/lib64/libsqlite3.so.0",
        "/usr/lib/libsqlite3.so",
        "/usr/lib/libsqlite3.so.0",
    ]
    for path in candidates:
        if os.path.exists(path):
            return path
    return "-lsqlite3"


def compile_third_party(comp_bin: str, comp_name: str, tmp_dir: Path) -> dict[str, list[Path]]:
    tp_flags = [
        "-std=c99",
        "-O2",
        "-Wno-unused-function",
        "-Wno-unused-parameter",
        "-Wno-sign-compare",
        "-Wno-missing-field-initializers",
        "-Wno-implicit-fallthrough",
    ]
    out_dir = tmp_dir / f"tp_{comp_name}"
    out_dir.mkdir(parents=True, exist_ok=True)

    objs: dict[str, list[Path]] = {"yyjson": [], "md4c": [], "miniz": [], "vterm": []}

    single_libs = [
        ("yyjson", REPO / "third_party/yyjson/yyjson.c", [REPO / "third_party/yyjson"]),
        ("md4c", REPO / "third_party/md4c/md4c.c", [REPO / "third_party/md4c"]),
        ("miniz", REPO / "third_party/miniz/miniz.c", [REPO / "third_party/miniz"]),
    ]
    for key, src, incs in single_libs:
        obj = out_dir / f"{key}.o"
        cmd = _flock_prefix() + [comp_bin] + tp_flags
        for inc in incs:
            cmd.extend(["-I", str(inc)])
        cmd.extend(["-c", str(src), "-o", str(obj)])
        run_cmd(cmd)
        objs[key].append(obj)

    vterm_srcs = sorted((REPO / "third_party/libvterm/src").glob("*.c"))
    for src in vterm_srcs:
        obj = out_dir / f"vterm_{src.stem}.o"
        cmd = _flock_prefix() + [
            comp_bin,
            *tp_flags,
            "-I", str(REPO / "third_party/libvterm/include"),
            "-I", str(REPO / "third_party/libvterm/src"),
            "-c", str(src),
            "-o", str(obj),
        ]
        run_cmd(cmd)
        objs["vterm"].append(obj)

    return objs


def run_c99_suites(tmp_dir: Path, compiler: str = "both") -> int:
    clang_bin = shutil.which("clang")
    gcc_bin = shutil.which("gcc")
    if compiler == "clang":
        if not clang_bin:
            print("FAIL: clang is required on PATH", file=sys.stderr)
            sys.exit(1)
        compilers = (("clang", clang_bin),)
    elif compiler == "gcc":
        if not gcc_bin:
            print("FAIL: gcc is required on PATH", file=sys.stderr)
            sys.exit(1)
        compilers = (("gcc", gcc_bin),)
    else:
        if not clang_bin or not gcc_bin:
            print(f"FAIL: Both clang and gcc are required (clang={clang_bin}, gcc={gcc_bin})", file=sys.stderr)
            sys.exit(1)
        compilers = (("clang", clang_bin), ("gcc", gcc_bin))

    sqlite_lib = find_sqlite3_lib()
    inc_flags = [
        "-I", str(REPO / "include"),
        "-I", str(REPO / "src"),
        "-I", str(REPO / "third_party"),
        "-I", str(REPO / "third_party/miniz"),
        "-I", str(REPO / "third_party/yyjson"),
        "-I", str(REPO / "third_party/md4c"),
        "-I", str(REPO / "third_party/libvterm/include"),
    ]
    if not Path("/usr/include/sqlite3.h").is_file():
        shim_dir = tmp_dir / "shim_inc"
        shim_dir.mkdir(parents=True, exist_ok=True)
        (shim_dir / "sqlite3.h").write_text(SQLITE3_SHIM_H, encoding="utf-8")
        inc_flags.extend(["-I", str(shim_dir)])

    suite_specs = [
        (
            "test_core",
            [REPO / "tests/test_core.c", REPO / "src/core/K93RingBuffer.c", REPO / "src/core/K93JSON.c"],
            ["yyjson"],
            ["-lm"],
        ),
        (
            "test_crypto",
            [REPO / "tests/test_crypto.c", REPO / "src/core/K93Crypto.c"],
            [],
            [],
        ),
        (
            "test_crypto_v2",
            [REPO / "tests/test_crypto_v2.c", REPO / "src/core/K93Crypto.c"],
            [],
            [],
        ),
        (
            "test_sqlite",
            [REPO / "tests/test_sqlite.c", REPO / "src/core/K93SQLite.c"],
            [],
            [sqlite_lib],
        ),
        (
            "test_telemetry",
            [REPO / "tests/test_telemetry.c", REPO / "src/core/K93TelemetryCore.c"],
            [],
            ["-lpthread", "-lm"],
        ),
        (
            "test_net",
            [
                REPO / "tests/test_net.c",
                REPO / "src/net/K93CABundle.c",
                REPO / "src/net/K93TLSStream.c",
                REPO / "src/net/K93HTTPParser.c",
                REPO / "src/net/K93SSEParser.c",
                REPO / "src/net/K93WebSocket.c",
                REPO / "src/net/K93MQTTClient.c",
                REPO / "src/net/K93LANServer.c",
                REPO / "src/core/K93Crypto.c",
            ],
            ["miniz"],
            ["-lpthread"],
        ),
        (
            "test_tls_keepalive",
            [
                REPO / "tests/test_tls_keepalive.c",
                REPO / "src/net/K93TLSStream.c",
                REPO / "src/net/K93CABundle.c",
                REPO / "src/core/K93Crypto.c",
            ],
            [],
            ["-lpthread"],
        ),
        (
            "test_udp_socket",
            [REPO / "tests/test_udp_socket.c", REPO / "src/net/K93UDPSocket.c"],
            [],
            [],
        ),
        (
            "test_ui_tokens_md",
            [REPO / "tests/test_ui_tokens_md.c", REPO / "src/ui/K93MarkdownRenderer.c"],
            ["md4c"],
            ["-lm"],
        ),
        (
            "test_media_dsp_term",
            [
                REPO / "tests/test_media_dsp_term.c",
                REPO / "src/gpu/K93GLESFramebufferMath.c",
                REPO / "src/gpu/K93TerminalCore.c",
                REPO / "src/video/K93H264Parser.c",
                REPO / "src/audio/K93DSP.c",
            ],
            ["vterm"],
            ["-lm"],
        ),
        (
            "test_gpu_audio_video",
            [
                REPO / "tests/test_gpu_audio_video.c",
                REPO / "src/gpu/K93GLESFramebufferMath.c",
                REPO / "src/video/K93H264Parser.c",
                REPO / "src/core/K93RingBuffer.c",
            ],
            [],
            ["-lm"],
        ),
    ]

    total_runs = 0
    for comp_name, comp_bin in compilers:
        print(f"=== Host C99 Unit Tests ({comp_name} -std=c99 -Wall -Wextra -Werror) ===")
        tp_objs = compile_third_party(comp_bin, comp_name, tmp_dir)
        for name, srcs, tp_keys, libs in suite_specs:
            out_bin = tmp_dir / f"{comp_name}_{name}"
            cmd = _flock_prefix() + [
                comp_bin,
                "-std=c99",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O2",
                "-DHAVE_MBEDTLS=0",
            ] + inc_flags
            cmd.extend(str(s) for s in srcs)
            for k in tp_keys:
                cmd.extend(str(o) for o in tp_objs[k])
            cmd.extend(["-o", str(out_bin)])
            cmd.extend(libs)
            run_cmd(cmd)

            res = run_cmd([str(out_bin)], timeout=60)
            summary = res.stdout.strip()
            print(f"  [PASS/{comp_name}] {summary}")
            total_runs += 1
    return total_runs


def run_wheel_roller_and_inset_checks() -> None:
    print("=== Static Check: K93WheelRollerView (Zero UIPickerView) & Diagnostics Top Inset ===")
    overlay_h = (REPO / "src/ui/K93OverlayViewController.h").read_text(encoding="utf-8")
    overlay_m = (REPO / "src/ui/K93OverlayViewController.m").read_text(encoding="utf-8")
    demo_shell_m = (REPO / "demo/K93KitDemoShell.m").read_text(encoding="utf-8")

    errors: list[str] = []
    for rel, txt in (("src/ui/K93OverlayViewController.h", overlay_h), ("src/ui/K93OverlayViewController.m", overlay_m)):
        for bad in ("UIPickerView", "K93ThemedWheelPickerView"):
            if bad in txt:
                errors.append(f"{rel}: forbidden symbol {bad!r} still present")

    for req in ("@interface K93WheelRollerView : UIView", "K93WheelRollerView *pickerView"):
        if req not in overlay_h:
            errors.append(f"src/ui/K93OverlayViewController.h: missing {req!r}")

    for req in (
        "@implementation K93WheelRollerView",
        "pickerSelectionHighlightView",
        "UIScrollViewDecelerationRateFast",
        "scrollViewWillEndDragging:",
        "scrollViewDidScroll:",
        "didSelectRowAtIndexPath:",
    ):
        if req not in overlay_m:
            errors.append(f"src/ui/K93OverlayViewController.m: missing {req!r}")

    if "diagnosticsVC.topContentInset = 76.0f" not in demo_shell_m:
        errors.append("demo/K93KitDemoShell.m: missing diagnosticsVC.topContentInset = 76.0f")

    kit_h = (REPO / "include/K93ApplianceKit.h").read_text(encoding="utf-8")
    for req in (
        'K93_APPLIANCE_KIT_VERSION_STRING "2.0.0"',
        '#include "core/K93TelemetryCore.h"',
        '#include "net/K93UDPSocket.h"',
        '#import "runtime/K93TelemetryRecorder.h"',
        '#import "runtime/K93SecretStore.h"',
        '#import "net/K93LANDiscovery.h"',
        '#import "ui/K93TelemetryInspectorViewController.h"',
        '#import "ui/K93SettingsFormViewController.h"',
        '#import "ui/K93SplitViewController.h"',
        '#import "ui/K93ShortcutHUDView.h"',
    ):
        if req not in kit_h:
            errors.append(f"include/K93ApplianceKit.h: missing {req!r}")

    fb_h = (REPO / "src/gpu/K93GLESFramebufferRenderer.h").read_text(encoding="utf-8")
    fb_m = (REPO / "src/gpu/K93GLESFramebufferRenderer.m").read_text(encoding="utf-8")
    for req in (
        "K93GLESPixelFormatRGB565 = 2",
        "- (CGRect)renderedContentRectForBounds:(CGRect)bounds;",
        "- (CGRect)renderedContentRect;",
        "- (BOOL)uploadWaterfallRow:(const void *)rowPixels;",
    ):
        if req not in fb_h:
            errors.append(f"src/gpu/K93GLESFramebufferRenderer.h: missing {req!r}")
    for req in ("GL_UNSIGNED_SHORT_5_6_5", "k93_gles_unpack_alignment", "k93_gles_pack_dirty_rows", "renderedContentRectForBounds:", "uRowOffset"):
        if req not in fb_m:
            errors.append(f"src/gpu/K93GLESFramebufferRenderer.m: missing {req!r}")

    audio_h = (REPO / "src/audio/K93AudioEngine.h").read_text(encoding="utf-8")
    if "K93AudioBackendModeAudioUnit" not in audio_h:
        errors.append("src/audio/K93AudioEngine.h: missing K93AudioBackendModeAudioUnit")

    dec_h = (REPO / "src/video/K93H264Decoder.h").read_text(encoding="utf-8")
    if "- (void)trimMemory;" not in dec_h:
        errors.append("src/video/K93H264Decoder.h: missing -trimMemory")

    for req in (
        "@interface K93CredentialsPromptSheet : K93OverlayViewController",
        "errorBannerText",
        "showUsernameField",
        "usernamePlaceholder",
        "passwordPlaceholder",
        "initialUsername",
        "rememberCredentials",
        "showRememberToggle",
        "passwordKeyboardType",
        "securePasswordEntry",
        "+ (instancetype)presentFrom:(UIViewController *)presenter",
    ):
        if req not in overlay_h:
            errors.append(f"src/ui/K93OverlayViewController.h: missing {req!r}")
    if "@implementation K93CredentialsPromptSheet" not in overlay_m:
        errors.append("src/ui/K93OverlayViewController.m: missing @implementation K93CredentialsPromptSheet")

    for rel in (
        "src/net/K93NetClient.m",
        "src/video/K93H264Decoder.m",
        "src/video/K93H264Encoder.m",
        "src/audio/K93AudioEngine.m",
        "src/audio/K93MIDIClient.m",
    ):
        src_txt = (REPO / rel).read_text(encoding="utf-8")
        if "@autoreleasepool" not in src_txt:
            errors.append(f"{rel}: missing @autoreleasepool in background/callback paths")

    if errors:
        for err in errors:
            print(f"  [FAIL] {err}", file=sys.stderr)
        sys.exit(1)
    print("  [PASS] K93WheelRollerView, v2.0.0 umbrella/GPU/Audio/Video/CredentialsPromptSheet APIs, and @autoreleasepool checks verified")


def run_gates(require_binary: bool) -> None:
    run_wheel_roller_and_inset_checks()
    print("=== Running scripts/hil_verify.py --self-check ===")
    hil_res = run_cmd([sys.executable, str(REPO / "scripts/hil_verify.py"), "--self-check"], timeout=60)
    print(hil_res.stdout.strip())
    print("=== Running scripts/k93_gates.py (All 10 Gates) ===")
    demo_bin = REPO / "build/K93KitDemo.app/K93KitDemo"
    cmd = [sys.executable, str(REPO / "scripts/k93_gates.py"), "--repo", str(REPO)]
    if demo_bin.is_file() or require_binary:
        cmd.extend(["--binary", str(demo_bin)])
    if require_binary:
        cmd.append("--require-binary")
    res = run_cmd(cmd, timeout=300)
    print(res.stdout.strip())


def run_scaffold_smoke_test(tmp_dir: Path, templates: list[str]) -> None:
    print(f"=== Scaffolder End-to-End armv7 Smoke Test ({', '.join(templates)}) ===")
    kit_lib = REPO / "build/libK93ApplianceKit.a"
    mod_base = REPO / "build/modules/libK93KitBase.a"
    if not kit_lib.is_file() or not mod_base.is_file():
        print("  Building K93ApplianceKit static libraries first (`make kit`)...")
        run_cmd(_flock_prefix() + ["make", "-C", str(REPO), "kit"], timeout=300)

    out_deb_dir = tmp_dir / "scaffold_debs"
    out_deb_dir.mkdir(parents=True, exist_ok=True)
    for tpl in templates:
        app_name = f"K93Smoke{tpl.capitalize()}"
        app_pkg = f"org.olekkut.k93smoke{tpl}"
        app_dir = tmp_dir / f"app_{tpl}"
        run_cmd([
            sys.executable,
            str(REPO / "scripts/k93-new-app.py"),
            "--name", app_name,
            "--pkg", app_pkg,
            "--out", str(app_dir),
            "--template", tpl,
            "--with-telemetry",
            "--with-secret-store",
            "--kit-dir", str(REPO),
        ])
        run_cmd(
            _flock_prefix() + [
                "make", "-C", str(app_dir),
                f"K93_DEB_OUT_DIR={out_deb_dir}",
                "deb",
            ],
            timeout=180,
        )
        app_bin = app_dir / "build" / f"{app_name}.app" / app_name
        deb_file = out_deb_dir / f"{app_pkg}_1.0.0_iphoneos-arm.deb"
        if not app_bin.is_file():
            print(f"FAIL: Scaffolded binary missing: {app_bin}", file=sys.stderr)
            sys.exit(1)
        if not deb_file.is_file():
            print(f"FAIL: Scaffolded .deb missing: {deb_file}", file=sys.stderr)
            sys.exit(1)

        gate_res = run_cmd([
            sys.executable,
            str(REPO / "scripts/k93_gates.py"),
            "--repo", str(app_dir),
            "--kit-dir", str(REPO),
            "--binary", str(app_bin),
            "--require-binary",
        ])
        gate_tail = gate_res.stdout.strip().splitlines()[-1]
        print(
            f"  [PASS/scaffold:{tpl}] {app_name}.app ({app_bin.stat().st_size // 1024} KB) + "
            f"{deb_file.name} ({deb_file.stat().st_size // 1024} KB) | {gate_tail}"
        )


def main() -> int:
    parser = argparse.ArgumentParser(description="K93ApplianceKit v2.0.0 host test, gate, and scaffolder smoke suite")
    parser.add_argument("--compiler", choices=("both", "clang", "gcc"), default="both", help="Host C99 compiler(s) to run (default: both)")
    parser.add_argument("--skip-c99", action="store_true", help="Skip pure-C99 unit test suites")
    parser.add_argument("--skip-gates", action="store_true", help="Skip scripts/k93_gates.py")
    parser.add_argument("--skip-scaffold", action="store_true", help="Skip end-to-end armv7 scaffolder smoke test")
    parser.add_argument("--require-binary", action="store_true", help="Require build/K93KitDemo.app/K93KitDemo in Gate 9")
    parser.add_argument(
        "--templates",
        default="shell,dashboard,terminal,kiosk",
        help="Comma-separated scaffold templates to smoke-test (default: shell,dashboard,terminal,kiosk)",
    )
    args = parser.parse_args()

    tmp_dir = Path(tempfile.mkdtemp(prefix="k93-kit-host-tests-"))
    try:
        runs = 0 if args.skip_c99 else run_c99_suites(tmp_dir, compiler=args.compiler)
        if not args.skip_gates:
            run_gates(require_binary=args.require_binary)
        if not args.skip_scaffold:
            templates = [t.strip() for t in args.templates.split(",") if t.strip()]
            run_scaffold_smoke_test(tmp_dir, templates)
        print(f"=== K93ApplianceKit v2.0.0 Host Test Suite: ALL PASS ({runs} clang+gcc C99 runs + 10 gates + armv7 scaffold smoke) ===")
        return 0
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
