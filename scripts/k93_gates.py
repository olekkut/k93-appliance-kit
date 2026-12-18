#!/usr/bin/env python3
"""
K93ApplianceKit v2.0.0 - Reusable 10-Gate Static, ABI, Binary, Anti-Slop & Privacy Verifier

Usable on K93ApplianceKit itself AND on every downstream iPad 2 app scaffolded by
scripts/k93-new-app.py.

Gates enforced:
  1. Zero UIAlertController / UIPickerView
  2. Zero UIVisualEffectView / UIWebView / WKWebView
  3. Zero kCGImageSourceSubsampleFactor & unchecked [UIImage imageWithData:] (+ iOS 9+ traps)
  4. Zero CoreAnimation offscreen FBO drop shadows & scroll-surface cornerRadius+masksToBounds
  5. Zero C++17 iOS 8 libc++.dylib ABI traps
  6. Zero AI-slop Unicode characters in UI strings
  7. Privacy Gate (zero private paths, hostnames, briefs, or secrets in tracked files)
  8. Strict Pure-C99 Boundary on src/**/*.c (zero ObjC/UIKit + clang & gcc -std=c99 -Werror)
  9. 32-bit armv7 Mach-O Binary Verification (otool / nm / strings / lipo when --binary exists)
 10. third_party/ LICENSE & MANIFEST.md SHA-256 Integrity
"""

from __future__ import annotations

import argparse
import getpass
import hashlib
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
from pathlib import Path

BUILD_LOCK = "/tmp/k93-kit-build.lock"
CODE_EXTS = {".h", ".c", ".m", ".mm"}
TEXT_SCAN_EXTS = {
    ".h", ".c", ".m", ".mm", ".py", ".sh", ".mk", ".md", ".txt",
    ".plist", ".json", ".yml", ".yaml", ".in", ".env", ".pem",
    ".key", ".conf", ".cmake", ".xml", ".cfg", "",
}
SKIP_DIRS = {".git", "build", "__pycache__", ".venv", "venv"}

# Fallback ABI-compatible sqlite3.h shim for Linux hosts without libsqlite3-dev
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
sqlite3_backup *sqlite3_backup_init(sqlite3 *pDest, const char *zDestName,
                                    sqlite3 *pSource, const char *zSourceName);
int sqlite3_backup_step(sqlite3_backup *p, int nPage);
int sqlite3_backup_finish(sqlite3_backup *p);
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


def strip_c_comments_preserve_lines(text: str) -> str:
    """
    Strip /* ... */ and // ... comments while preserving string/char literals and
    exact newline line numbers so code symbol checks never false-positive on comments.
    """
    out: list[str] = []
    i = 0
    n = len(text)
    in_str = False
    in_chr = False
    in_line_comment = False
    in_block_comment = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
                out.append("\n")
            else:
                out.append(" ")
            i += 1
            continue

        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                out.append("  ")
                i += 2
            elif ch == "\n":
                out.append("\n")
                i += 1
            else:
                out.append(" ")
                i += 1
            continue

        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue

        if in_chr:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == "'":
                in_chr = False
            i += 1
            continue

        if ch == "/" and nxt == "/":
            in_line_comment = True
            out.append("  ")
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block_comment = True
            out.append("  ")
            i += 2
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
            continue
        if ch == "'":
            in_chr = True
            out.append(ch)
            i += 1
            continue

        out.append(ch)
        i += 1

    return "".join(out)


def extract_string_literals_with_lines(text: str) -> list[tuple[int, str]]:
    """
    Extract C / ObjC string literals (after stripping comments) with their 1-based line numbers.
    """
    stripped = strip_c_comments_preserve_lines(text)
    results: list[tuple[int, str]] = []
    i = 0
    n = len(stripped)
    lineno = 1
    in_chr = False

    while i < n:
        ch = stripped[i]
        if ch == "\n":
            lineno += 1
            i += 1
            continue
        if in_chr:
            if ch == "\\" and i + 1 < n:
                if stripped[i + 1] == "\n":
                    lineno += 1
                i += 2
                continue
            if ch == "'":
                in_chr = False
            i += 1
            continue
        if ch == "'":
            in_chr = True
            i += 1
            continue
        if ch == '"':
            start_line = lineno
            buf: list[str] = []
            i += 1
            while i < n:
                c = stripped[i]
                if c == "\\" and i + 1 < n:
                    buf.append(c)
                    buf.append(stripped[i + 1])
                    if stripped[i + 1] == "\n":
                        lineno += 1
                    i += 2
                    continue
                if c == '"':
                    i += 1
                    break
                if c == "\n":
                    lineno += 1
                buf.append(c)
                i += 1
            results.append((start_line, "".join(buf)))
            continue
        i += 1
    return results


def iter_code_files(repo_root: Path, roots=("src", "include", "demo")) -> list[Path]:
    files: list[Path] = []
    for rel in roots:
        base = repo_root / rel
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            if p.is_file() and p.suffix.lower() in CODE_EXTS:
                files.append(p)
    return files


