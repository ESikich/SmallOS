#!/usr/bin/env python3
"""Check that changes made on a USB boot reach the stick and stay consistent.

Works on throwaway copies of the image. Needs e2fsck and debugfs (e2fsprogs).
"""

import argparse
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

KEYS = {" ": "spc", "/": "slash", "\n": "ret"}


class Guest:
    def __init__(self, args, workdir, image, readonly=False, blkdebug=""):
        name = os.path.join(workdir, f"guest-{time.time_ns()}")
        self.serial = name + ".serial"
        cmd = [args.qemu, "-m", args.memory, "-nic", "none", "-display", "none",
               "-serial", f"file:{self.serial}",
               "-monitor", f"unix:{name}.sock,server,nowait",
               "-device", "pci-ohci,id=ohci",
               "-drive", f"if=none,id=stick,format=raw,file={blkdebug}{image},"
                         f"readonly={'on' if readonly else 'off'}",
               "-device", "usb-storage,bus=ohci.0,drive=stick,bootindex=1"]
        self.qemu = subprocess.Popen(cmd)
        self.timeout = args.timeout
        deadline = time.time() + 10
        while True:
            try:
                self.monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.monitor.connect(name + ".sock")
                break
            except OSError:
                if time.time() > deadline or self.qemu.poll() is not None:
                    self.stop()
                    raise RuntimeError("QEMU did not start")
                time.sleep(0.05)

    def text(self):
        if not os.path.exists(self.serial):
            return ""
        with open(self.serial, encoding="utf-8", errors="replace") as log:
            return log.read()

    def wait(self, pattern, start=0, timeout=None):
        deadline = time.time() + (timeout or self.timeout)
        while time.time() < deadline:
            if re.search(pattern, self.text()[start:]):
                return
            time.sleep(0.03)
        raise RuntimeError(f"timed out waiting for {pattern!r}\n{self.text()[-1500:]}")

    def key(self, ch):
        self.monitor.sendall(f"sendkey {KEYS.get(ch, ch)} 10\n".encode("ascii"))
        time.sleep(0.03)

    def type(self, text):
        # Keys can be late or lost while the disk keeps interrupts off.
        # Allow plenty of time, since resending a late key types it twice.
        for ch in text:
            for _ in range(3):
                start = len(self.text())
                self.key(ch)
                try:
                    self.wait(re.escape(ch), start, 15)
                    break
                except RuntimeError:
                    continue
            else:
                raise RuntimeError(f"no echo for {ch!r}\n{self.text()[-1500:]}")

    def login(self):
        self.wait("SmallOS login:")
        self.type("root")
        self.key("\n")
        self.wait("/> $")

    def run(self, command):
        start = len(self.text())
        self.type(command)
        self.key("\n")
        self.wait(r"\n[^\n]*> $", start)
        return self.text()[start:]

    def halt(self):
        self.type("halt")
        self.key("\n")
        self.wait("System halted")
        self.stop()

    def stop(self):
        if self.qemu.poll() is None:
            self.qemu.kill()
        self.qemu.wait()


def volume(image):
    with open(image, "rb") as src:
        mbr = src.read(512)
        lba, count = struct.unpack("<II", mbr[446 + 24:446 + 32])
        src.seek(lba * 512)
        data = src.read(count * 512)
    path = image + ".ext2"
    with open(path, "wb") as dst:
        dst.write(data)
    return path


def read_file(image, path):
    out = image + ".file"
    if os.path.exists(out):
        os.unlink(out)
    subprocess.run(["debugfs", "-R", f"dump {path} {out}", volume(image)],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    if not os.path.exists(out):
        return None
    with open(out, "rb") as src:
        return src.read()


def check(name, ok, detail=""):
    print(f"[usb-storage-write-smoke] {'PASS' if ok else 'FAIL'} {name}")
    if not ok:
        raise RuntimeError(f"{name}\n{detail}")


def check_volume(name, image):
    result = subprocess.run(["e2fsck", "-fn", volume(image)],
                            capture_output=True, text=True, check=False)
    check(name, result.returncode == 0, result.stdout)


def test_persistence(args, workdir, image):
    guest = Guest(args, workdir, image)
    try:
        guest.login()
        for command in ("mkdir /keep", "cp /usr/bin/busybox /keep/big",
                        "cp /etc/passwd /keep/a", "cp /etc/group /keep/b",
                        "mv /keep/b /keep/a", "mkdir /keep/sub",
                        "mv /keep/sub /var/sub", "cp /etc/passwd /keep/gone",
                        "rm /keep/gone"):
            reply = guest.run(command)
            check(command, "failed" not in reply, reply)
        reply = guest.run("mv /var /var/sub")
        check("moving a directory into itself is refused", "failed" in reply, reply)
        start = len(guest.text())
        guest.type("reboot")
        guest.key("\n")
        guest.wait("SmallOS login:", start)
        guest.type("root")
        guest.key("\n")
        guest.wait("/> $", start)
        check("copy after reboot", "failed" not in guest.run("cp /keep/big /keep/again"))
        guest.halt()
    finally:
        guest.stop()
    check_volume("volume consistent after reboot and halt", image)
    big = read_file(image, "/usr/bin/busybox")
    check("large file survives", read_file(image, "/keep/big") == big)
    check("large file reads back", read_file(image, "/keep/again") == big)
    check("rename replaces a file", read_file(image, "/keep/a") == read_file(image, "/etc/group"))
    check("removed file is gone", read_file(image, "/keep/gone") is None)


def test_write_protect(args, workdir, image):
    with open(image, "rb") as src:
        before = src.read()
    guest = Guest(args, workdir, image, readonly=True)
    try:
        guest.login()
        check("write protection is reported", "usb: storage write-protected" in guest.text())
        reply = guest.run("cp /etc/passwd /new")
        check("write to a protected stick fails", "failed" in reply, reply)
        guest.halt()
    finally:
        guest.stop()
    with open(image, "rb") as src:
        check("protected stick is unchanged", src.read() == before)


def test_write_error(args, workdir, image):
    config = os.path.join(workdir, "blkdebug.conf")
    with open(config, "w", encoding="ascii") as out:
        out.write('[inject-error]\nevent = "write_aio"\niotype = "write"\n'
                  'errno = "5"\nonce = "off"\nimmediately = "off"\n')
    guest = Guest(args, workdir, image, blkdebug=f"blkdebug:{config}:")
    try:
        guest.login()
        reply = guest.run("cp /etc/passwd /new")
        check("write error is reported", "failed" in reply, reply)
        reply = guest.run("cat /etc/passwd")
        check("reads continue after a write error", "root:" in reply, reply)
    finally:
        guest.stop()
    check_volume("volume consistent after write errors", image)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--image", required=True)
    parser.add_argument("--qemu", default="qemu-system-i386")
    parser.add_argument("--memory", default="128")
    parser.add_argument("--timeout", type=float, default=120.0)
    args = parser.parse_args()

    for tool in ("e2fsck", "debugfs"):
        if not shutil.which(tool):
            print(f"{tool} is required (install e2fsprogs)", file=sys.stderr)
            return 1
    with tempfile.TemporaryDirectory(prefix="smallos-usb-write-") as workdir:
        try:
            check_volume("new image is consistent", shutil.copy(args.image, workdir))
            for test in (test_persistence, test_write_protect, test_write_error):
                image = os.path.join(workdir, test.__name__ + ".img")
                shutil.copyfile(args.image, image)
                test(args, workdir, image)
        except RuntimeError as error:
            print(f"usb storage write smoke failed: {error}", file=sys.stderr)
            return 1
    print("[usb-storage-write-smoke] PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
