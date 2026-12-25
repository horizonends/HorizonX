#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise HorizonX FTP against a loopback client with disposable files."""
from contextlib import contextmanager
from ftplib import FTP, error_perm, error_temp
import io
import os
from pathlib import Path
import shlex
import socket
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HOST = "127.0.0.1"
TIMEOUT = 5
PAYLOAD = bytes(range(251)) * 1207


@contextmanager
def server(exe, root, **options):
    # Preconnect a private control stream so the C process only serves us.
    with socket.create_server((HOST, 0)) as listener:
        client = socket.create_connection(listener.getsockname(), TIMEOUT)
        peer, _ = listener.accept()
    with client, peer, FTP(timeout=TIMEOUT) as ftp:
        worker = subprocess.Popen([exe], stdin=peer, stdout=peer, cwd=root,
                                  env={**os.environ, **options})
        peer.close()
        try:
            ftp.sock = client
            ftp.af = client.family
            ftp.file = client.makefile("r", encoding="utf-8")
            ftp.welcome = ftp.getresp()
            ftp.login("fixture", "fixture")
            yield ftp
            ftp.quit()
            assert worker.wait(timeout=TIMEOUT) == 0
        finally:
            ftp.close()
            if worker.poll() is None:
                worker.kill()
                worker.wait()


def download(ftp, name="source.bin", offset=None):
    output = bytearray()
    def collect(block):
        output.extend(block)
        assert len(output) <= len(PAYLOAD), "server sent more than the expected range"
    reply = ftp.retrbinary("RETR " + name, collect, rest=offset)
    assert reply.startswith("226"), reply
    return bytes(output)


def expect_error(code, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except (error_perm, error_temp) as err:
        assert str(err).startswith(code), err
    else:
        raise AssertionError(f"Expected {code} from {function.__name__}")


def check_downloads(exe, root):
    (root / "source.bin").write_bytes(PAYLOAD)
    (root / "empty.bin").touch()
    with server(exe, root) as ftp:
        assert download(ftp) == PAYLOAD
        assert download(ftp, "empty.bin") == b""
        for offset in (0, 1, 4095, 4096, 12345, 131071, 131072, 131073,
                       len(PAYLOAD) - 1, len(PAYLOAD)):
            assert download(ftp, offset=offset) == PAYLOAD[offset:], offset
        assert download(ftp, offset="000010") == PAYLOAD[10:]
        assert download(ftp) == PAYLOAD
        # Only the last few KiB occupy disk space, even at the FATX limit.
        tail = PAYLOAD[-17219:]
        for size in (2**31 + 10000, 2**32 - 1):
            with (root / "large.bin").open("wb") as sparse:
                sparse.seek(size - len(tail))
                sparse.write(tail)
            for count in (len(tail), 7001, 1, 0):
                assert download(ftp, "large.bin", size - count) == tail[len(tail)-count:]
    print("Passed full, empty, resumed and sparse downloads through 4,294,967,295 bytes")


def check_retries(exe, root):
    with server(exe, root) as ftp:
        for offset in (len(PAYLOAD) + 1, 2**32, 2**64, "9" * 80):
            expect_error("554", download, ftp, offset=offset)
            assert download(ftp) == PAYLOAD
        for marker in ("", "-1", "+1", "0x20", "10x", "10 20"):
            assert ftp.sendcmd("REST 8192").startswith("350")
            expect_error("501", download, ftp, offset=marker)
            assert download(ftp) == PAYLOAD
        expect_error("550", download, ftp, "missing.bin", 8192)
        assert download(ftp) == PAYLOAD
        assert ftp.sendcmd("REST 8192").startswith("350")
        expect_error("425", ftp.sendcmd, "RETR source.bin")
        assert download(ftp) == PAYLOAD
        assert ftp.sendcmd("REST 50").startswith("350")
        assert download(ftp, offset=0) == PAYLOAD
        expect_error("500", download, ftp, "x" * 254)
        assert download(ftp, "/source.bin") == PAYLOAD
    for option in ("FAIL_SEEK", "SHORT_FILE"):
        with server(exe, root, **{option: "1"}) as ftp:
            received = bytearray()
            expect_error("451", ftp.retrbinary, "RETR source.bin", received.extend, rest=4096)
            assert not received
            assert ftp.voidcmd("NOOP").startswith("200")
    print("Passed invalid offsets, failed transfers, seek failures, short reads and retries")


def check_uploads(exe, root):
    target = root / "existing.bin"
    original = b"already stored"
    target.write_bytes(original)
    with server(exe, root) as ftp:
        for offset in (len(original), 2**32):
            expect_error("504", ftp.storbinary, "STOR existing.bin", io.BytesIO(b"tail"), rest=offset)
            assert target.read_bytes() == original
            assert download(ftp, target.name) == original
        expect_error("425", ftp.sendcmd, "STOR existing.bin")
        assert target.read_bytes() == original
        for offset, data in ((None, PAYLOAD[:20013]), (0, b"replacement"), (None, b"")):
            assert ftp.storbinary("STOR existing.bin", io.BytesIO(data), rest=offset).startswith("226")
            assert target.read_bytes() == download(ftp, target.name) == data
    print("Passed overwrite protection and full upload/download round trips")


def main():
    with tempfile.TemporaryDirectory(prefix="horizonx-ftp-") as tmp:
        root = Path(tmp)
        # SDK definitions live in the C fixture, so only include names are needed.
        for header in ("fileapi.h", "windef.h", "winbase.h", "timezoneapi.h", "handleapi.h",
                       "nxdk/mount.h", "lwip/api.h", "lwip/opt.h", "processthreadsapi.h",
                       "synchapi.h"):
            path = root / header
            path.parent.mkdir(exist_ok=True)
            path.touch()
        exe = root / "ftp_test"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-I", tmp,
                        "-I", str(ROOT / "src/libs/ftpd"), *shlex.split(os.getenv("CFLAGS", "")),
                        "-UNDEBUG", str(ROOT / "tests/ftp_resume.c"), "-o", str(exe)], check=True)
        check_downloads(exe, root)
        check_retries(exe, root)
        check_uploads(exe, root)


if __name__ == "__main__":
    main()