# ==============================================================================
# Gate 1: Zero UIAlertController / UIPickerView
# ==============================================================================
def gate_1_zero_alert_controller(repo_root: Path) -> tuple[bool, str, list[str]]:
    pat = re.compile(r"\b(?:UIAlertController|UIAlertAction|UIPickerView)\b")
    files = iter_code_files(repo_root)
    violations: list[str] = []
    for p in files:
        code = strip_c_comments_preserve_lines(p.read_text(encoding="utf-8", errors="replace"))
        rel = p.relative_to(repo_root)
        for lineno, line in enumerate(code.splitlines(), 1):
            m = pat.search(line)
            if m:
                violations.append(f"{rel}:{lineno}: forbidden symbol {m.group(0)!r}: {line.strip()[:120]}")
    return (
        len(violations) == 0,
        f"Gate 1 [Zero UIAlertController/UIPickerView]: scanned {len(files)} files, {len(violations)} violation(s)",
        violations,
    )


# ==============================================================================
# Gate 2: Zero UIVisualEffectView / UIWebView / WKWebView
# ==============================================================================
def gate_2_zero_blur_webview(repo_root: Path) -> tuple[bool, str, list[str]]:
    pat = re.compile(
        r"\b(?:UIVisualEffectView|UIBlurEffect|UIVibrancyEffect|UIBlurEffectStyle|"
        r"UIWebView|WKWebView|WKWebViewConfiguration|WKUserContentController)\b"
    )
    files = iter_code_files(repo_root)
    violations: list[str] = []
    for p in files:
        code = strip_c_comments_preserve_lines(p.read_text(encoding="utf-8", errors="replace"))
        rel = p.relative_to(repo_root)
        for lineno, line in enumerate(code.splitlines(), 1):
            m = pat.search(line)
            if m:
                violations.append(f"{rel}:{lineno}: forbidden blur/webview symbol {m.group(0)!r}: {line.strip()[:120]}")
    return (
        len(violations) == 0,
        f"Gate 2 [Zero UIVisualEffectView/UIWebView/WKWebView]: scanned {len(files)} files, {len(violations)} violation(s)",
        violations,
    )


# ==============================================================================
# Gate 3: Zero kCGImageSourceSubsampleFactor & unchecked [UIImage imageWithData:]
# ==============================================================================
def gate_3_image_ios8_safety(repo_root: Path) -> tuple[bool, str, list[str]]:
    subsample_re = re.compile(r"\bkCGImageSourceSubsampleFactor\b")
    img_data_re = re.compile(
        r"\[\s*UIImage\s+imageWithData\s*:|\[\s*\[\s*UIImage\s+alloc\s*\]\s+initWithData\s*:"
    )
    ios9_re = re.compile(
        r"\b(?:UIStackView|NSLayoutAnchor|UILayoutGuide|"
        r"monospacedDigitSystemFontOfSize|leadingAnchor|trailingAnchor|"
        r"topAnchor|bottomAnchor|widthAnchor|heightAnchor|centerXAnchor|centerYAnchor|"
        r"layoutMarginsGuide|readableContentGuide|discoverabilityTitle|"
        r"loadViewIfNeeded|viewIfLoaded|"
        r"lowPowerModeEnabled|CMSampleBufferCreateReady|"
        r"getentropy|os_unfair_lock|clock_gettime)\b"
    )
    files = iter_code_files(repo_root)
    violations: list[str] = []
    for p in files:
        code = strip_c_comments_preserve_lines(p.read_text(encoding="utf-8", errors="replace"))
        rel = p.relative_to(repo_root)
        for lineno, line in enumerate(code.splitlines(), 1):
            for label, rx in (
                ("iOS 9+ kCGImageSourceSubsampleFactor", subsample_re),
                ("unchecked [UIImage imageWithData:]", img_data_re),
                ("iOS 9+ UIKit API", ios9_re),
            ):
                m = rx.search(line)
                if m:
                    violations.append(f"{rel}:{lineno}: {label} ({m.group(0)!r}): {line.strip()[:120]}")
    return (
        len(violations) == 0,
        f"Gate 3 [Zero kCGImageSourceSubsampleFactor & imageWithData:]: scanned {len(files)} files, {len(violations)} violation(s)",
        violations,
    )


