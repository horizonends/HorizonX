#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile focused regression checks using the desktop project's headers."""
from pathlib import Path
import os
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FLAGS = ["-std=gnu11", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
         "-DLV_CONF_INCLUDE_SIMPLE", "-DLV_LVGL_H_INCLUDE_SIMPLE", "-I.", "-Isrc",
         "-Isrc/fonts", "-Isrc/libs", "-Isrc/libs/lvgl", "-Isrc/libs/bearssl/inc", "-Isrc/libs/bearssl/src",
         "-DLVGL_USE_CUSTOM_KEYBOARD_MAP", "-DDASH_FONT_SPACE_GROTESK"]
if shutil.which("pkg-config"):
    sdl = subprocess.run(["pkg-config", "--cflags", "sdl2"], capture_output=True, text=True)
    if sdl.returncode == 0:
        FLAGS += shlex.split(sdl.stdout)
FLAGS += shlex.split(os.environ.get("CFLAGS", "")) + ["-UNDEBUG"]


def check(name, sources, wrap=(), libraries=()):
    with tempfile.TemporaryDirectory(prefix="hx-test-") as directory:
        binary = Path(directory) / name
        command = [os.environ.get("CC", "cc"), *FLAGS, f"tests/{name}.c", *sources,
                   *(f"-Wl,--wrap={symbol}" for symbol in wrap), *libraries, "-o", binary]
        subprocess.run(command, cwd=ROOT, check=True)
        subprocess.run([binary], cwd=directory, check=True, timeout=30)


if __name__ == "__main__":
    check("fileops", ["src/dash_fileops.c", "src/platform/linux/glue.c"],
          wrap=["CopyFileA", "MoveFileA", "FindNextFileA"])
    check("images", ["src/libs/sxml/sxml.c", "src/dash_launcher.c", "src/dash_fileops.c", "src/platform/linux/glue.c"],
          libraries=["-l:libSDL2-2.0.so.0"])
    check("network", ["src/dash_fileops.c", "src/platform/linux/glue.c"], wrap=["send", "recv"],
          libraries=["-l:libSDL2-2.0.so.0"])
    check("covers", ["src/libs/sqlite3/sqlite3.c"],
          libraries=["-l:libSDL2-2.0.so.0", "-ldl", "-lpthread", "-lm"])
    check("library", ["src/libs/sqlite3/sqlite3.c"], libraries=["-ldl", "-lpthread", "-lm"])
    check("update", ["src/dash_fileops.c", "src/platform/linux/glue.c", "src/libs/sqlite3/sqlite3.c",
                     "src/libs/bearssl/src/hash/sha2small.c", "src/libs/bearssl/src/codec/enc32be.c",
                     "src/libs/bearssl/src/codec/dec32be.c"],
          wrap=["MoveFileA", "dash_fs_running_path"],
          libraries=["-l:libSDL2-2.0.so.0", "-ldl", "-lpthread", "-lm"])
