import struct, sys
d = open(sys.argv[1], "rb").read()
if d[:8] != b"MWTPDBG1":
    sys.exit("no breadcrumbs: MwTouch.sys never ran (DriverEntry not reached)")
names = "Boots Stage AddStatus PrepStatus D0Status VhfStatus Isr IsrOther Timer TimerHit SpiTimeout BadAck NotFinger Reports EintSta EintMask EintDom LastAck".split()
v = struct.unpack_from("<2I4i12I", d, 8)
for n, x in zip(names, v):
    print(f"{n:10} {x & 0xFFFFFFFF:#010x} ({x})")
off = 8 + 4 * len(names)
print("LastRx    ", d[off:off + 24].hex(" "))
for n, x in zip("GetFeat LastIoctl Ioctls ReadReq RptDesc Dropped LastIoctlSt".split(), struct.unpack_from("<6Ii", d, off + 24)):
    print(f"{n:10} {x & 0xFFFFFFFF:#010x} ({x})")

NAMES = {0x00: "CAP", 0x08: "VER", 0x20: "IS", 0x24: "IE", 0x30: "HCS", 0x34: "HCE", 0x50: "UTRLBA", 0x58: "UTRLRSR"}
u = d[0x200:]
magic, ticks, nev, _ = struct.unpack_from("<4I", u, 0)
if magic == 0x44534655:
    first = struct.unpack_from("<24I", u, 16)
    last = struct.unpack_from("<24I", u, 16 + 96)
    print(f"\nUFS trace: {ticks} ticks (8 ms), {nev} changes")
    for i in range(24):
        if first[i] or last[i]:
            print(f"  {i*4:02x} {NAMES.get(i*4, ''):8} first {first[i]:08x}  last {last[i]:08x}")
    for k in range(min(nev, 48)):
        t, hce, hcs, is_ = struct.unpack_from("<4I", u, 16 + 192 + k * 16)
        print(f"  tick {t:5}  HCE {hce:08x}  HCS {hcs:08x}  IS {is_:08x}")
else:
    print("\nno UFS trace")

p = d[0x1000:0x2000]
if len(p) >= 0x800 and struct.unpack_from("<I", p, 0)[0] == 0x32534655:
    print(f"\nUFS snapshot at tick {struct.unpack_from('<I', p, 4)[0]}")
    regs = struct.unpack_from("<64I", p, 0x100)
    for o in range(0, 0x100, 0x10):
        print(f"  {o:02x}: " + " ".join(f"{regs[(o + k) // 4]:08x}" for k in range(0, 16, 4)))
    for i in range(32):
        td = struct.unpack_from("<8I", p, 0x200 + i * 32)
        if any(td):
            print(f"  UTRD {i:2}: dw0 {td[0]:08x} OCS {td[2] & 0xFF:02x}  ucd {td[5]:08x}{td[4]:08x}  dw6 {td[6]:08x} dw7 {td[7]:08x}")
    for i in range(8):
        r = p[0x600 + i * 64: 0x600 + i * 64 + 64]
        if any(r):
            print(f"  slot {i} cmd  {r[32:64].hex(' ')}")
            print(f"  slot {i} resp {r[:32].hex(' ')}")

g = d[0x800:0x840]
if struct.unpack_from("<I", g, 0)[0] == 0x54434947:
    v = struct.unpack_from("<16I", g, 0)
    print(f"\nGIC INTID 425: samples {v[1]}  pending {v[2]}  active {v[3]}  doorbell busy {v[4]} (last {v[5]:08x})  IS {v[6]:08x}")
    cfg = (v[9] >> ((425 % 16) * 2)) & 3
    print(f"  enabled {1 if v[8] else 0}  cfg {'edge' if cfg & 2 else 'level'}  group1 {1 if v[10] else 0}  prio {v[11]:02x}  route {v[13]:08x}{v[12]:08x}  GICD_CTLR {v[14]:08x}  TYPER {v[15]:08x}")
