import os, re, socket, struct, sys

HOST, PORT = "127.0.0.1", int(os.environ.get("MWSH_PORT", "5902"))

def conn(line):
    s = socket.create_connection((HOST, PORT), timeout=600)
    s.sendall(line.encode() + b"\n")
    return s

def recv_all(s):
    out = bytearray()
    while True:
        c = s.recv(65536)
        if not c:
            return bytes(out)
        out += c

def recv_n(s, n):
    out = bytearray()
    while len(out) < n:
        c = s.recv(min(65536, n - len(out)))
        if not c:
            raise OSError("connection closed")
        out += c
    return bytes(out)

def run(cmd):
    s = conn("EXEC " + cmd)
    tail = b""
    while True:
        c = s.recv(65536)
        if not c:
            break
        sys.stdout.buffer.write(c)
        sys.stdout.flush()
        tail = (tail + c)[-64:]
    m = re.search(rb"\[exit (-?\d+)\]\s*$", tail)
    return int(m.group(1)) if m else 1

def urun(cmd):
    print(recv_all(conn("UEXEC " + cmd)).decode(errors="replace").strip())

def pull(remote, local=None):
    s = conn("GET " + remote)
    size = struct.unpack("<Q", recv_n(s, 8))[0]
    if size == 0xFFFFFFFFFFFFFFFF:
        raise SystemExit("cannot read " + remote)
    local = local or os.path.basename(remote.replace("\\", "/"))
    with open(local, "wb") as f:
        f.write(recv_n(s, size))
    print(f"{remote} -> {local} ({size} bytes)")

def push(local, remote):
    data = open(local, "rb").read()
    s = conn(f"PUT {remote} {len(data)}")
    s.sendall(data)
    r = recv_all(s).decode(errors="replace").strip()
    print(f"{local} -> {remote}: {r}")
    if r != "OK":
        raise SystemExit(1)

if __name__ == "__main__":
    a = sys.argv[1:]
    if not a:
        raise SystemExit(__doc__ if __doc__ else "usage: mwsh.py run|urun|pull|push ...")
    if a[0] == "run":
        sys.exit(run(" ".join(a[1:])))
    elif a[0] == "urun":
        urun(" ".join(a[1:]))
    elif a[0] == "pull":
        pull(*a[1:3])
    elif a[0] == "push":
        push(a[1], a[2])
    else:
        raise SystemExit("unknown command " + a[0])