# ==============================================================================
# Gate 4: Zero Offscreen FBO Shadows & Scroll-Surface cornerRadius+masksToBounds
# ==============================================================================
def gate_4_zero_fbo_shadows(repo_root: Path) -> tuple[bool, str, list[str]]:
    shadow_re = re.compile(r"\b(?:shadowOpacity|shadowRadius|shadowPath|shadowOffset)\b")
    scroll_surface_re = re.compile(
        r"\b(?:UITableViewCell|UICollectionViewCell|cellForRowAtIndexPath|cellForItemAtIndexPath)\b"
    )
    cr_nonzero_re = re.compile(r"\.cornerRadius\s*=\s*(?!0(?:\.0+)?f?\s*;)[^;]+;")
    mask_yes_re = re.compile(r"\.(?:masksToBounds|clipsToBounds)\s*=\s*YES\b")
    files = iter_code_files(repo_root)
    violations: list[str] = []
    for p in files:
        code = strip_c_comments_preserve_lines(p.read_text(encoding="utf-8", errors="replace"))
        rel = p.relative_to(repo_root)
        lines = code.splitlines()
        is_scroll_cell_file = bool(scroll_surface_re.search(code))
        for idx, line in enumerate(lines):
            lineno = idx + 1
            m = shadow_re.search(line)
            if m:
                violations.append(f"{rel}:{lineno}: forbidden CoreAnimation drop-shadow {m.group(0)!r}: {line.strip()[:120]}")
            if is_scroll_cell_file and cr_nonzero_re.search(line):
                window = "\n".join(lines[max(0, idx - 6) : min(len(lines), idx + 7)])
                if mask_yes_re.search(window):
                    violations.append(
                        f"{rel}:{lineno}: offscreen FBO risk (cornerRadius + masksToBounds=YES in scroll/cell surface): {line.strip()[:120]}"
                    )
    return (
        len(violations) == 0,
        f"Gate 4 [Zero Offscreen FBO Shadows / Scroll Clipping]: scanned {len(files)} files, {len(violations)} violation(s)",
        violations,
    )


# ==============================================================================
# Gate 5: Zero C++17 iOS 8 libc++.dylib ABI Traps
# ==============================================================================
def gate_5_zero_cpp17_abi(repo_root: Path) -> tuple[bool, str, list[str]]:
    cpp_exts = {".cpp", ".cc", ".cxx", ".hpp", ".hh", ".hxx", ".mm"}
    trap_re = re.compile(
        r"\bstd::(?:filesystem|optional|variant|any|string_view|shared_mutex|"
        r"bad_optional_access|bad_variant_access|bad_any_cast)\b|"
        r"#\s*include\s*<(?:filesystem|optional|variant|any|string_view|shared_mutex)>"
    )
    violations: list[str] = []
    scanned = 0
    for rel_root in ("src", "demo"):
        base = repo_root / rel_root
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file():
                continue
            ext = p.suffix.lower()
            if ext in cpp_exts:
                violations.append(f"{p.relative_to(repo_root)}: forbidden C++/ObjC++ source under pure C99 + ObjC ARC kit")
                scanned += 1
                continue
            if ext in CODE_EXTS:
                scanned += 1
                code = strip_c_comments_preserve_lines(p.read_text(encoding="utf-8", errors="replace"))
                for lineno, line in enumerate(code.splitlines(), 1):
                    m = trap_re.search(line)
                    if m:
                        violations.append(
                            f"{p.relative_to(repo_root)}:{lineno}: forbidden C++17 ABI symbol {m.group(0)!r}"
                        )
    return (
        len(violations) == 0,
        f"Gate 5 [Zero C++17 iOS 8 ABI Traps]: scanned {scanned} files, {len(violations)} violation(s)",
        violations,
    )


# ==============================================================================
# Gate 6: Zero AI-Slop Unicode in UI Strings
# ==============================================================================
def gate_6_anti_slop_unicode(repo_root: Path) -> tuple[bool, str, list[str]]:
    forbidden_chars = {
        "\u2014": "U+2014 (EM DASH)",
        "\u2013": "U+2013 (EN DASH)",
        "\u2022": "U+2022 (BULLET)",
        "\u25cf": "U+25CF (BLACK CIRCLE)",
        "\u00b7": "U+00B7 (MIDDLE DOT)",
    }
    escape_re = re.compile(
        r"\\u(?:2014|2013|2022|25cf|00b7)|"
        r"\\U0000(?:2014|2013|2022|25cf|00b7)|"
        r"\\xe2\\x80\\x(?:94|93|a2)|\\xe2\\x97\\x8f|\\xc2\\xb7|"
        r"&(?:mdash|ndash|bull|middot|#8212|#8211|#8226|#9679|#183);",
        re.IGNORECASE,
    )
    files = iter_code_files(repo_root)
    violations: list[str] = []
    for p in files:
        text = p.read_text(encoding="utf-8", errors="replace")
        rel = p.relative_to(repo_root)
        for lineno, literal in extract_string_literals_with_lines(text):
            for ch, desc in forbidden_chars.items():
                if ch in literal:
                    violations.append(f"{rel}:{lineno}: forbidden {desc} in UI string literal {literal[:80]!r}")
            m = escape_re.search(literal)
            if m:
                violations.append(f"{rel}:{lineno}: forbidden escaped slop token {m.group(0)!r} in string {literal[:80]!r}")
    return (
        len(violations) == 0,
        f"Gate 6 [Zero AI-Slop Unicode in UI Strings]: scanned {len(files)} files, {len(violations)} violation(s)",
        violations,
    )


