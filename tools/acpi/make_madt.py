import struct, sys

PARK_BASE = 0x23CE00000
PARKING = False
USE_HVC = False
SECONDARIES = True

def checksum(t):
    t[9] = 0
    t[9] = (-sum(t)) & 0xFF
    assert sum(t) & 0xFF == 0

t = bytearray(open(sys.argv[1], 'rb').read())
assert t[:4] == b'APIC' and struct.unpack_from('<I', t, 4)[0] == len(t)
off, cpus = 0x2C, 0
while off < len(t):
    typ, ln = t[off], t[off + 1]
    if typ == 0x0B:
        assert ln == 0x52, ln
        uid = struct.unpack_from('<I', t, off + 8)[0]
        mpidr = struct.unpack_from('<Q', t, off + 0x44)[0]
        assert mpidr == uid << 8, (uid, hex(mpidr))
        struct.pack_into('<I', t, off + 0x0C, 1 if (uid == 0 or SECONDARIES) else 0)
        if PARKING:
            struct.pack_into('<I', t, off + 0x10, 1)
            struct.pack_into('<Q', t, off + 0x18, PARK_BASE + uid * 0x1000)
        t[off + 0x4C] = 1 if uid >= 6 else 0
        struct.pack_into('<H', t, off + 0x50, 0)
        cpus += 1
    off += ln
assert cpus == 8, cpus
checksum(t)
open(sys.argv[3], 'wb').write(t)
print(f'{sys.argv[3]}: {cpus} cores, {8 if SECONDARIES else 1} enabled' + (f', parking mailboxes at {PARK_BASE:#x}' if PARKING else ', PSCI'))

f = bytearray(open(sys.argv[2], 'rb').read())
assert f[:4] == b'FACP' and struct.unpack_from('<I', f, 4)[0] == len(f)
flags = struct.unpack_from('<H', f, 0x81)[0]
new = (flags & ~1) if PARKING else ((flags | 1 | 2) if USE_HVC else (flags | 1))
struct.pack_into('<H', f, 0x81, new)
hyp = bytes(f[268:276]) if len(f) >= 276 else b''
if hyp:
    f[268:276] = bytes(8)
checksum(f)
open(sys.argv[4], 'wb').write(f)
print(f'{sys.argv[4]}: ARM boot flags {flags:#x} -> {new:#x}, hypervisor vendor {hyp!r} -> none')
