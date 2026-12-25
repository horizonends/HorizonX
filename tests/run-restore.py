#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise save restoration and restart recovery with disposable files on Linux."""

import logging
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TITLE = "0000000a"
A = f"UDATA/{TITLE}/save.dat"
B = f"UDATA/{TITLE}/slot/a b/progress"
C = f"TDATA/{TITLE}/save.dat"
DONE = b"RESTORE_DONE\n"
ORIGINAL = {A: b"OriginalSave", C: b"Settings"}
REPLACEMENTS = {A: b"NEW123456789", B: b"slot", C: b"new settings"}


def local(name):
    root, path = name.split("/", 1)
    return Path("test_" + root.lower(), path)


def reply(files):
    return (f"RESTORE_BEGIN {len(files)}\n".encode() +
            b"".join(f"RFILE {path}\t{len(data)}\n".encode() + data
                     for path, data in files.items()) + DONE)


def check_files(expected):
    actual = {p: p.read_bytes() for root in ("test_udata", "test_tdata")
              for p in Path(root).rglob("*") if p.is_file()}
    assert actual == {local(name): data for name, data in expected.items()}, actual
    assert not Path("sodiumx_restore").exists()


def compile_driver(binary):
    hooks = ("recv", "poll", "write", "fsync", "close", "renameat2")
    subprocess.run([*shlex.split(os.getenv("CC", "cc")), "-std=c11", "-O2",
                    "-Wall", "-Wextra", "-Werror", *shlex.split(os.getenv("CFLAGS", "")),
                    "-I", ROOT / "src", ROOT / "tests/restore.c", ROOT / "src/dash_restore.c",
                    *(f"-Wl,--wrap={name}" for name in hooks), "-o", binary], check=True)


def restore(data, result=0, fault="", title=TITLE):
    run = subprocess.run([driver, title], input=data, stdout=subprocess.PIPE, timeout=10,
                         env={**os.environ, "RESTORE_FAULT": fault})
    assert run.returncode == result, (fault, data[:100], run.returncode, run.stdout)
    return run.stdout.rstrip()


def recover(result=0, fault=""):
    restore(b"", result, fault, "recover")


def reset():
    for name in REPLACEMENTS:
        local(name).parent.mkdir(exist_ok=True, parents=True)
        if name in ORIGINAL:
            local(name).write_bytes(ORIGINAL[name])
        else:
            local(name).unlink(missing_ok=True)


def transfers():
    one = reply({A: REPLACEMENTS[A]})
    assert restore(one.split(b"456789")[0], 1) == A.encode()
    check_files(ORIGINAL)
    data = reply(REPLACEMENTS)
    for end in range(len(data)):
        restore(data[:end], 1)
        check_files(ORIGINAL)
    assert not local(B).parent.exists()
    restore(data)
    check_files(REPLACEMENTS)
    reset()
    local(B).parent.rmdir()
    local(B).parent.write_bytes(b"not a directory")
    assert restore(data, 1) == B.encode()
    assert local(B).parent.read_bytes() == b"not a directory"
    local(B).parent.unlink()
    check_files(ORIGINAL)
    restore(data)
    check_files(REPLACEMENTS)
    print(f"Passed all {len(data)} stream cuts, missing folders, blocked parent and retry")


def malformed():
    reset()
    data = reply({A: b"abc"})
    for changed in (data.replace(b"BEGIN 1", b"BEGIN 2"), data.replace(b"RFILE", b"FILE"),
                    data.replace(DONE, b"RESTORE_DONE bad\n"), data.replace(DONE, b"ERR\n"),
                    data.replace(DONE, b"RESTORE_DONE\0bad\n"), reply({A: b"x", A.upper(): b"y"}),
                    b"RESTORE_BEGIN 0\n" + DONE, b"RESTORE_BEGIN 4097\n", b"x" * 550 + b"\n"):
        restore(changed, 1)
        check_files(ORIGINAL)
    for number in (b"-3", b"3x", b"3 ", b"", b"4294967296", b"+3"):
        restore(data.replace(b"\t3", b"\t" + number), 1)
        check_files(ORIGINAL)
    for name in (f"UDATA/{TITLE}/../other", f"UDATA/{TITLE}/a\\..\\other", f"UDATA/{TITLE}//x",
                 f"TDATA/{TITLE}/./test", f"TDATA/{TITLE}/x:", "UDATA/0000000b/save.dat",
                 f"UDATA/{TITLE}/" + "x" * 250, "unknown"):
        restore(reply({A: b"abc", name: b"bad"}), 1)
        check_files(ORIGINAL)
    local(B).parent.rmdir()
    local(B).parent.symlink_to(local(A).parent.resolve(), target_is_directory=True)
    restore(reply(REPLACEMENTS), 1)
    local(B).parent.unlink()
    check_files(ORIGINAL)
    print("Passed invalid counts, lengths, records, paths, duplicates and completion markers")