# ==============================================================================
# Gate 7: Privacy Gate (Zero Private Paths, Hostnames, Briefs, Secrets)
# ==============================================================================
def gate_7_privacy(repo_root: Path) -> tuple[bool, str, list[str]]:
    violations: list[str] = []

    # Check git tracked & staged files for brief files if inside a git repo
    if (repo_root / ".git").exists() and shutil.which("git"):
        for args, label in (
            (["git", "-C", str(repo_root), "ls-files"], "tracked"),
            (["git", "-C", str(repo_root), "diff", "--cached", "--name-only"], "staged"),
        ):
            res = subprocess.run(args, text=True, capture_output=True)
            if res.returncode == 0:
                for fname in res.stdout.splitlines():
                    if re.search(r"(?:K93APPLIANCEKIT|PHASE6_.*)_?BRIEF\.md$", fname):
                        violations.append(f"git {label} private brief file forbidden: {fname}")

    # Build sensitive token list dynamically (no private literals embedded in this script)
    sensitive_literals: list[tuple[str, str]] = []
    home_str = str(Path.home())
    if len(home_str) > 5 and home_str != "/root":
        sensitive_literals.append((home_str, "private home directory path"))
    try:
        user = getpass.getuser()
        if user and user not in ("root", "ubuntu", "runner", "user", "mobile"):
            sensitive_literals.append((f"/home/{user}", "private /home/<user> path"))
            sensitive_literals.append((f"/Users/{user}", "private /Users/<user> path"))
    except Exception:
        pass
    try:
        host = socket.gethostname().strip()
        if host and len(host) >= 5 and host not in ("localhost", "ubuntu", "linux"):
            sensitive_literals.append((host, "private build host name"))
    except Exception:
        pass

    # Dynamically assembled private host & secret signatures
    sensitive_literals.extend([
        ("nucbox" + "g5", "private host identifier"),
        ("spacebox" + "-dev", "private host identifier"),
        ("-----BEGIN " + "OPENSSH PRIVATE KEY-----", "private SSH key"),
        ("-----BEGIN RSA " + "PRIVATE KEY-----", "private RSA key"),
        ("-----BEGIN EC " + "PRIVATE KEY-----", "private EC key"),
        ("sk-" + "ant-", "API secret token"),
        ("sk-" + "proj-", "API secret token"),
        ("sk-" + "live-", "API secret token"),
        ("ghp" + "_", "GitHub personal access token"),
        ("gho" + "_", "GitHub OAuth token"),
        ("ghu" + "_", "GitHub user-to-server token"),
        ("ghs" + "_", "GitHub server-to-server token"),
        ("ghr" + "_", "GitHub refresh token"),
        ("github_" + "pat_", "GitHub PAT"),
    ])
    sensitive_lower = [(n.lower(), d) for n, d in sensitive_literals]
    generic_home_re = re.compile(r"(?:/home/|/Users/)([A-Za-z0-9._\-]{2,32})/")
    safe_home_users = {"user", "ubuntu", "runner", "mobile", "root", "dev", "ci", "example", "alice", "bob", "youruser"}

    files_scanned = 0
    for root, dirs, filenames in os.walk(repo_root):
        dirs[:] = [d for d in sorted(dirs) if d not in SKIP_DIRS]
        root_path = Path(root)
        # Skip third_party upstream files
        try:
            rel_root = root_path.relative_to(repo_root)
            if rel_root.parts and rel_root.parts[0] == "third_party":
                dirs[:] = []
                continue
        except ValueError:
            pass
        for fname in sorted(filenames):
            if fname == "K93APPLIANCEKIT_BRIEF.md" or fname.endswith("_BRIEF.md"):
                continue
            p = root_path / fname
            if p.suffix.lower() not in TEXT_SCAN_EXTS:
                continue
            try:
                raw = p.read_bytes()
            except OSError:
                continue
            if b"\x00" in raw[:4096]:
                continue
            files_scanned += 1
            text = raw.decode("utf-8", errors="replace")
            rel = p.relative_to(repo_root)
            for lineno, line in enumerate(text.splitlines(), 1):
                line_low = line.lower()
                matched = False
                for needle_low, desc in sensitive_lower:
                    if needle_low in line_low:
                        violations.append(f"{rel}:{lineno}: {desc} detected")
                        matched = True
                        break
                if not matched:
                    for hm in generic_home_re.finditer(line):
                        uname = hm.group(1).lower()
                        if uname not in safe_home_users and not uname.startswith("<"):
                            violations.append(f"{rel}:{lineno}: hardcoded home directory path detected")
                            break

    return (
        len(violations) == 0,
        f"Gate 7 [Privacy Gate]: scanned {files_scanned} tracked/repo text files, {len(violations)} violation(s)",
        violations,
    )


