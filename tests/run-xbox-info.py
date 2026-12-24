#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the Xbox system-info helpers on a host with a C compiler."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
# Each process starts with empty hardware identification caches.
BOARDS = [
    ("P01", "8a", "v1.0", "Conexant CX25871"),
    ("P05", "8a", "v1.1", "Conexant CX25871"),
    ("P11", "8a", "v1.2/v1.3", "Conexant CX25871"),
    ("P11", "d4", "v1.4", "Focus FS454"),
    ("P2L", "e0", "v1.6", "Microsoft Xcalibur"),
    ("P11", "e0", "Unknown", "Microsoft Xcalibur"),
    ("P11", "00", "Unknown", "Unknown"),
    ("???", "00", "Unknown", "Unknown"),
    ("D01", "8a", "DEVKIT or DEBUGKIT", "Conexant CX25871"),
    ("B11", "8a", "DEBUGKIT Green", "Conexant CX25871"),
]


def main():
    with tempfile.TemporaryDirectory(prefix="horizonx-info-") as tmp:
        # Supply only the SDK names used by xbox_info.h, with host mocks in the test.
        for header in ("windows.h", "xboxkrnl/xboxkrnl.h", "hal/xbox.h", "lvgl.h", "sodiumx.h"):
            path = Path(tmp, header)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        exe = Path(tmp, "xbox_info")
        command = [os.environ.get("CC", "cc"), "-std=c11", "-I", tmp,
                   *shlex.split(os.environ.get("CFLAGS", "")), "-UNDEBUG",
                   str(ROOT / "tests/xbox_info.c"), "-o", str(exe)]
        subprocess.run(command, check=True)
        subprocess.run([exe], check=True, cwd=tmp)
        for case in BOARDS:
            subprocess.run([exe, *case], check=True, cwd=tmp)
        print(f"Passed {len(BOARDS)} board and encoder cases, including failed reads and retries")


if __name__ == "__main__":
    main()
