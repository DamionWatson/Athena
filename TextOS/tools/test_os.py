#!/usr/bin/env python3
"""Automated boot test for TextOS.

Boots the image in QEMU with no display, talks to the shell over the serial
port (the kernel accepts input from both the PS/2 keyboard and COM1), runs a
script of commands and checks their output. Optionally saves a screenshot of
the VGA screen.

usage: test_os.py build/textos.img [--screenshot out.ppm] [--qemu qemu-system-i386]
"""
import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

PROMPT = re.compile(r"textos:(/[^\r\n>]*)> ")
OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fsutil import open_fs  # noqa: E402


class Machine:
    def __init__(self, image, qemu, snapshot=False, extra=(), usb=False, uefi=False):
        self.tmp = tempfile.mkdtemp(prefix="textos-")
        self.monitor_path = os.path.join(self.tmp, "monitor.sock")
        if usb:      # boot from an emulated USB stick (firmware USB boot; no other disk)
            drive = ["-usb", "-drive", f"if=none,id=stick,format=raw,file={image}",
                     "-device", "usb-storage,drive=stick,bootindex=1"]
        else:
            drive = ["-drive", f"format=raw,file={image}"]
        if uefi:     # UEFI firmware (OVMF) on a 64-bit PC; the loader starts the 32-bit kernel
            vars_copy = os.path.join(self.tmp, "ovmf_vars.fd")
            shutil.copy(OVMF_VARS, vars_copy)
            qemu = "qemu-system-x86_64"
            drive = ["-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
                     "-drive", f"if=pflash,format=raw,file={vars_copy}"] + drive
            if not usb:
                drive = ["-machine", "q35"] + drive        # q35: the disk is on an AHCI (SATA) controller
        self.proc = subprocess.Popen(
            [qemu] + drive + ["-display", "none",
             "-serial", "stdio", "-monitor", f"unix:{self.monitor_path},server,nowait",
             "-no-reboot", "-m", "256" if uefi else "64"] + (["-snapshot"] if snapshot else []) + list(extra),
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.output = ""
        self.lock = threading.Lock()
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        while True:
            b = self.proc.stdout.read1(4096)
            if not b:
                return
            with self.lock:
                self.output += b.decode("latin-1")

    def wait_for(self, text, timeout=10.0, start=0):
        """Wait for a string or compiled regex in the output after `start`.
        Returns (match start, match end)."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                if isinstance(text, str):
                    idx = self.output.find(text, start)
                    span = (idx, idx + len(text)) if idx >= 0 else None
                else:
                    m = text.search(self.output, start)
                    span = m.span() if m else None
            if span:
                return span
            if self.proc.poll() is not None:
                break
            time.sleep(0.05)
        raise AssertionError(f"timed out waiting for {text!r}; output so far:\n{self.output[-2000:]}")

    def send(self, text):
        for ch in text:                       # slow down a little: no UART flow control
            self.proc.stdin.write(ch.encode())
            self.proc.stdin.flush()
            time.sleep(0.002)

    def mark(self):
        with self.lock:
            return len(self.output)

    def keys(self, text, expect=None, timeout=10.0):
        """Send keys to a full-screen program; optionally wait for text to appear."""
        start = self.mark()
        self.send(text)
        if expect:
            self.wait_for(expect, timeout, start)

    def leave(self, key):
        """Send the key that closes a full-screen program and wait for the shell prompt."""
        start = self.mark()
        self.send(key)
        self.wait_for(PROMPT, 10, start)

    def confirm(self, command, answer="yes", timeout=60.0):
        """Run a command that asks for confirmation, answer it, return the output."""
        with self.lock:
            start = len(self.output)
        self.send(command + "\r")
        self.wait_for("continue: ", 10, start)
        out = self.run(answer, timeout)
        return out

    def run(self, command, timeout=10.0):
        """Type a command, wait for the next prompt, return its output."""
        with self.lock:
            start = len(self.output)
        self.send(command + "\r")
        end, _ = self.wait_for(PROMPT, timeout, start)
        out = self.output[start:end]
        out = out.replace("\r\n", "\n")
        first_nl = out.find("\n")              # drop the echoed command line
        return out[first_nl + 1:] if first_nl >= 0 else ""

    def monitor(self, command, wait=0.2):
        s = socket.socket(socket.AF_UNIX)
        s.connect(self.monitor_path)
        s.sendall(command.encode() + b"\n")
        time.sleep(wait)
        s.close()

    def screendump(self, path):
        self.monitor(f"screendump {os.path.abspath(path)}", wait=0.5)

    def type_keys(self, keys):
        """Press keys on the emulated PS/2 keyboard (QEMU sendkey names)."""
        s = socket.socket(socket.AF_UNIX)
        s.connect(self.monitor_path)
        for k in keys:
            s.sendall(f"sendkey {k}\n".encode())
            time.sleep(0.05)
        time.sleep(0.2)
        s.close()

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()


PATTERN = lambda n: bytes((i * 7 + i // 251) & 0xFF for i in range(n))  # noqa: E731


def extract(image, start, count, out):
    with open(image, "rb") as f, open(out, "wb") as g:
        f.seek(start * 512)
        g.write(f.read(count * 512))


def storage_tests(args, work):
    """Extra disks: hd1 = MBR (FAT32 + NTFS), sd0 = GPT on AHCI (FAT32 + FAT16), hd2 = blank,
    hd3 = exFAT, sd1 = NTFS left hibernated by Windows."""
    passed = failed = 0

    def check(name, cond, detail=""):
        nonlocal passed, failed
        if cond:
            passed += 1
            print(f"  PASS  {name}")
        else:
            failed += 1
            print(f"  FAIL  {name}\n{detail}")

    disks = {}
    for name in ("mbr", "gpt", "blank", "exfat", "hiber"):
        disks[name] = os.path.join(work, f"{name}.img")
        shutil.copy(os.path.join(args.testdisks, f"{name}.img"), disks[name])
    boot = os.path.join(work, "boot2.img")
    shutil.copy(args.image, boot)
    extra = ["-drive", f"format=raw,file={disks['mbr']},index=1,media=disk",
             "-drive", f"format=raw,file={disks['blank']},index=2,media=disk",
             "-drive", f"format=raw,file={disks['exfat']},index=3,media=disk",
             "-device", "ahci,id=ahci",
             "-drive", f"id=s0,file={disks['gpt']},if=none,format=raw",
             "-device", "ide-hd,drive=s0,bus=ahci.0",
             "-drive", f"id=s1,file={disks['hiber']},if=none,format=raw",
             "-device", "ide-hd,drive=s1,bus=ahci.1"]
    m = Machine(boot, args.qemu, extra=extra)
    try:
        m.wait_for(PROMPT, timeout=20)
        out = m.run("disks")
        check("finds IDE and AHCI disks", all(x in out for x in ("hd0", "hd1", "hd2", "sd0")), out)
        out = m.run("parts")
        check("reads MBR and GPT partitions",
              all(x in out for x in ("hd1p1", "hd1p2", "sd0p1", "sd0p2", "GPT", "Basic data")), out)
        check("auto-mounts FAT32, NTFS, FAT16",
              all(x in m.output for x in ("FAT32 volume on hd1p1", "NTFS volume on hd1p2", "FAT16 volume on sd0p2")),
              m.output[:900])
        out = m.run("ls /mnt")
        check("/mnt lists volumes", all(x in out for x in ("hd1p1", "hd1p2", "sd0p1", "sd0p2")), out)

        # FAT32
        out = m.run("cat '/mnt/hd1p1/Long File Name.txt'")
        check("FAT32 long file name", out == "long names work\n", repr(out))
        m.run("mkdir /mnt/hd1p1/notes")
        m.run("write /mnt/hd1p1/notes/a.txt written on fat32")
        out = m.run("cat /mnt/hd1p1/notes/a.txt")
        check("FAT32 mkdir + write", out == "written on fat32\n", repr(out))
        m.run("rm '/mnt/hd1p1/Long File Name.txt'")

        check("auto-mounts exFAT", "exFAT volume on hd3p1 mounted at /mnt/hd3p1" in m.output, m.output[:1200])
        check("NTFS on a clean volume is writable (existing files)",
              "NTFS volume on hd1p2 mounted at /mnt/hd1p2 (existing files only)" in m.output, m.output[:1200])
        check("NTFS left hibernated is read-only",
              "NTFS volume on sd1p1 mounted at /mnt/sd1p1 (read-only: Windows is hibernated)" in m.output,
              m.output[:1200])

        # NTFS
        out = m.run("ls /mnt/hd1p2")
        check("NTFS root listing", all(x in out for x in ("Documents", "many", "big.bin", "readme.txt")), out)
        out = m.run('cat "/mnt/hd1p2/Documents/Report 2026.txt"')
        check("NTFS file in subdirectory", out == "Quarterly report\nLine two\n", repr(out))
        out = m.run("ls /mnt/hd1p2/many", timeout=20)
        check("NTFS large directory (index allocation)", "80 file(s)" in out and "file079.txt" in out, out[-300:])
        out = m.run("cat /mnt/hd1p2/many/file042.txt")
        check("NTFS lookup in large directory", out == "file number 42\n", repr(out))
        m.run("cp /mnt/hd1p2/big.bin /mnt/hd1p1/copy.bin", timeout=30)
        out = m.run("ls /mnt/hd1p1")
        check("copy 1 MiB NTFS -> FAT32", re.search(r"copy\.bin\s+1048576", out) is not None, out)
        # NTFS writing: existing files only
        out = m.run("write /mnt/hd1p2/x.txt no")
        check("NTFS refuses new files", "existing files only" in out, out)
        out = m.run("rm /mnt/hd1p2/many/file001.txt") + m.run("mkdir /mnt/hd1p2/newdir")
        check("NTFS refuses delete and mkdir", out.count("existing files only") == 2, out)
        m.run("write /mnt/hd1p2/readme.txt changed by TextOS")
        out = m.run("cat /mnt/hd1p2/readme.txt")
        check("NTFS rewrite small file", out == "changed by TextOS\n", repr(out))
        m.run("write /mnt/hd1p2/many/file042.txt forty two")
        out = m.run("cat /mnt/hd1p2/many/file042.txt")
        check("NTFS rewrite file in large directory", out == "forty two\n", repr(out))
        m.run("cp /mnt/hd1p1/photos/big.bin /mnt/hd1p2/readme.txt", timeout=30)
        out = m.run("ls /mnt/hd1p2")
        check("NTFS grow resident file to 300 KiB", re.search(r"readme\.txt\s+307200", out) is not None, out)
        m.run("cp /mnt/hd1p2/big.bin '/mnt/hd1p2/Documents/Report 2026.txt'", timeout=30)
        m.run("write /mnt/hd1p2/big.bin now small")
        out = m.run("ls /mnt/hd1p2") + m.run("ls /mnt/hd1p2/Documents")
        check("NTFS shrink and grow non-resident files",
              re.search(r"big\.bin\s+10\s", out) and re.search(r"Report 2026\.txt\s+1048576", out), out)
        m.keys("edit /mnt/hd1p2/many/file007.txt\r", "file007.txt")
        m.keys("Edited. ")
        m.keys("\x13", "Saved")
        m.leave("\x18")
        out = m.run("cat /mnt/hd1p2/many/file007.txt")
        check("editor saves an existing file on NTFS", out == "Edited. file number 7\n", repr(out))
        out = m.run("write /mnt/sd1p1/notes.txt changed")
        check("hibernated NTFS refuses writes", "read-only" in out, out)
        out = m.run("cat /mnt/sd1p1/notes.txt")
        check("hibernated NTFS still readable", out == "left by Windows\n", repr(out))

        # exFAT
        out = m.run("ls /mnt/hd3p1")
        check("exFAT root listing", all(x in out for x in ("Holiday Photos", "deep", "lots", "big.bin", "caf?.txt")), out)
        out = m.run("cat '/mnt/hd3p1/Holiday Photos/a very long file name for an exfat volume.txt'")
        check("exFAT long name, any case", out == "long names are fine\n", repr(out))
        out = m.run("cat /mnt/hd3p1/deep/a/b/c.txt") + m.run("cat /mnt/hd3p1/caf?.txt")
        check("exFAT nested folders and non-ASCII name", out == "three levels down\naccent\n", repr(out))
        out = m.run("ls /mnt/hd3p1/lots")
        check("exFAT folder over several clusters", "60 file(s)" in out, out[-200:])
        m.run("write '/mnt/hd3p1/Notes from TextOS.txt' a long name written by TextOS")
        m.run("write /mnt/hd3p1/hello.txt replaced")
        m.run("mkdir '/mnt/hd3p1/New Folder'")
        m.run("cp /mnt/hd3p1/big.bin '/mnt/hd3p1/New Folder/big copy.bin'", timeout=30)
        m.run("mv '/mnt/hd3p1/Notes from TextOS.txt' '/mnt/hd3p1/New Folder/Renamed Notes.txt'")
        m.run("mv /mnt/hd3p1/deep /mnt/hd3p1/Deeper")
        m.confirm("rm -r /mnt/hd3p1/lots")
        for i in range(45):                    # grows the folder past one cluster
            m.run(f"write '/mnt/hd3p1/New Folder/entry number {i}.txt' entry {i}")
        out = m.run("ls '/mnt/hd3p1/New Folder'")
        check("exFAT create, copy, rename into folder, grow folder",
              "47 file(s)" in out and "Renamed Notes.txt" in out and re.search(r"big copy\.bin\s+716800", out), out[-400:])
        out = m.run("cat '/mnt/hd3p1/New Folder/Renamed Notes.txt'") + m.run("cat /mnt/hd3p1/hello.txt")
        check("exFAT read back", out == "a long name written by TextOS\nreplaced\n", repr(out))
        out = m.run("ls /mnt/hd3p1")
        check("exFAT rename folder and rm -r", "Deeper" in out and "lots" not in out, out)

        out = m.run("df")
        check("df shows all volumes", all(x in out for x in ("NTFS", "WINDATA", "USBDATA", "GPTVOL")), out)

        # AHCI / GPT
        m.run("write /mnt/sd0p1/sata.txt hello over AHCI")
        out = m.run("cat /mnt/sd0p1/sata.txt")
        check("AHCI disk read/write", out == "hello over AHCI\n", repr(out))
        out = m.run("mv /mnt/sd0p1/sata.txt /mnt/sd0p2")
        out = m.run("ls /mnt/sd0p2")
        check("move between volumes", "sata.txt" in out and "small.txt" in out, out)

        # Partitioning and formatting the blank disk
        out = m.run("format hd0p1 fat16")
        check("refuses to touch the boot disk", "will not change" in out, out)
        out = m.confirm("mklabel hd2 gpt", answer="no")
        check("confirmation can cancel", "Cancelled" in out, out)
        out = m.confirm("mklabel hd2 gpt")
        check("mklabel gpt", "empty GPT" in out, out)
        out = m.run("mkpart hd2 40M fat32")
        check("mkpart on GPT", "Created hd2p1 (40 MiB)" in out, out)
        out = m.run("mkpart hd2 rest fat16")
        check("mkpart rest", "Created hd2p2" in out, out)
        out = m.confirm("format hd2p1 fat32 NEWVOL", timeout=60)
        check("format FAT32", "is FAT32, mounted at /mnt/hd2p1" in out, out)
        out = m.confirm("format hd2p2 fat16 SECOND", timeout=60)
        check("format FAT16", "is FAT16, mounted at /mnt/hd2p2" in out, out)
        m.run("write /mnt/hd2p1/fresh.txt made by TextOS")
        out = m.confirm("rmpart hd2p2")
        check("rmpart", "Deleted hd2p2" in out, out)
        out = m.run("parts hd2")
        check("partition list after rmpart", "hd2p1" in out and "hd2p2" not in out, out)
        out = m.run("mkpart hd2 rest exfat")
        check("mkpart exfat", "Created hd2p2" in out and "format hd2p2 exfat" in out, out)
        out = m.confirm("format hd2p2 exfat PHOTOS", timeout=60)
        check("format exFAT", "is exFAT, mounted at /mnt/hd2p2" in out, out)
        m.run("mkdir /mnt/hd2p2/DCIM")
        m.run("write /mnt/hd2p2/DCIM/first.txt on a fresh exFAT volume")
        out = m.run("cat /mnt/hd2p2/DCIM/first.txt")
        check("use the new exFAT volume", out == "on a fresh exFAT volume\n", repr(out))

        m.send("shutdown\r")
        m.proc.wait(timeout=10)
    except (AssertionError, subprocess.TimeoutExpired) as e:
        failed += 1
        print(f"  FAIL  {e}")
    finally:
        m.close()

    # Host-side checks of what TextOS wrote.
    part = os.path.join(work, "part.img")
    have_fsck = shutil.which("fsck.fat") is not None
    have_mtools = shutil.which("mcopy") is not None
    if have_fsck and have_mtools:
        extract(disks["mbr"], 2048, 98304, part)
        r = subprocess.run(["fsck.fat", "-n", part], capture_output=True, text=True)
        check("host: FAT32 written by TextOS is clean (fsck.fat)", r.returncode == 0, r.stdout + r.stderr)
        got = subprocess.run(["mcopy", "-n", "-i", part, "::/copy.bin", "-"], capture_output=True).stdout
        check("host: copied file content is identical", got == PATTERN(1024 * 1024), len(got))
        listing = subprocess.run(["mdir", "-i", part, "::"], capture_output=True, text=True).stdout
        check("host: long-name file deleted cleanly", "Long File" not in listing, listing)
        extract(disks["blank"], 2048, 81920, part)
        r = subprocess.run(["fsck.fat", "-n", part], capture_output=True, text=True)
        check("host: FAT32 formatted by TextOS is clean", r.returncode == 0, r.stdout + r.stderr)
        got = subprocess.run(["mtype", "-i", part, "::/fresh.txt"], capture_output=True, text=True).stdout
        check("host: reads file on TextOS-formatted volume", got == "made by TextOS\n", repr(got))
    if shutil.which("sgdisk"):
        r = subprocess.run(["sgdisk", "-v", disks["blank"]], capture_output=True, text=True)
        check("host: GPT written by TextOS verifies (sgdisk -v)", "No problems found" in r.stdout, r.stdout)
        info = subprocess.run(["sgdisk", "-i", "2", disks["blank"]], capture_output=True, text=True).stdout
        if shutil.which("fsck.exfat") and "First sector: " in info:
            first = int(info.split("First sector: ")[1].split()[0])
            last = int(info.split("Last sector: ")[1].split()[0])
            extract(disks["blank"], first, last - first + 1, part)
            r = subprocess.run(["fsck.exfat", "-n", part], capture_output=True, text=True)
            check("host: exFAT formatted by TextOS is clean (fsck.exfat)", r.returncode == 0 and "clean" in r.stdout,
                  r.stdout + r.stderr)
    if shutil.which("fsck.exfat"):
        extract(disks["exfat"], 2048, 48 * 2048 - 2048, part)
        r = subprocess.run(["fsck.exfat", "-n", part], capture_output=True, text=True)
        check("host: exFAT written by TextOS is clean (fsck.exfat)",
              r.returncode == 0 and "clean" in r.stdout, r.stdout + r.stderr)
    if shutil.which("ntfscat") and shutil.which("ntfsresize"):
        extract(disks["mbr"], 100352, 96 * 2048 - 100352, part)
        r = subprocess.run(["ntfsresize", "-i", "-f", part], capture_output=True, text=True)
        check("host: NTFS cluster accounting matches $Bitmap (ntfsresize)",
              r.returncode == 0 and "Space in use" in r.stdout and "failed" not in r.stdout + r.stderr,
              r.stdout + r.stderr)
        def ntcat(name):
            return subprocess.run(["ntfscat", part, name], capture_output=True).stdout
        check("host: NTFS file grown by TextOS", ntcat("readme.txt") == PATTERN(300 * 1024))
        check("host: NTFS file shrunk by TextOS", ntcat("big.bin") == b"now small\n")
        check("host: NTFS file grown to 1 MiB", ntcat("Documents/Report 2026.txt") == PATTERN(1024 * 1024))
        check("host: NTFS edits in a large directory",
              ntcat("many/file042.txt") == b"forty two\n" and ntcat("many/file007.txt") == b"Edited. file number 7\n")
        r = subprocess.run(["ntfsfix", "-n", part], capture_output=True, text=True)
        check("host: ntfsfix -n finds no problems", r.returncode == 0 and "successfully" in r.stdout, r.stdout + r.stderr)
    return passed, failed


def screen_has_text(ppm_path):
    """True if a QEMU screendump (binary PPM) has a good number of non-black pixels."""
    with open(ppm_path, "rb") as f:
        data = f.read()
    parts = data.split(b"\n", 3)                  # P6, "w h", 255, pixels
    pixels = parts[3]
    lit = sum(1 for i in range(0, len(pixels), 3) if pixels[i] or pixels[i + 1] or pixels[i + 2])
    return lit > 2000


def uefi_tests(args, work):
    passed = failed = 0

    def check(name, cond, detail=""):
        nonlocal passed, failed
        if cond:
            passed += 1
            print(f"  PASS  {name}")
        else:
            failed += 1
            print(f"  FAIL  {name}\n{detail}")

    # 1. UEFI PC with the TextOS disk on a SATA (AHCI) controller.
    img = os.path.join(work, "uefi.img")
    shutil.copy(args.image, img)
    m = Machine(img, args.qemu, uefi=True)
    try:
        m.wait_for(PROMPT, timeout=90)
        check("UEFI: loader runs from /EFI/BOOT/BOOTX64.EFI", "TextOS UEFI loader" in m.output, m.output[-1500:])
        check("UEFI: kernel started by the loader", "Booted by UEFI" in m.output, m.output[-1500:])
        check("UEFI: SATA boot disk driven natively", "FAT16 volume on sd0p1 mounted at /" in m.output, m.output[-1500:])
        out = m.run("mem")
        kb = int(re.search(r"Physical memory : (\d+) KiB", out).group(1))
        check("UEFI: memory size from the UEFI memory map", 200 * 1024 < kb <= 256 * 1024, out)
        m.run("write /uefi.txt written after a UEFI boot")
        out = m.run("cat /uefi.txt")
        check("UEFI: write and read a file", out == "written after a UEFI boot\n", repr(out))
        t0 = time.time()
        m.run("sleep 1000")
        elapsed = time.time() - t0
        check("UEFI: timer (PIT) works", 0.9 <= elapsed <= 2.5, f"took {elapsed:.2f}s")
        m.keys("files\r", "TextOS Files")
        time.sleep(0.5)
        shot = os.path.join(work, "uefi.ppm")
        m.screendump(shot)
        check("UEFI: text drawn on the graphics framebuffer", os.path.exists(shot) and screen_has_text(shot))
        m.leave("q")
        m.send("shutdown\r")
        m.proc.wait(timeout=10)
        check("UEFI: shutdown powers off", True)
    except (AssertionError, subprocess.TimeoutExpired, AttributeError) as e:
        failed += 1
        print(f"  FAIL  {e}")
    finally:
        m.close()
    try:
        _, fs = open_fs(img)
        check("UEFI: host reads the file TextOS wrote", fs.read_file("/uefi.txt") == b"written after a UEFI boot\n")
    except Exception as e:  # noqa: BLE001
        check("UEFI: host-side image check", False, repr(e))

    # 2. UEFI PC booting from a USB stick: no native driver, so the loader's copy (rd0) is used.
    img = os.path.join(work, "uefi-usb.img")
    shutil.copy(args.image, img)
    m = Machine(img, args.qemu, uefi=True, usb=True)
    try:
        m.wait_for(PROMPT, timeout=90)
        check("UEFI USB: boot disk copy in memory used", "Disk rd0: copy of the boot disk in memory" in m.output,
              m.output[-1500:])
        check("UEFI USB: FAT16 volume mounted at /", "FAT16 volume on rd0p1 mounted at /" in m.output, m.output[-1500:])
        out = m.run("cat /readme.txt")
        check("UEFI USB: read a file", "Welcome to TextOS!" in out, out)
        m.run("write /ram.txt kept in memory")
        out = m.run("cat /ram.txt")
        check("UEFI USB: files can be written (in memory)", out == "kept in memory\n", repr(out))
    except AssertionError as e:
        failed += 1
        print(f"  FAIL  {e}")
    finally:
        m.close()
    try:
        _, fs = open_fs(img)
        names = [e.name.lower() for e in fs.listdir("/")]
        check("UEFI USB: the stick itself is not changed", "ram.txt" not in names, names)
    except Exception as e:  # noqa: BLE001
        check("UEFI USB: host-side image check", False, repr(e))
    return passed, failed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--qemu", default="qemu-system-i386")
    ap.add_argument("--screenshot")
    ap.add_argument("--testdisks", help="directory from tools/mktestdisks.py: also run the storage tests")
    args = ap.parse_args()

    # Work on a copy: the tests write to the disk.
    work = tempfile.mkdtemp(prefix="textos-test-")
    image = os.path.join(work, "disk.img")
    shutil.copy(args.image, image)
    img, fs = open_fs(image)                       # seed a CRLF file for the editor test
    fs.write_file("/crlf.txt", b"line1\r\nline2\r\n")
    with open(image, "r+b") as f:
        f.write(img)
    m = Machine(image, args.qemu)
    passed = failed = 0

    def check(name, cond, detail=""):
        nonlocal passed, failed
        if cond:
            passed += 1
            print(f"  PASS  {name}")
        else:
            failed += 1
            print(f"  FAIL  {name}\n{detail}")

    try:
        m.wait_for(PROMPT, timeout=15)
        check("boots to shell prompt", "Type 'help'" in m.output)


        out = m.run("help")
        check("help lists commands", all(c in out for c in ("echo", "mem", "shutdown")), out)

        out = m.run('echo hello   "big world"')
        check("echo with quoting", out.strip() == "hello big world", repr(out))

        out = m.run("ver")
        check("ver shows OS name", "TextOS" in out, out)

        out = m.run("mem")
        check("mem reports ~64 MiB", "(64 MiB)" in out, out)

        out = m.run("frobnicate")
        check("unknown command reported", "command not found" in out, out)

        out = m.run("help echo")
        check("help <command>", out.startswith("echo [text...]"), out)

        m.run("echo first")
        m.send("\x1b[A")                      # Up arrow recalls last command
        out = m.run("")
        check("history recall with Up arrow", out.strip() == "first", repr(out))

        out = m.run("history")
        check("history command", "echo first" in out, out)

        m.send("abc\x7f\x7fz")                # backspace editing -> "az"
        out = m.run("")
        check("backspace editing", "az: command not found" in out, repr(out))

        out = m.run("date")
        check("date reads RTC", "(RTC)" in out, out)

        # --- milestone 2: interrupts and timer ---
        out = m.run("uptime")
        check("uptime counts timer ticks", out.startswith("up 0:00:") and "ms since boot" in out, out)
        ms1 = int(out.split("(")[1].split()[0])
        t0 = time.time()
        m.run("sleep 1000")
        elapsed = time.time() - t0
        check("sleep 1000 waits about 1 s", 0.9 <= elapsed <= 2.5, f"took {elapsed:.2f}s")
        out = m.run("uptime")
        ms2 = int(out.split("(")[1].split()[0])
        check("timer advanced during sleep", ms2 - ms1 >= 1000, f"{ms1} -> {ms2}")

        with m.lock:
            start = len(m.output)
        m.type_keys(["e", "c", "h", "o", "spc", "shift-h", "i", "ret"])
        m.wait_for(PROMPT, 5, start)
        check("PS/2 keyboard via IRQ1 (shift too)", "\nHi\r\n" in m.output[start:], repr(m.output[start:]))

        out = m.run("crash")
        check("crash asks for confirmation", "--yes" in out, out)

        # --- milestone 3: disk and FAT16 ---
        check("FAT16 boot volume mounted at /", "FAT16 volume on hd0p1 mounted at /" in m.output, m.output[:600])
        out = m.run("ls")
        check("ls shows files from the build", all(x in out for x in ("docs", "notes", "readme.txt")), out)
        out = m.run("cat readme.txt")
        check("cat reads a file", "Welcome to TextOS!" in out, out)
        m.run("cd docs")
        out = m.run("pwd")
        check("cd + pwd", out.strip() == "/docs", out)
        check("prompt shows directory", "textos:/docs> " in m.output[-200:], m.output[-200:])
        out = m.run("cat about.txt ../notes/todo.txt")
        check("relative paths and ..", "C++" in out and "text editor" in out, out)
        m.run("cd /")
        m.run("mkdir projects")
        m.run("write projects/hello.txt Hello from TextOS")
        m.run("append projects/hello.txt second line")
        out = m.run("cat /projects/hello.txt")
        check("mkdir + write + append", out == "Hello from TextOS\nsecond line\n", repr(out))
        big = "x" * 70
        for i in range(40):                         # > 1 cluster: exercises cluster chains
            m.run(f"append big.txt {i:02d}{big}")
        out = m.run("ls")
        check("multi-cluster file size", re.search(r"big\.txt\s+2920\b", out) is not None, out)
        m.run("cp big.txt projects")
        m.run("mv projects/hello.txt projects/greeting.txt")
        out = m.run("ls projects")
        check("cp into dir + mv rename", "big.txt" in out and "greeting.txt" in out and "hello.txt" not in out, out)
        m.run("mkdir old")
        m.run("touch old/empty.txt")
        m.run("mv old projects")
        out = m.run("ls projects/old")
        check("mv directory into directory", "empty.txt" in out, out)
        out = m.run("rmdir projects/old")
        check("rmdir refuses non-empty dir", "not empty" in out, out)
        m.run("rm projects/old/empty.txt")
        m.run("rmdir projects/old")
        m.run("rm big.txt")
        out = m.run("ls")
        check("rm + rmdir", "big.txt" not in out and "old" not in out, out)
        out = m.run("write averyverylongname.txt x")
        check("8.3 name rule enforced", "invalid name" in out, out)
        out = m.run("cat nothere.txt")
        check("missing file error", "no such file" in out, out)
        out = m.run("df")
        check("df shows free space", "Free KiB" in out and "TEXTOS" in out, out)

        # --- milestone 4: text editor ---
        LEFT, HOME, END, DOWN, DEL = "\x1b[D", "\x1b[H", "\x1b[F", "\x1b[B", "\x1b[3~"
        CTRL = lambda c: chr(ord(c) & 0x1F)  # noqa: E731
        m.keys("edit /m4.txt\r", "Edit: /m4.txt")
        check("edit opens a new file", "New file" in m.output[-3000:], m.output[-500:])
        m.keys("hello wrld" + LEFT * 3 + "o" + END + "\rline 2xx\b\b")
        m.keys(CTRL("s"), "Saved 2 lines")
        m.leave(CTRL("x"))
        out = m.run("cat /m4.txt")
        check("type, arrows, backspace, save", out == "hello world\nline 2\n", repr(out))

        m.run("write /cut.txt one")
        m.run("append /cut.txt two")
        m.run("append /cut.txt three")
        m.keys("edit /cut.txt\r", "Read 3 lines")
        m.keys(CTRL("k"), "Cut 1 line")
        m.keys(DOWN + CTRL("u"))
        m.keys(CTRL("f"), "Find:")
        m.keys("THR\r")
        m.keys("*" + HOME + DEL + END + "\r    indent\rnext")
        m.keys(CTRL("s"), "Saved")
        m.leave(CTRL("x"))
        out = m.run("cat /cut.txt")
        check("cut/paste, find, delete, auto-indent",
              out == "two\none\nthree\n    indent\n    next\n", repr(out))

        m.keys("edit /cut.txt\r", "Read 5 lines")
        m.keys(CTRL("g"), "Go to line:")
        m.keys("4\r", "Ln 4/5")
        m.keys("changed")
        m.keys(CTRL("x"), "Save changes?")
        m.leave("n")
        out = m.run("cat /cut.txt")
        check("go to line + discard unsaved changes", out == "two\none\nthree\n    indent\n    next\n", repr(out))

        m.keys("edit /crlf.txt\r", "CRLF line endings kept")
        m.keys(END + "!")
        m.keys(CTRL("w"), "Save as:")
        m.keys("\b" * 9 + "crlf2.txt\r", "Saved 2 lines")
        m.leave(CTRL("x"))

        m.keys("view /readme.txt\r", "View: /readme.txt")
        m.keys("x", "View mode")
        m.leave("q")
        check("view is read-only and q quits", True)
        out = m.run("view /nothere.txt")
        check("view reports a missing file", "no such file" in out, out)
        out = m.run("help edit")
        check("help edit", out.startswith("edit [file]") and "^S save" in out, out)

        # --- milestone 5: file explorer ---
        F4, F10, CTRL_U = "\x1b[14~", "\x1b[21~", "\x15"
        m.run("mkdir /fx")
        m.run("write /fx/a.txt alpha")
        m.run("mkdir /fx/sub")
        m.run("write /fx/sub/b.txt beta")
        m.run("mkdir /fy")
        m.keys("files /fx\r", "TextOS Files")
        check("files opens two panes", "/fx" in m.output[-4000:] and "a.txt" in m.output[-4000:], m.output[-800:])
        m.keys("\t" + "g", "Go to folder:")
        m.keys(CTRL_U + "/fy\r", " /fy ")
        m.keys("\t")                                 # back to the left pane (/fx): .., sub/, a.txt
        m.keys(DOWN + "c", "Copy sub to:")
        m.keys("\r", "Copied 1 item to /fy")
        check("files: copy a folder to the other pane", True)
        m.keys(DOWN + "r", "Rename to:")
        m.keys(CTRL_U + "c.txt\r", "Renamed to /fx/c.txt")
        m.keys(" ", "1 marked")
        m.keys("m", "Move c.txt to:")
        m.keys("\r", "Moved 1 item to /fy")
        check("files: rename, mark and move", True)
        m.keys("n", "New folder name:")
        m.keys("new\r", "Created folder /fx/new")
        m.keys(DOWN + "d", "Delete 1 folder and 1 file")
        m.keys("y", "Deleted 1 file and 1 folder")
        check("files: new folder, delete a folder tree", True)
        m.keys("\t" + END + "v", "View: /fy/c.txt")
        m.keys("q", "TextOS Files")
        m.keys(F4, "Edit: /fy/c.txt")
        m.keys(END + " more")
        m.keys(CTRL("s"), "Saved")
        m.keys(CTRL("x"), "TextOS Files")
        check("files: view and edit (F4) a file", True)
        m.keys("?", "Files: keys")
        m.keys("x")
        m.leave(F10)
        check("files: F10 quits into the active pane's folder", "textos:/fy> " in m.output[-200:], m.output[-200:])
        out = m.run("cat /fy/c.txt /fy/sub/b.txt")
        check("files: results on disk", out == "alpha more\nbeta\n", repr(out))
        out = m.run("ls /fx")
        check("files: source folder after move/delete", "new" in out and "a.txt" not in out and "sub" not in out, out)
        m.keys("files\r", "TextOS Files")
        m.leave("\x1b")
        check("files: Esc quits", True)
        m.run("cd /")

        # --- milestone 6: polish ---
        out = m.run("ec\thi there")
        check("Tab completes a command", out.strip() == "hi there", repr(out))
        out = m.run("cat /rea\t")
        check("Tab completes a file name", "Welcome to TextOS!" in out, out)
        out = m.run("ls /do\t")
        check("Tab completes a folder name", "about.txt" in out, out)
        m.keys("cat /docs/\t\t", "fs.txt")
        m.leave(CTRL("c"))
        check("Tab Tab lists the choices", "about.txt" in m.output[-300:], m.output[-300:])
        out = m.run("ls /docs > /ls.txt")
        check("> redirects output to a file", out.strip() == "", repr(out))
        m.run("echo the end >> /ls.txt")
        out = m.run("cat /ls.txt")
        check(">> appends output", "about.txt" in out and out.endswith("the end\n"), repr(out))
        m.run("help > /h.txt")
        m.run("help >> /h.txt")
        m.keys("cat /h.txt | more\r", "-- More --")
        m.leave(" ")
        check("| more pages long output", "shutdown" in m.output[-2500:], m.output[-500:])
        m.keys("more /h.txt\r", "-- More --")
        m.leave("q")
        check("more <file> and q stops", True)
        out = m.run("help files")
        check("help pages from disk", out.startswith("files [folder]") and "Backspace  parent folder" in out, out)
        out = m.run("help usb")
        check("help topic page", "Rufus" in out and "Legacy" in out, out)
        out = m.run("help nothing")
        check("help for an unknown topic", "no such command or topic" in out, out)
        out = m.run("cp -r /docs /docs2")
        check("cp -r copies a folder", "Copied 1 folder(s), 2 file(s)" in out, out)
        out = m.confirm("rm -r /docs2")
        out = m.run("ls /")
        check("rm -r deletes a folder tree", "docs2" not in out and "docs" in out, out)

        if args.screenshot:
            m.run("clear")
            m.run("ver")
            m.run("help")
            m.screendump(args.screenshot)

        m.send("shutdown\r")
        try:
            m.proc.wait(timeout=10)
            check("shutdown powers off QEMU", True)
        except subprocess.TimeoutExpired:
            check("shutdown powers off QEMU", False, m.output[-500:])
    except AssertionError as e:
        failed += 1
        print(f"  FAIL  {e}")
    finally:
        m.close()

    # The files TextOS wrote must be readable from the PC (host-side FAT16 check).
    try:
        _, fs = open_fs(image)
        data = fs.read_file("/projects/greeting.txt")
        check("host reads file written by TextOS", data == b"Hello from TextOS\nsecond line\n", repr(data))
        crlf = fs.read_file("/crlf2.txt")
        check("host: editor kept CRLF line endings", crlf == b"line1!\r\nline2\r\n", repr(crlf))
        copy = fs.read_file("/projects/big.txt")
        check("host reads multi-cluster copy", len(copy) == 2920 and copy.startswith(b"00xxx"), len(copy))
        if shutil.which("fsck.fat"):
            part = os.path.join(work, "part.img")
            with open(image, "rb") as f, open(part, "wb") as g:
                f.seek(2048 * 512)
                g.write(f.read())
            r = subprocess.run(["fsck.fat", "-n", part], capture_output=True, text=True)
            check("fsck.fat finds no errors", r.returncode == 0, r.stdout + r.stderr)
    except Exception as e:  # noqa: BLE001
        check("host-side image check", False, repr(e))

    if args.testdisks:
        p, f = storage_tests(args, work)
        passed += p
        failed += f

    # USB boot: no IDE disk, so the kernel must use the BIOS (INT 13h) for the stick.
    usb_img = os.path.join(work, "usb.img")
    shutil.copy(args.image, usb_img)
    m = Machine(usb_img, args.qemu, usb=True)
    try:
        m.wait_for(PROMPT, timeout=30)
        check("USB boot: stick found through the BIOS", "Disk bd0: BIOS disk" in m.output, m.output[:800])
        check("USB boot: FAT16 volume mounted at /", "FAT16 volume on bd0p1 mounted at /" in m.output, m.output[:800])
        out = m.run("cat /readme.txt")
        check("USB boot: read a file", "Welcome to TextOS!" in out, out)
        m.run("cp -r /docs /usbdocs")
        m.run("write /usb.txt written on the stick")
        out = m.run("cat /usb.txt /usbdocs/about.txt")
        check("USB boot: write and read back", out.startswith("written on the stick\n") and "C++" in out, out)
        t0 = time.time()
        m.run("sleep 1000")
        elapsed = time.time() - t0
        check("USB boot: timer still right after BIOS calls", 0.9 <= elapsed <= 2.5, f"took {elapsed:.2f}s")
        m.keys("files\r", "TextOS Files")
        m.leave("q")
        m.send("shutdown\r")
        m.proc.wait(timeout=10)
    except (AssertionError, subprocess.TimeoutExpired) as e:
        failed += 1
        print(f"  FAIL  {e}")
    finally:
        m.close()
    try:
        _, fs = open_fs(usb_img)
        data = fs.read_file("/usb.txt")
        check("host reads file TextOS wrote to the USB stick", data == b"written on the stick\n", repr(data))
        _, orig = open_fs(args.image)
        check("host: folder copied on the stick is identical",
              fs.read_file("/usbdocs/about.txt") == orig.read_file("/docs/about.txt"))
    except Exception as e:  # noqa: BLE001
        check("host-side USB image check", False, repr(e))

    # UEFI boot (OVMF firmware): the loader in /EFI/BOOT/BOOTX64.EFI starts the same kernel.
    if os.path.exists(OVMF_CODE) and shutil.which("qemu-system-x86_64"):
        p, f = uefi_tests(args, work)
        passed += p
        failed += f
    else:
        print("  SKIP  UEFI tests (needs qemu-system-x86_64 and OVMF)")

    # A CPU exception must show the panic screen (needs a fresh machine: it halts).
    m = Machine(args.image, args.qemu, snapshot=True)
    try:
        m.wait_for(PROMPT, timeout=15)
        m.send("crash --yes\r")
        m.wait_for("has been halted", 5)
        check("divide error shows panic screen", "EXCEPTION 0 (Divide by zero)" in m.output, m.output[-500:])
    except AssertionError as e:
        failed += 1
        print(f"  FAIL  {e}")
    finally:
        m.close()

    shutil.rmtree(work, ignore_errors=True)
    print(f"\n{passed} passed, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