# ==============================================================================
# Gate 8: Strict Pure-C99 Boundary on src/**/*.c
# ==============================================================================
def gate_8_pure_c99_boundary(repo_root: Path, kit_dir: Path | None, skip_compile: bool = False) -> tuple[bool, str, list[str]]:
    src_dir = repo_root / "src"
    c_files = sorted(src_dir.rglob("*.c")) if src_dir.is_dir() else []

    is_kit_repo = (repo_root / "make/k93kit.mk").is_file()
    if not c_files:
        if is_kit_repo:
            return False, "Gate 8 [Pure-C99 Boundary]: no .c files found under src/", ["No .c files found in kit src/"]
        return True, "Gate 8 [Pure-C99 Boundary]: 0 .c files under downstream app src/ (OK)", []

    # Disallowed Apple/ObjC headers (Accelerate allowed ONLY inside #ifdef __APPLE__ guard for NEON vDSP)
    apple_hdr_re = re.compile(
        r"^\s*#\s*(?:import\b|include\s*[<\"](?:"
        r"UIKit|Foundation|CoreFoundation|CoreGraphics|CoreText|QuartzCore|"
        r"ImageIO|AVFoundation|VideoToolbox|CoreMedia|CoreVideo|OpenGLES|"
        r"AudioToolbox|CoreAudio|CoreMIDI|CFNetwork|Security|MobileCoreServices|"
        r"MediaPlayer|CommonCrypto|objc|mach|SystemConfiguration"
        r")[/>.\"])",
        re.IGNORECASE,
    )
    accel_hdr_re = re.compile(r"^\s*#\s*include\s*[<\"](?:Accelerate)[/>.\"]", re.IGNORECASE)
    objc_kw_re = re.compile(r"^\s*@(?:interface|implementation|protocol|property|class)\b")
    apple_if_re = re.compile(r"^\s*#\s*(?:ifdef\s+__APPLE__|if\b(?![^\n]*!\s*defined\s*\(\s*__APPLE__\s*\))[^\n]*defined\s*\(\s*__APPLE__\s*\))")
    neg_apple_if_re = re.compile(r"^\s*#\s*(?:ifndef\s+__APPLE__|if\b[^\n]*!\s*defined\s*\(\s*__APPLE__\s*\))")
    elif_apple_re = re.compile(r"^\s*#\s*elif\b(?![^\n]*!\s*defined\s*\(\s*__APPLE__\s*\))[^\n]*defined\s*\(\s*__APPLE__\s*\)")
    elif_re = re.compile(r"^\s*#\s*elif\b")
    any_if_re = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef)\b")
    endif_re = re.compile(r"^\s*#\s*endif\b")
    else_re = re.compile(r"^\s*#\s*else\b")

    violations: list[str] = []
    for c_path in c_files:
        paths_to_check = [c_path]
        h_path = c_path.with_suffix(".h")
        if h_path.is_file():
            paths_to_check.append(h_path)
        for path in paths_to_check:
            rel = path.relative_to(repo_root)
            code = strip_c_comments_preserve_lines(path.read_text(encoding="utf-8", errors="replace"))
            # 3-state preprocessor stack: "apple", "neg_apple", or "other"
            # prevents unrelated `#ifdef FOO ... #else` from flipping into Apple-guarded state.
            if_stack: list[str] = []
            for lineno, line in enumerate(code.splitlines(), 1):
                if apple_if_re.search(line):
                    if_stack.append("apple")
                elif neg_apple_if_re.search(line):
                    if_stack.append("neg_apple")
                elif any_if_re.search(line):
                    if_stack.append("other")
                elif elif_apple_re.search(line) and if_stack:
                    if_stack[-1] = "apple"
                elif elif_re.search(line) and if_stack:
                    if_stack[-1] = "other"
                elif else_re.search(line) and if_stack:
                    if if_stack[-1] == "apple":
                        if_stack[-1] = "neg_apple"
                    elif if_stack[-1] == "neg_apple":
                        if_stack[-1] = "apple"
                elif endif_re.search(line) and if_stack:
                    if_stack.pop()

                if apple_hdr_re.search(line):
                    violations.append(f"{rel}:{lineno}: forbidden Apple/ObjC include: {line.strip()[:120]}")
                elif accel_hdr_re.search(line) and "apple" not in if_stack:
                    violations.append(f"{rel}:{lineno}: Accelerate include outside #ifdef __APPLE__ guard")
                elif objc_kw_re.search(line):
                    violations.append(f"{rel}:{lineno}: forbidden Objective-C directive: {line.strip()[:120]}")

    if violations:
        return (
            False,
            f"Gate 8 [Pure-C99 Boundary]: {len(violations)} header/syntax violation(s) across {len(c_files)} .c files",
            violations,
        )

    if skip_compile:
        return (
            True,
            f"Gate 8 [Pure-C99 Boundary]: {len(c_files)} src/**/*.c header/syntax clean (compile skipped)",
            [],
        )

    clang_bin = shutil.which("clang")
    gcc_bin = shutil.which("gcc")
    if not clang_bin or not gcc_bin:
        return (
            False,
            "Gate 8 [Pure-C99 Boundary]: both clang and gcc are required on PATH",
            [f"clang={clang_bin}, gcc={gcc_bin}"],
        )

    effective_kit = kit_dir if kit_dir else repo_root
    tmp_dir = Path(tempfile.mkdtemp(prefix="k93-c99-gate-"))
    try:
        inc_flags = [
            "-I", str(repo_root / "include"),
            "-I", str(repo_root / "src"),
            "-I", str(effective_kit / "include"),
            "-I", str(effective_kit / "src"),
            "-I", str(effective_kit / "third_party"),
            "-I", str(effective_kit / "third_party/miniz"),
            "-I", str(effective_kit / "third_party/yyjson"),
            "-I", str(effective_kit / "third_party/md4c"),
            "-I", str(effective_kit / "third_party/libvterm/include"),
        ]
        # Provide sqlite3.h if host lacks /usr/include/sqlite3.h
        if not Path("/usr/include/sqlite3.h").is_file():
            if (repo_root / "tests/include/sqlite3.h").is_file():
                inc_flags.extend(["-I", str(repo_root / "tests/include")])
            else:
                shim_dir = tmp_dir / "shim_inc"
                shim_dir.mkdir(parents=True, exist_ok=True)
                (shim_dir / "sqlite3.h").write_text(SQLITE3_SHIM_H, encoding="utf-8")
                inc_flags.extend(["-I", str(shim_dir)])

        # Also verify umbrella header compiles cleanly in pure C99 mode when present
        umbrella_c: Path | None = None
        if is_kit_repo and (repo_root / "include/K93ApplianceKit.h").is_file():
            umbrella_c = tmp_dir / "k93_umbrella_c99_check.c"
            umbrella_c.write_text('#include "K93ApplianceKit.h"\nint k93_umbrella_c99_ok(void) { return K93_APPLIANCE_KIT_VERSION_MAJOR; }\n', encoding="utf-8")

        for comp_name, comp_bin in (("clang", clang_bin), ("gcc", gcc_bin)):
            targets = list(c_files) + ([umbrella_c] if umbrella_c else [])
            for c_path in targets:
                out_obj = tmp_dir / f"{comp_name}_{c_path.parent.name}_{c_path.stem}.o"
                cmd = _flock_prefix() + [
                    comp_bin,
                    "-std=c99",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-O2",
                    "-DHAVE_MBEDTLS=0",
                ] + inc_flags + ["-c", str(c_path), "-o", str(out_obj)]
                res = subprocess.run(cmd, text=True, capture_output=True, timeout=60)
                if res.returncode != 0:
                    err_lines = (res.stderr or res.stdout).strip().splitlines()[:8]
                    label = "include/K93ApplianceKit.h" if c_path == umbrella_c else str(c_path.relative_to(repo_root))
                    violations.append(
                        f"{label} failed host {comp_name} -std=c99 -Wall -Wextra -Werror:\n    "
                        + "\n    ".join(err_lines)
                    )
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)

    return (
        len(violations) == 0,
        f"Gate 8 [Pure-C99 Boundary]: {len(c_files)} src/**/*.c compiled with clang+gcc -std=c99 -Wall -Wextra -Werror, {len(violations)} failure(s)",
        violations,
    )