def failures():
    reset()
    data = reply(REPLACEMENTS)
    restore(data, 1, "stop-wait-58")
    check_files(ORIGINAL)
    for op, count in (("timeout", 1), ("write", 6), ("short", 6), ("flush", 5),
                      ("close", 4), ("move", 7)):
        for i in range(1, count + 1):
            restore(data, 1, f"{op}-{i}")
            check_files(ORIGINAL)
    print("Passed stalled receive, write, short write, flush, close and rename failures")


def restarts():
    data = reply(REPLACEMENTS)
    for op, count in (("write", 6), ("move", 7)):
        for i in range(1, count + 1):
            restore(data, 77, f"stop-{op}-{i}")
            recover()
            recover()
            committed = op == "move" and i == count
            check_files(REPLACEMENTS if committed else ORIGINAL)
    for step in range(1, 7):
        reset()
        restore(data, 77, "stop-move-6")
        recover(77, f"stop-move-{step}")
        recover()
        check_files(ORIGINAL)
    restore(data, 77, "stop-move-6")
    recover(2, "move-1")
    assert Path("sodiumx_restore/2.old").read_bytes() == ORIGINAL[C]
    recover()
    check_files(ORIGINAL)
    print("Passed restart during staging, installation, rollback and cleanup, and failed recovery")


def interrupted_recovery():
    folder = Path("sodiumx_restore")
    folder.mkdir()
    (folder / "plan").touch()
    recover()
    check_files(ORIGINAL)
    restore(reply(REPLACEMENTS), 77, "stop-move-6")
    other = local(A).with_name("keep.dat")
    other.write_bytes(b"Unlisted")
    journal = folder / "undo"
    correct = journal.read_bytes()
    for damaged in (correct[:-1], correct.replace(b"save.dat", b"keep.dat", 1)):
        journal.write_bytes(damaged)
        recover(2)
        assert other.read_bytes() == b"Unlisted"
        assert (folder / "0.old").read_bytes() == ORIGINAL[A]
    journal.write_bytes(correct)
    other.unlink()
    local(A).write_bytes(b"GAME UPDATE!")
    recover(2)
    assert local(A).read_bytes() == b"GAME UPDATE!"
    assert (folder / "0.old").read_bytes() == ORIGINAL[A]
    local(A).write_bytes(REPLACEMENTS[A])
    recover()
    check_files(ORIGINAL)
    print("Passed damaged journals and a save changed before recovery")


def server():
    class Stream:
        data = bytearray()

        def sendall(self, payload):
            self.data.extend(payload)

    logging.disable(logging.INFO)
    session = runpy.run_path(str(ROOT / "tools/backup_server.py"))["BackupSession"]
    stream = Stream()
    files = {A: bytes(range(256)) * 49, B: b"", C: b"data\nRESTORE_DONE\n\0"}
    for name, content in files.items():
        path = Path("backups/snapshot", name)
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_bytes(content)
    session(stream, None, Path("backups"))._handle_restore(f"RESTORE snapshot {TITLE.upper()}")
    restore(stream.data, title=TITLE.upper())
    check_files(files)
    restore(reply(files).replace(b"/", b"\\", 2))
    check_files(files)
    print("Passed the companion server response, both roots, binary and empty saves")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Run Python with assertions enabled.")
    with tempfile.TemporaryDirectory() as tmp:
        os.chdir(tmp)
        driver = Path(tmp) / "restore-test"
        compile_driver(driver)
        restore(reply(ORIGINAL))
        check_files(ORIGINAL)
        transfers()
        malformed()
        failures()
        restarts()
        interrupted_recovery()
        server()
