#!/usr/bin/env python3
"""harvest_mac13_f44_cache.py — Pull & verify live compiled Metal shaders from mac13-f44 via sweetd.

Connects to a running macOS 13.4 (`mac13-f44`) phone over USB-ECM (`10.11.0.2:5143`) using
`eyes.sweet()`, lists:
  1. `/private/var/db/hakios-metal-cache`
  2. `/private/var/tmp/hakios-metal-cache`
pulls every `.stage` and `.kernel` file via `sweet(["cat", ...])`, verifies:
  - non-empty size matching `ls` and `sha256` output,
  - end-to-end SHA-256 integrity (`sweet(["sha256", ...])` vs local `hashlib.sha256`),
  - valid `HMCS` (`.stage`) / `HMCK` (`.kernel`) magic header,
and atomically writes them into a clean local directory ready to pass to:
  `pack_mac13_f44.py --shader-cache-dir <OUT_DIR>`.

Zero secrets are embedded: `eyes.py` reads the token from `SWEETD_TOKEN` (or `--token-file`).
"""

import argparse
import hashlib
import importlib.util
import json
import os
import re
import stat
import sys
import zlib

DEFAULT_REMOTE_DIRS = (
    "/private/var/db/hakios-metal-cache",
    "/private/var/tmp/hakios-metal-cache",
)

SHADER_STAGE_MAGIC = b"HMCS"
SHADER_KERNEL_MAGIC = b"HMCK"
SHADER_EXTENSIONS = (".stage", ".kernel")

# sweetd.c bi_ls format: "%06o %5u %5u %10lld %s" (optional " -> target")
_LS_LINE_RE = re.compile(r"^([0-7]{5,7})\s+(\d+)\s+(\d+)\s+(\d+)\s+(.+)$")
# sweetd.c bi_sha256 format: "<64hex>  <bytes> <path>"
_SHA256_LINE_RE = re.compile(r"^([0-9a-fA-F]{64})\s+(\d+)\s+(.+)$")

DEFAULT_EYES_SEARCH_PATHS = (
    os.environ.get("EYES_PY", ""),
    os.path.expanduser("~/vayu-claude/eyes/eyes.py"),
    "/home/vlad/brawl2/rb-k33/notes/b-eyes/eyes/eyes.py",
    "/home/vlad/brawl2/rb-k33/notes/b-i27b/eyes/eyes.py",
)


class HarvestError(RuntimeError):
    """Raised when harvesting or verifying shader cache entries fails."""


