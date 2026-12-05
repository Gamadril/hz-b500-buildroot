#!/usr/bin/env python3
# Host check for can-fw against a fake uart2can adapter on a pty (protocol:
# uart2can docs/uart-ota.md). Run: python3 can-fw-test.py path/to/can-fw
import hashlib, os, pty, select, subprocess, sys, threading, time, zlib

CAN_FW = sys.argv[1]


def image(seed, size=1300):
    body = bytes([0xE9]) + bytes((i * seed) & 0xFF for i in range(size - 1))
    return body + hashlib.sha256(body).digest()


class Adapter(threading.Thread):
    """uart2can as seen over the UART; `boots` decides what runs after UD."""

    def __init__(self, sha, state="U", ota=True, boots=True, drop_reply_for=None):
        super().__init__(daemon=True)
        self.master, slave = pty.openpty()
        self.path = os.ttyname(slave)
        self.slot, self.state, self.sha = "0", state, sha
        self.ota, self.boots, self.drop = ota, boots, drop_reply_for
        self.frames = 0
        self.prev = ("1", "V", "cd" * 32)  # image UX returns to
        self.stop = False

    def out(self, s):
        os.write(self.master, s.encode() if isinstance(s, str) else s)

    def run(self):
        buf, binary, data, size, gear = b"", False, b"", 0, 0
        while not self.stop:
            r, _, _ = select.select([self.master], [], [], 0.05)
            if time.time() - gear > 0.2 and not binary:  # gear + CAN records
                self.out("t1D213F\rt1A0811\r")
                gear = time.time()
            if not r:
                continue
            try:
                buf += os.read(self.master, 4096)
            except OSError:
                return
            if binary:
                while len(buf) >= 9 and buf[0] == 0xA5:
                    seq, ln = int.from_bytes(buf[1:3], "little"), int.from_bytes(buf[3:5], "little")
                    if len(buf) < 9 + ln:
                        break
                    frame, buf = buf[: 9 + ln], buf[9 + ln :]
                    if zlib.crc32(frame[1 : 5 + ln]) != int.from_bytes(frame[5 + ln :], "little"):
                        continue
                    self.frames += 1
                    if seq == len(data) // 512 and ln == min(512, size - len(data)):
                        data += frame[5 : 5 + ln]
                    if self.drop == seq and self.frames == seq + 1:
                        continue  # lost reply: host must resend
                    if len(data) == size:
                        if data[0] != 0xE9:
                            self.out("UFV\r")
                        else:
                            self.out("UD\r")
                            self.reboot(data[-32:].hex())
                        binary = False
                        break
                    self.out("UK%04X\r" % (len(data) // 512))
                continue
            while b"\r" in buf:
                line, buf = buf.split(b"\r", 1)
                line = line.decode(errors="replace")
                if not self.ota and line.startswith("U"):
                    self.out("\a")
                elif line == "UI":
                    self.out("UI%s,%s,%s\r" % (self.slot, self.state, self.sha))
                elif line.startswith("UB") and line[2:].isdigit() and self.state != "P":
                    size, data, binary = int(line[2:]), b"", True
                    self.out("\r")
                    break
                elif line in ("UC", "UX") and self.state == "P":
                    self.out("\r")
                    if line == "UC":
                        self.state = "V"
                    else:
                        self.slot, self.state, self.sha = self.prev
                elif line == "V":
                    self.out("V1013\r")
                else:
                    self.out("\a")

    def reboot(self, new_sha):
        self.prev = (self.slot, "V", self.sha)
        time.sleep(1)
        if self.boots:  # new image runs, pending
            self.slot, self.state, self.sha = "1" if self.slot == "0" else "0", "P", new_sha


def run(adapter, *args):
    adapter.start()
    p = subprocess.run([CAN_FW, adapter.path, *args], capture_output=True, text=True, timeout=60)
    adapter.stop = True
    return p.returncode, p.stdout + p.stderr


old, new = image(7), image(11)
f_new = "/tmp/can-fw-test-%d.bin" % os.getpid()
open(f_new, "wb").write(new)
try:
    a = Adapter(new[-32:].hex())
    rc, log = run(a, "sync", f_new)
    assert rc == 0 and a.frames == 0, log  # up to date: no transfer

    a = Adapter(old[-32:].hex(), drop_reply_for=1)
    rc, log = run(a, "sync", f_new)
    assert rc == 0 and a.state == "V" and a.sha == new[-32:].hex(), log
    assert a.frames == 4, log  # 3 chunks + 1 resend after the lost reply

    a = Adapter("ab" * 32, state="P")  # unknown pending image: rejected
    rc, log = run(a, "sync", f_new)
    assert rc == 1 and "rejecting" in log and a.state == "V" and a.sha == "cd" * 32, log

    a = Adapter(old[-32:].hex(), boots=False)  # new image never starts
    rc, log = run(a, "update", f_new)
    assert rc == 1 and "rolled back" in log and a.sha == old[-32:].hex(), log

    a = Adapter(old[-32:].hex(), ota=False)  # firmware without UART update
    rc, log = run(a, "info")
    assert rc == 1 and "flash it once over USB" in log, log

    a = Adapter(old[-32:].hex())
    rc, log = run(a, "info")
    assert rc == 0 and "state=U" in log and old[-32:].hex() in log, log
finally:
    os.unlink(f_new)
print("can-fw: all checks passed")