# ==============================================================================
# Gate 9: 32-bit armv7 Mach-O Binary Verification (otool / nm / strings / lipo)
# ==============================================================================
def gate_9_binary_macho(binary_path: Path | None, require_binary: bool) -> tuple[bool, str, list[str]]:
    if binary_path is None or not binary_path.is_file():
        if require_binary:
            return (
                False,
                f"Gate 9 [32-bit armv7 Mach-O Binary]: required binary missing ({binary_path})",
                [f"Binary not found: {binary_path}"],
            )
        return (
            True,
            f"Gate 9 [32-bit armv7 Mach-O Binary]: skipped (binary not built yet: {binary_path})",
            [],
        )

    darwin_tools = Path(
        os.environ.get(
            "DARWIN_TOOLS",
            str(Path.home() / "k93a-private/tools/ios-sdks/darwin-tools/linux/iphone"),
        )
    )
    env = os.environ.copy()
    env["LD_LIBRARY_PATH"] = f"{darwin_tools / 'lib'}:{env.get('LD_LIBRARY_PATH', '')}".rstrip(":")

    otool_bin = darwin_tools / "bin/otool"
    nm_bin = darwin_tools / "bin/nm"
    strings_bin = darwin_tools / "bin/strings"
    lipo_bin = darwin_tools / "bin/lipo"

    violations: list[str] = []
    for tool in (otool_bin, nm_bin, strings_bin, lipo_bin):
        if not tool.is_file():
            return False, f"Gate 9 [32-bit armv7 Mach-O Binary]: missing Darwin tool {tool}", [f"Missing {tool}"]

    # 1. Architecture check (32-bit armv7)
    res = subprocess.run([str(lipo_bin), "-info", str(binary_path)], text=True, capture_output=True, env=env)
    if res.returncode != 0 or "armv7" not in res.stdout:
        violations.append(f"Binary is not armv7: {(res.stdout + res.stderr).strip()}")

    res_hv = subprocess.run([str(otool_bin), "-hv", str(binary_path)], text=True, capture_output=True, env=env)
    if res_hv.returncode != 0 or "MH_MAGIC" not in res_hv.stdout or "MH_MAGIC_64" in res_hv.stdout:
        violations.append("Binary header is not 32-bit Mach-O (MH_MAGIC)")

    # 2. Deployment target check (LC_VERSION_MIN_IPHONEOS version 8.0)
    res_l = subprocess.run([str(otool_bin), "-l", str(binary_path)], text=True, capture_output=True, env=env)
    if "LC_VERSION_MIN_IPHONEOS" not in res_l.stdout:
        violations.append("Missing LC_VERSION_MIN_IPHONEOS load command")
    else:
        m = re.search(r"LC_VERSION_MIN_IPHONEOS[\s\S]{0,200}?version\s+([0-9]+\.[0-9]+)", res_l.stdout)
        if not m or not m.group(1).startswith("8."):
            got = m.group(1) if m else "unknown"
            violations.append(f"Unexpected iOS min deployment version: {got} (expected 8.0)")

    # 3. Linked frameworks check (zero WebKit, zero libstdc++)
    res_L = subprocess.run([str(otool_bin), "-L", str(binary_path)], text=True, capture_output=True, env=env)
    if res_L.returncode != 0:
        violations.append(f"otool -L failed (rc={res_L.returncode}): {res_L.stderr.strip()[:120]}")
    for bad_fw in ("WebKit.framework", "libstdc++"):
        if bad_fw in res_L.stdout:
            violations.append(f"Forbidden dynamic library linked: {bad_fw}")

    # 4. nm symbol table check (UIKit/WebKit bans + iOS 9/10+ undefined runtime ABI traps)
    forbidden_syms = (
        "UIAlertController",
        "UIPickerView",
        "UIVisualEffectView",
        "UIBlurEffect",
        "UIWebView",
        "WKWebView",
        "kCGImageSourceSubsampleFactor",
        "UIStackView",
        "NSLayoutAnchor",
        "CMSampleBufferCreateReady",
    )
    res_nm = subprocess.run([str(nm_bin), str(binary_path)], text=True, capture_output=True, env=env)
    if res_nm.returncode != 0:
        violations.append(f"nm failed (rc={res_nm.returncode}): {res_nm.stderr.strip()[:120]}")
    nm_text = res_nm.stdout
    for sym in forbidden_syms:
        if sym in nm_text:
            violations.append(f"Forbidden symbol in Mach-O nm table: {sym}")

    res_nmu = subprocess.run([str(nm_bin), "-u", str(binary_path)], text=True, capture_output=True, env=env)
    if res_nmu.returncode != 0:
        violations.append(f"nm -u failed (rc={res_nmu.returncode}): {res_nmu.stderr.strip()[:120]}")
    else:
        undef_syms = {line.strip() for line in res_nmu.stdout.splitlines() if line.strip()}
        for abi_sym in (
            "_getentropy",
            "_clock_gettime",
            "_os_unfair_lock_lock",
            "_os_unfair_lock_unlock",
            "_timespec_get",
        ):
            if abi_sym in undef_syms:
                violations.append(f"Forbidden iOS 10+ undefined runtime symbol in Mach-O (nm -u): {abi_sym}")

    # 5. strings binary scan
    res_str = subprocess.run([str(strings_bin), "-", str(binary_path)], text=True, capture_output=True, env=env)
    if res_str.returncode != 0:
        res_str = subprocess.run([str(strings_bin), str(binary_path)], text=True, capture_output=True, env=env)
    if res_str.returncode != 0:
        violations.append(f"strings failed (rc={res_str.returncode}): {res_str.stderr.strip()[:120]}")
    str_lines = set(res_str.stdout.splitlines())
    for sym in (
        "UIAlertController",
        "UIPickerView",
        "UIVisualEffectView",
        "UIWebView",
        "WKWebView",
        "kCGImageSourceSubsampleFactor",
        "discoverabilityTitle",
        "loadViewIfNeeded",
    ):
        matches = [s for s in str_lines if sym in s]
        if matches:
            violations.append(f"Forbidden string in Mach-O binary ({sym}): {matches[0][:80]!r}")

    return (
        len(violations) == 0,
        f"Gate 9 [32-bit armv7 Mach-O Binary]: verified {binary_path.name} (armv7, iOS 8.0, {len(violations)} violation(s))",
        violations,
    )


