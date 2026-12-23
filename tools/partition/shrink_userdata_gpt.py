import os, struct, sys, zlib

SS = 4096
head = bytearray(open(sys.argv[1], 'rb').read())
tail = bytearray(open(sys.argv[2], 'rb').read())
gib = int(sys.argv[3])
out = sys.argv[4]
assert len(head) == 8 * SS and len(tail) == 8 * SS

def hdr(buf, off):
    f = list(struct.unpack_from('<8sIIIIQQQQ16sQIII', buf, off))
    return f

def check(buf, hoff, eoff, name):
    f = hdr(buf, hoff)
    sig, rev, hs, crc, _, cur, alt, first, last, guid, elba, n, esz, ecrc = f
    assert sig == b'EFI PART', name
    h = bytearray(buf[hoff:hoff + hs]); h[16:20] = b'\0' * 4
    ok_h = (zlib.crc32(h) & 0xffffffff) == crc
    ok_e = (zlib.crc32(buf[eoff:eoff + n * esz]) & 0xffffffff) == ecrc
    print(f'{name}: cur {cur} alt {alt} entries@{elba} n {n} hdr_crc {ok_h} ent_crc {ok_e}')
    assert ok_h and ok_e, name
    return f

P = check(head, SS, 2 * SS, 'primary')
B = check(tail, 7 * SS, 0, 'backup ')
assert B[5] == P[6] and B[10] == P[6] - 7

def find_userdata(ents):
    for i in range(128):
        e = ents[i * 128:(i + 1) * 128]
        if e[56:128].decode('utf-16-le').rstrip('\0') == 'userdata':
            return i
    raise SystemExit('no userdata entry')

ip = find_userdata(head[2 * SS:6 * SS]); ib = find_userdata(tail[0:4 * SS])
assert ip == ib
start, end = struct.unpack_from('<QQ', head, 2 * SS + ip * 128 + 32)
new_end = start + gib * (1 << 30) // SS - 1
assert new_end < end, 'can only shrink'
print(f'userdata entry {ip + 1}: {start}-{end} ({(end - start + 1) * SS / 2**30:.1f} GiB) -> {start}-{new_end} ({gib} GiB)')
print(f'free after it: {new_end + 1}-{end} ({(end - new_end) * SS / 2**30:.2f} GiB)')

for buf, eoff in ((head, 2 * SS), (tail, 0)):
    struct.pack_into('<Q', buf, eoff + ip * 128 + 40, new_end)

def fix(buf, hoff, eoff):
    f = hdr(buf, hoff)
    hs, n, esz = f[2], f[11], f[12]
    struct.pack_into('<I', buf, hoff + 88, zlib.crc32(buf[eoff:eoff + n * esz]) & 0xffffffff)
    struct.pack_into('<I', buf, hoff + 16, 0)
    struct.pack_into('<I', buf, hoff + 16, zlib.crc32(buf[hoff:hoff + hs]) & 0xffffffff)

fix(head, SS, 2 * SS); fix(tail, 7 * SS, 0)
check(head, SS, 2 * SS, 'new primary'); check(tail, 7 * SS, 0, 'new backup ')

old_h = open(sys.argv[1], 'rb').read(); old_t = open(sys.argv[2], 'rb').read()
dh = [i for i in range(len(head)) if head[i] != old_h[i]]
dt = [i for i in range(len(tail)) if tail[i] != old_t[i]]
print('changed bytes, head:', len(dh), 'in', sorted({i // SS for i in dh}), ' footer (LBA 6-7) changed:', any(i >= 6 * SS for i in dh))
print('changed bytes, tail:', len(dt), 'in', sorted({i // SS for i in dt}))
os.makedirs(out, exist_ok=True)
open(os.path.join(out, 'gpt_head.new'), 'wb').write(head)
open(os.path.join(out, 'gpt_tail.new'), 'wb').write(tail)
print('written', out)
