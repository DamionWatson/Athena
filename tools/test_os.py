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
import socket
import subprocess
import sys
import tempfile
import threading
import time

PROMPT = "textos> "


class Machine:
    def __init__(self, image, qemu):
        self.tmp = tempfile.mkdtemp(prefix="textos-")
        self.monitor_path = os.path.join(self.tmp, "monitor.sock")
        self.proc = subprocess.Popen(
            [qemu, "-drive", f"format=raw,file={image}", "-display", "none",
             "-serial", "stdio", "-monitor", f"unix:{self.monitor_path},server,nowait",
             "-no-reboot", "-m", "64"],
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
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                idx = self.output.find(text, start)
            if idx >= 0:
                return idx + len(text)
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
        end = self.wait_for(PROMPT, timeout, start)
        out = self.output[start:end - len(PROMPT)]
        out = out.replace("\r\n", "\n")
        first_nl = out.find("\n")              # drop the echoed command line
        return out[first_nl + 1:] if first_nl >= 0 else ""

    def screendump(self, path):
        s = socket.socket(socket.AF_UNIX)
        s.connect(self.monitor_path)
        s.sendall(f"screendump {os.path.abspath(path)}\n".encode())
        time.sleep(0.5)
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

    m = Machine(args.image, args.qemu)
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

    print(f"\n{passed} passed, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