def load_eyes_module(eyes_py_path=None):
    """Locate and dynamically import `eyes.py` so we can call `eyes.sweet()`."""
    candidates = [eyes_py_path] if eyes_py_path else []
    candidates.extend(p for p in DEFAULT_EYES_SEARCH_PATHS if p)

    chosen = None
    for path in candidates:
        if path and os.path.isfile(path):
            chosen = path
            break
    if not chosen:
        raise HarvestError(
            "could not locate eyes.py; pass --eyes-py PATH or set EYES_PY"
        )

    spec = importlib.util.spec_from_file_location("eyes", chosen)
    if spec is None or spec.loader is None:
        raise HarvestError(f"failed to load eyes module spec from {chosen}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    if not hasattr(mod, "sweet"):
        raise HarvestError(f"{chosen} does not expose sweet()")
    return mod


def is_safe_shader_filename(name):
    """Ensure filename is a plain `.stage` or `.kernel` basename with no traversal characters."""
    if not name or name in (".", ".."):
        return False
    if "/" in name or "\\" in name or "\x00" in name or ".." in name:
        return False
    if name.startswith(".") or name.endswith(".tmp") or name.endswith(".part"):
        return False
    return name.endswith(SHADER_EXTENSIONS)


def parse_sweetd_ls(ls_text):
    """Parse `sweetd` built-in `ls` output into a list of shader file dicts.

    Format from `sweetd.c:bi_ls`:
      `%06o %5u %5u %10lld %s` (with ` -> link` suffix for symlinks).

    Returns list of `{"name": str, "size": int, "mode": int}` for regular `.stage`/`.kernel` files.
    """
    entries = []
    for raw_line in ls_text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        m = _LS_LINE_RE.match(line)
        if not m:
            continue
        mode_str, _uid, _gid, size_str, name_part = m.groups()
        mode = int(mode_str, 8)
        if not stat.S_ISREG(mode):
            continue
        # Symlinks were already filtered by S_ISREG, but strip any accidental suffix defensively
        name = name_part.split(" -> ", 1)[0].strip()
        if not is_safe_shader_filename(name):
            continue
        entries.append({
            "name": name,
            "size": int(size_str),
            "mode": stat.S_IMODE(mode),
        })
    return entries


def parse_sweetd_sha256(sha_text):
    """Parse `sweetd` built-in `sha256` output: `<64hex>  <bytes> <path>` -> `(hex_lower, bytes_int)`."""
    for raw_line in sha_text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        m = _SHA256_LINE_RE.match(line)
        if m:
            digest, size_str, _path = m.groups()
            return digest.lower(), int(size_str)
    raise HarvestError(f"could not parse sweetd sha256 output: {sha_text.strip()!r}")


def validate_shader_bytes(name, data, *, check_magic=True, expected_size=None, expected_sha256=None):
    """Verify non-empty size, expected byte count, SHA-256, and HMCS/HMCK magic header."""
    if not data:
        raise HarvestError(f"{name}: empty shader file (0 bytes)")
    if expected_size is not None and len(data) != expected_size:
        raise HarvestError(f"{name}: size mismatch (got {len(data)} B, expected {expected_size} B)")
    if check_magic:
        if len(data) < 4:
            raise HarvestError(f"{name}: truncated header ({len(data)} B)")
        want_magic = SHADER_STAGE_MAGIC if name.endswith(".stage") else SHADER_KERNEL_MAGIC
        if data[:4] != want_magic:
            raise HarvestError(f"{name}: bad magic {data[:4]!r} (expected {want_magic!r})")
    digest = hashlib.sha256(data).hexdigest()
    if expected_sha256 is not None and digest != expected_sha256.lower():
        raise HarvestError(f"{name}: sha256 mismatch (local={digest} != remote={expected_sha256.lower()})")
    return digest


def _write_atomic_file(dst_path, data, mode=0o644):
    parent = os.path.dirname(os.path.abspath(dst_path))
    os.makedirs(parent, exist_ok=True)
    tmp_path = f"{dst_path}.part.{os.getpid()}"
    try:
        with open(tmp_path, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp_path, mode)
        os.replace(tmp_path, dst_path)
    except BaseException:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
        raise


def harvest_cache(
    out_dir,
    *,
    sweet_fn,
    remote_dirs=DEFAULT_REMOTE_DIRS,
    timeout=60,
    check_magic=True,
    verify_remote_sha256=True,
    expected_cache_build=None,
    manifest_path=None,
):
    """Discover, pull, verify, and save all `.stage` and `.kernel` files from `remote_dirs`.

    `sweet_fn(args, timeout=...) -> (bytes, int)` matches `eyes.sweet()`.
    """
    os.makedirs(out_dir, exist_ok=True)

    # 1. Enumerate remote directories, preferring earlier directories on duplicate basenames
    discovered = {}
    dir_stats = {}
    for rdir in remote_dirs:
        raw_out, status = sweet_fn(["ls", rdir], timeout)
        text = raw_out.decode("utf-8", errors="replace")
        if status != 0:
            dir_stats[rdir] = {"present": False, "count": 0, "note": text.strip()[:200]}
            continue
        entries = parse_sweetd_ls(text)
        dir_stats[rdir] = {"present": True, "count": len(entries)}
        for ent in entries:
            name = ent["name"]
            if name not in discovered:
                discovered[name] = {
                    "name": name,
                    "remote_dir": rdir,
                    "remote_path": f"{rdir.rstrip('/')}/{name}",
                    "ls_size": ent["size"],
                }

    # 2. Pull and verify each shader file
    saved = []
    skipped = []
    errors = []
    total_raw = 0
    total_zlib = 0

    for name in sorted(discovered):
        item = discovered[name]
        rpath = item["remote_path"]

        if expected_cache_build and expected_cache_build not in name:
            skipped.append({"name": name, "reason": f"cache_build mismatch (want {expected_cache_build})"})
            continue

        if item["ls_size"] <= 0:
            errors.append({"name": name, "remote_path": rpath, "error": f"remote ls reported empty size ({item['ls_size']} B)"})
            continue

        remote_sha = None
        remote_sha_size = None
        if verify_remote_sha256:
            sha_out, sha_rc = sweet_fn(["sha256", rpath], timeout)
            if sha_rc != 0:
                errors.append({
                    "name": name,
                    "remote_path": rpath,
                    "error": f"remote sha256 failed (rc={sha_rc}): {sha_out.decode(errors='replace').strip()}",
                })
                continue
            try:
                remote_sha, remote_sha_size = parse_sweetd_sha256(sha_out.decode("utf-8", errors="replace"))
            except HarvestError as exc:
                errors.append({"name": name, "remote_path": rpath, "error": str(exc)})
                continue

        blob, cat_rc = sweet_fn(["cat", rpath], timeout)
        if cat_rc != 0:
            errors.append({
                "name": name,
                "remote_path": rpath,
                "error": f"sweet cat failed (rc={cat_rc}): {blob[:200].decode(errors='replace').strip()}",
            })
            continue

        try:
            expected_sz = remote_sha_size if remote_sha_size is not None else item["ls_size"]
            digest = validate_shader_bytes(
                name,
                blob,
                check_magic=check_magic,
                expected_size=expected_sz,
                expected_sha256=remote_sha,
            )
            dst_path = os.path.join(out_dir, name)
            _write_atomic_file(dst_path, blob, mode=0o644)
        except HarvestError as exc:
            errors.append({"name": name, "remote_path": rpath, "error": str(exc)})
            continue

        zsize = len(zlib.compress(blob, 6))
        total_raw += len(blob)
        total_zlib += zsize
        saved.append({
            "name": name,
            "remote_path": rpath,
            "size": len(blob),
            "zlib_size": zsize,
            "sha256": digest,
            "kind": "stage" if name.endswith(".stage") else "kernel",
        })

    result = {
        "out_dir": os.path.abspath(out_dir),
        "remote_dirs": dir_stats,
        "discovered_count": len(discovered),
        "saved_count": len(saved),
        "stage_count": sum(1 for x in saved if x["kind"] == "stage"),
        "kernel_count": sum(1 for x in saved if x["kind"] == "kernel"),
        "skipped_count": len(skipped),
        "error_count": len(errors),
        "total_raw_bytes": total_raw,
        "total_zlib_bytes": total_zlib,
        "files": saved,
        "skipped": skipped,
        "errors": errors,
    }

    if manifest_path:
        _write_atomic_file(manifest_path, (json.dumps(result, indent=2) + "\n").encode("utf-8"), mode=0o644)

    return result


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description="Harvest & verify live mac13-f44 Metal shader cache via sweetd")
    ap.add_argument("-o", "--out-dir", required=True, help="Local directory to save verified .stage/.kernel files")
    ap.add_argument("--remote-dir", action="append", default=None, help="Remote cache dir (repeatable)")
    ap.add_argument("--eyes-py", default=None, help="Explicit path to eyes.py")
    ap.add_argument("--ip", default=None, help="Override phone IP (default from eyes.py: 10.11.0.2)")
    ap.add_argument("--port", type=int, default=None, help="Override sweetd port (default: 5143)")
    ap.add_argument("--token-file", default=None, help="Override sweetd token file path (never committed)")
    ap.add_argument("--timeout", type=int, default=60, help="Per-command sweetd timeout in seconds")
    ap.add_argument("--expected-cache-build", default=None, help="Filter/require 24-hex kCacheBuild key in filenames")
    ap.add_argument("--no-magic-check", action="store_true", help="Skip HMCS/HMCK magic header check")
    ap.add_argument("--no-remote-sha256", action="store_true", help="Skip remote sweetd sha256 cross-check")
    ap.add_argument("--manifest", default=None, help="Optional JSON manifest output path")
    ap.add_argument("--allow-empty", action="store_true", help="Exit 0 even if 0 shaders were harvested")
    return ap.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    eyes = load_eyes_module(args.eyes_py)
    if args.ip:
        eyes.IP = args.ip
    if args.port:
        eyes.SWEETD_PORT = args.port
    if args.token_file:
        eyes.TOKEN = args.token_file

    remote_dirs = tuple(args.remote_dir) if args.remote_dir else DEFAULT_REMOTE_DIRS
    result = harvest_cache(
        args.out_dir,
        sweet_fn=eyes.sweet,
        remote_dirs=remote_dirs,
        timeout=args.timeout,
        check_magic=not args.no_magic_check,
        verify_remote_sha256=not args.no_remote_sha256,
        expected_cache_build=args.expected_cache_build,
        manifest_path=args.manifest,
    )

    print(
        f"[HARVEST] saved={result['saved_count']} "
        f"(stage={result['stage_count']}, kernel={result['kernel_count']}), "
        f"raw={result['total_raw_bytes']} B, est_zlib={result['total_zlib_bytes']} B, "
        f"skipped={result['skipped_count']}, errors={result['error_count']}"
    )
    for err in result["errors"]:
        print(f"  [ERROR] {err['name']}: {err['error']}", file=sys.stderr)

    if result["error_count"] > 0:
        return 1
    if result["saved_count"] == 0 and not args.allow_empty:
        print("[HARVEST] 0 shader files harvested (use --allow-empty to permit)", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
