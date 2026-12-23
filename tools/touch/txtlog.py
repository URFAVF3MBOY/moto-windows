import struct, sys
d = open(sys.argv[1], "rb").read()
if d[:8] != b"MWTXT001":
    sys.exit("no text capture")
n = struct.unpack_from("<I", d, 8)[0]
t = d[16:16 + n]
if t[:2] in (b"\xff\xfe",):
    t = t.decode("utf-16-le", "replace")
else:
    t = t.decode("utf-8", "replace")
sys.stdout.write(t.replace("\r", ""))
