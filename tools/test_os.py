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

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fsutil import open_fs  # noqa: E402


class Machine:
    def __init__(self, image, qemu, snapshot=False):
        self.tmp = tempfile.mkdtemp(prefix="textos-")
        self.monitor_path = os.path.join(self.tmp, "monitor.sock")
        self.proc = subprocess.Popen(
            [qemu, "-drive", f"format=raw,file={image}", "-display", "none",
             "-serial", "stdio", "-monitor", f"unix:{self.monitor_path},server,nowait",
             "-no-reboot", "-m", "64"] + (["-snapshot"] if snapshot else []),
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--qemu", default="qemu-system-i386")
    ap.add_argument("--screenshot")
    args = ap.parse_args()

    # Work on a copy: the tests write to the disk.
    work = tempfile.mkdtemp(prefix="textos-test-")
    image = os.path.join(work, "disk.img")
    shutil.copy(args.image, image)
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
        check("help <command>", "usage: echo" in out, out)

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
        check("FAT16 volume mounted at boot", "FAT16 volume TEXTOS mounted" in m.output, m.output[:600])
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
        check("df shows free space", "Free" in out and "TEXTOS" in out, out)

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

    # A CPU exception must show the panic screen (needs a fresh machine: it halts).
    m = Machine(args.image, args.qemu, snapshot=True)
    try:
        m.wait_for(PROMPT, timeout=15)
        m.send("crash --yes\r")
        m.wait_for("KERNEL PANIC", 5)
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
