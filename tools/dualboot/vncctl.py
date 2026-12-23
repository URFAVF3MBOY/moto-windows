import os, socket, struct, sys, time, zlib
from Crypto.Cipher import DES

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
KEYS = {"return": 0xff0d, "enter": 0xff0d, "tab": 0xff09, "escape": 0xff1b, "esc": 0xff1b, "backspace": 0xff08,
        "delete": 0xffff, "home": 0xff50, "left": 0xff51, "up": 0xff52, "right": 0xff53, "down": 0xff54,
        "pageup": 0xff55, "pagedown": 0xff56, "end": 0xff57, "shift": 0xffe1, "ctrl": 0xffe3, "alt": 0xffe9,
        "win": 0xffeb, "space": 0x20, **{f"f{i}": 0xffbd + i for i in range(1, 13)}}

def rev(b):
    return int(f"{b:08b}"[::-1], 2)

class Vnc:
    def __init__(self, host, password, port=5900):
        self.s = socket.create_connection((host, port), timeout=60)
        ver = self.recv(12)
        if not ver.startswith(b"RFB "):
            raise OSError("not a VNC server")
        self.s.sendall(b"RFB 003.008\n")
        types = self.recv(self.recv(1)[0])
        if 2 not in types:
            raise OSError(f"no VNC authentication offered: {list(types)}")
        self.s.sendall(b"\x02")
        key = bytes(rev(c) for c in password.encode()[:8].ljust(8, b"\0"))
        self.s.sendall(DES.new(key, DES.MODE_ECB).encrypt(self.recv(16)))
        if struct.unpack(">I", self.recv(4))[0] != 0:
            raise OSError("VNC password refused")
        self.s.sendall(b"\x01")
        self.w, self.h = struct.unpack(">HH", self.recv(4))
        self.recv(16)
        self.recv(struct.unpack(">I", self.recv(4))[0])
        self.s.sendall(struct.pack(">BxH", 2, 2) + struct.pack(">ii", 6, 0))
        self.z = zlib.decompressobj()
        self.fb = bytearray(self.w * self.h * 4)

    def recv(self, n):
        b = bytearray()
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise OSError("connection closed")
            b += c
        return bytes(b)

    def key(self, sym, down):
        self.s.sendall(struct.pack(">BBxxI", 4, 1 if down else 0, sym))

    def combo(self, name, n=1):
        parts = [KEYS.get(p, ord(p) if len(p) == 1 else None) for p in name.lower().split("+")]
        if None in parts:
            raise SystemExit("unknown key " + name)
        for _ in range(n):
            for p in parts:
                self.key(p, True)
            for p in reversed(parts):
                self.key(p, False)
            time.sleep(0.05)

    def type(self, text):
        for ch in text:
            sym = 0xff0d if ch == "\n" else ord(ch)
            self.key(sym, True)
            self.key(sym, False)
            time.sleep(0.01)

    def click(self, x, y, button=1):
        self.s.sendall(struct.pack(">BBHH", 5, 0, x, y))
        self.s.sendall(struct.pack(">BBHH", 5, button, x, y))
        time.sleep(0.05)
        self.s.sendall(struct.pack(">BBHH", 5, 0, x, y))

    def shot(self, path):
        self.s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, self.w, self.h))
        while True:
            t = self.recv(1)[0]
            if t == 0:
                break
            if t == 2:
                continue
            if t == 3:
                self.recv(3)
                self.recv(struct.unpack(">I", self.recv(4))[0])
                continue
            raise OSError(f"unexpected message {t}")
        self.recv(1)
        for _ in range(struct.unpack(">H", self.recv(2))[0]):
            x, y, w, h, enc = struct.unpack(">HHHHi", self.recv(12))
            if enc == 0:
                data = self.recv(w * h * 4)
            elif enc == 6:
                data = self.z.decompress(self.recv(struct.unpack(">I", self.recv(4))[0]))
            elif enc == -223:
                self.w, self.h = w, h
                self.fb = bytearray(w * h * 4)
                continue
            else:
                raise OSError(f"unexpected encoding {enc}")
            for r in range(h):
                o = ((y + r) * self.w + x) * 4
                self.fb[o:o + w * 4] = data[r * w * 4:(r + 1) * w * 4]
        from PIL import Image
        Image.frombytes("RGB", (self.w, self.h), bytes(self.fb), "raw", "BGRX").save(path)
        print(f"{path}: {self.w}x{self.h}")

def main(args):
    lines = open(os.path.join(ROOT, "notes", "vnc.txt")).read().split()
    host = os.environ.get("VNC_HOST") or lines[1]
    v = Vnc(host, lines[0], int(os.environ.get("VNC_PORT", "5900")))
    i = 0
    while i < len(args):
        cmd = args[i]
        if cmd == "shot":
            v.shot(args[i + 1]); i += 2
        elif cmd == "run":
            v.combo("win+r"); time.sleep(1.5); v.type(args[i + 1]); time.sleep(0.3); v.combo("return"); i += 2
        elif cmd == "type":
            v.type(args[i + 1]); i += 2
        elif cmd == "key":
            n = int(args[i + 2]) if i + 2 < len(args) and args[i + 2].isdigit() else 1
            v.combo(args[i + 1], n); i += 3 if n > 1 or (i + 2 < len(args) and args[i + 2].isdigit()) else 2
        elif cmd == "click":
            v.click(int(args[i + 1]), int(args[i + 2])); i += 3
        elif cmd == "sleep":
            time.sleep(float(args[i + 1])); i += 2
        else:
            raise SystemExit("unknown command " + cmd)

if __name__ == "__main__":
    main(sys.argv[1:])