# ==============================================================================
# Gate 10: third_party/ LICENSE & MANIFEST.md SHA-256 Integrity
# ==============================================================================
def gate_10_third_party_manifest(repo_root: Path, kit_dir: Path | None) -> tuple[bool, str, list[str]]:
    tp_dir = repo_root / "third_party"
    if not tp_dir.is_dir():
        if kit_dir and (kit_dir / "third_party").is_dir():
            tp_dir = kit_dir / "third_party"
        else:
            return (
                True,
                "Gate 10 [third_party LICENSE/MANIFEST]: no local third_party/ in downstream app (OK)",
                [],
            )

    violations: list[str] = []
    manifest = tp_dir / "MANIFEST.md"
    if not manifest.is_file():
        return False, "Gate 10 [third_party LICENSE/MANIFEST]: third_party/MANIFEST.md missing", [f"Missing {manifest}"]

    subdirs = sorted(p for p in tp_dir.iterdir() if p.is_dir() and not p.name.startswith("."))
    if not subdirs:
        violations.append("third_party/ contains no vendored library directories")
    for sub in subdirs:
        lic = sub / "LICENSE"
        if not lic.is_file() or lic.stat().st_size < 100:
            violations.append(f"third_party/{sub.name}/LICENSE missing or empty")

    # Verify every per-file SHA-256 entry in MANIFEST.md
    manifest_text = manifest.read_text(encoding="utf-8")
    hash_entries = re.findall(r"^([0-9a-f]{64})\s+\.?/?(\S+)$", manifest_text, flags=re.MULTILINE)
    if len(hash_entries) < 4:
        violations.append(f"third_party/MANIFEST.md has too few verified SHA-256 entries ({len(hash_entries)})")
    else:
        manifested_rel = {rel_file for _, rel_file in hash_entries}
        for expected_hex, rel_file in hash_entries:
            fpath = tp_dir / rel_file
            if not fpath.is_file():
                violations.append(f"MANIFEST.md entry missing on disk: third_party/{rel_file}")
                continue
            actual_hex = hashlib.sha256(fpath.read_bytes()).hexdigest()
            if actual_hex != expected_hex:
                violations.append(
                    f"SHA-256 mismatch for third_party/{rel_file}: expected {expected_hex[:16]}..., got {actual_hex[:16]}..."
                )
        for p in sorted(tp_dir.rglob("*")):
            if p.is_file() and p.suffix.lower() in (".c", ".h"):
                rel_p = p.relative_to(tp_dir).as_posix()
                if rel_p not in manifested_rel:
                    violations.append(f"Unmanifested third_party source file: third_party/{rel_p}")

    return (
        len(violations) == 0,
        f"Gate 10 [third_party LICENSE/MANIFEST]: verified {len(subdirs)} libs & {len(hash_entries)} SHA-256 hashes, {len(violations)} violation(s)",
        violations,
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="K93ApplianceKit 10-gate static/ABI/binary/privacy verifier")
    parser.add_argument("--repo", default=".", help="Repository root to scan (default: .)")
    parser.add_argument("--kit-dir", default=None, help="Path to K93ApplianceKit root (for downstream apps)")
    parser.add_argument("--binary", default=None, help="Optional armv7 Mach-O binary to verify with otool/nm/strings")
    parser.add_argument("--require-binary", action="store_true", help="Fail Gate 9 if --binary does not exist")
    parser.add_argument("--skip-c99-compile", action="store_true", help="Skip clang/gcc compile in Gate 8 (syntax only)")
    args = parser.parse_args()

    repo_root = Path(args.repo).resolve()
    kit_dir = Path(args.kit_dir).resolve() if args.kit_dir else None
    binary_path = Path(args.binary).resolve() if args.binary else None

    print(f"=== K93ApplianceKit 10-Gate Verification ({repo_root}) ===")

    gates = [
        gate_1_zero_alert_controller(repo_root),
        gate_2_zero_blur_webview(repo_root),
        gate_3_image_ios8_safety(repo_root),
        gate_4_zero_fbo_shadows(repo_root),
        gate_5_zero_cpp17_abi(repo_root),
        gate_6_anti_slop_unicode(repo_root),
        gate_7_privacy(repo_root),
        gate_8_pure_c99_boundary(repo_root, kit_dir, skip_compile=args.skip_c99_compile),
        gate_9_binary_macho(binary_path, args.require_binary),
        gate_10_third_party_manifest(repo_root, kit_dir),
    ]

    passed = 0
    failed = 0
    for ok, summary, violations in gates:
        if ok:
            passed += 1
            print(f"[PASS] {summary}")
        else:
            failed += 1
            print(f"[FAIL] {summary}", file=sys.stderr)
            for v in violations[:25]:
                print(f"       - {v}", file=sys.stderr)
            if len(violations) > 25:
                print(f"       ... and {len(violations) - 25} more violation(s)", file=sys.stderr)

    print(f"=== Gate Summary: {passed}/10 passed, {failed} failed ===")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
