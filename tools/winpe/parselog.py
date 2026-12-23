#!/usr/bin/env python3
import struct, sys
raw = open(sys.argv[1], "rb").read()
magic, total = struct.unpack_from("<QQ", raw, 0)
if magic != 0x313030474F4C574D:
    sys.exit("no MWLOG001 header - UEFI did not run with the logging build, or the log was cleared")
cap = len(raw) - 0x1000
data = raw[0x1000:]
if total <= cap:
    text = data[:total]
else:
    p = total % cap
    text = data[p:] + data[:p]
sys.stdout.write(text.decode("ascii", "replace").replace("Fffd", "?").replace("\r", ""))
print(f"\n--- {total} bytes logged{' (wrapped)' if total > cap else ''} ---", file=sys.stderr)
