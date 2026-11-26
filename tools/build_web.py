"""PlatformIO pre-script: build the Vite UI and embed it as include/svelteesp32.h.

Runs before every firmware build, but only rebuilds the frontend when something under web/
changed. svelteesp32 turns dist/ into a C++ header of gzip-compressed flash arrays.
"""

import shutil
import subprocess
import sys
from pathlib import Path

Import("env")  # noqa: F821 - injected by PlatformIO

PROJECT = Path(env.subst("$PROJECT_DIR"))  # noqa: F821
WEB = PROJECT / "web"
DIST = WEB / "dist"
HEADER = PROJECT / "include" / "svelteesp32.h"

WATCHED = [
    WEB / "index.html",
    WEB / "package.json",
    WEB / "pnpm-lock.yaml",
    WEB / "pnpm-workspace.yaml",
    WEB / "vite.config.ts",
    WEB / "src",
]

SKIP_TARGETS = ("clean", "monitor", "uploadfs", "erase")


def log(message: str) -> None:
    print(f"[web] {message}")


def newest_source_mtime() -> float:
    newest = 0.0
    for entry in WATCHED:
        if not entry.exists():
            continue
        paths = [entry] if entry.is_file() else entry.rglob("*")
        for path in paths:
            if path.is_file():
                newest = max(newest, path.stat().st_mtime)
    return newest


def run(args: list[str], cwd: Path) -> None:
    log(" ".join(args))
    result = subprocess.run(args, cwd=cwd)
    if result.returncode != 0:
        sys.exit(f"[web] failed: {' '.join(args)} (exit {result.returncode})")


def main() -> None:
    if any(target in arg for arg in sys.argv[1:] for target in SKIP_TARGETS):
        return

    if HEADER.exists() and HEADER.stat().st_mtime >= newest_source_mtime():
        return

    if not WEB.exists():
        log("web/ missing - keeping existing header")
        return

    pnpm = shutil.which("pnpm")
    if pnpm is None:
        if HEADER.exists():
            log("pnpm not installed - keeping existing header")
            return
        sys.exit("[web] pnpm is required to build include/svelteesp32.h (see README)")

    if not (WEB / "node_modules").exists():
        run([pnpm, "install", "--prefer-offline"], WEB)

    run([pnpm, "build"], WEB)
    if not DIST.exists():
        sys.exit("[web] vite produced no dist/")

    run(
        [
            pnpm,
            "exec",
            "svelteesp32",
            "-e", "psychic",
            "-s", str(DIST),
            "-o", str(HEADER),
            "--etag=always",
            "--gzip=always",
            "--cachetimehtml=0",
            "--cachetimeassets=31536000",
            "--exclude=*.map",
        ],
        WEB,
    )
    log(f"embedded {HEADER.relative_to(PROJECT)}")


main()
