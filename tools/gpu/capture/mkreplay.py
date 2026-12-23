#!/usr/bin/env python3
import argparse
import os
import re
import struct
import sys

MAGIC, VERSION = 0x424A574D, 2
TYPE_CDM, TYPE_TDM = 1, 2
ZERO = 1
USC_SHADERS_VA = 0xE000010000

def pad8(b):
    return b + b'\0' * (-len(b) % 8)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('cap'); ap.add_argument('rgxsh'); ap.add_argument('out')
    ap.add_argument('--kick', type=int, default=0)
    ap.add_argument('--const', type=lambda x: int(x, 0))
    ap.add_argument('--out-va', type=lambda x: int(x, 0))
    ap.add_argument('--check-va', type=lambda x: int(x, 0))
    ap.add_argument('--check-len', type=lambda x: int(x, 0), default=16)
    ap.add_argument('--all-kicks', action='store_true', help='every kick in order (version 3; render jobs need it)')
    a = ap.parse_args()
    cap, rgxsh, out, kick = a.cap, a.rgxsh, a.out, a.kick
    if a.all_kicks:
        return pack_v3(a, cap, rgxsh, out)
    p = lambda n: os.path.join(cap, n)

    sh = open(rgxsh, 'rb').read()
    _ver, _nfrag, size_frag, _ntdm, _size_tdm, size_cli = struct.unpack_from('<6I', sh, 0)
    usc = sh[size_cli:size_cli + size_frag]
    assert len(usc) == size_frag, 'rgx.sh shorter than its header says'

    regions = []
    seen = set()
    for line in open(p(f'kick{kick}_in_buffers.txt')):
        m = re.match(r'va ([0-9a-f]+) len ([0-9a-f]+) pmr \S+ cpu \S+(.*)', line)
        if not m:
            continue
        va, ln = int(m.group(1), 16), int(m.group(2), 16)
        if va in seen:
            continue
        seen.add(va)
        ln = (ln + 0xFFF) & ~0xFFF
        f = p(f'kick{kick}_in_{va:010x}.bin')
        if va == USC_SHADERS_VA:
            data = usc + b'\0' * (ln - len(usc))
            assert len(data) == ln, f'rgx.sh USC part {len(usc):#x} > mapping {ln:#x}'
            regions.append((va, ln, 0, data))
        elif os.path.exists(f):
            data = open(f, 'rb').read()
            data += b'\0' * (ln - len(data))
            regions.append((va, ln, 0, data[:ln]))
        else:
            regions.append((va, ln, ZERO, b''))

    cmd = open(p(f'kick{kick}_dmcmd.bin'), 'rb').read()
    tf = p(f'kick{kick}_type.txt')
    jtype = TYPE_TDM if os.path.exists(tf) and open(tf).read().strip() == 'TDM' else TYPE_CDM
    static = b''
    if jtype == TYPE_CDM:
        static = next(open(p(f'ctx{i}_static.bin'), 'rb').read() for i in range(8) if os.path.exists(p(f'ctx{i}_static.bin')))

    check_va, expect = None, b''
    if a.check_va is not None:
        for va, ln, fl, data in regions:
            if va <= a.check_va < va + ln:
                end = open(p(f'kick{kick}_end_{va:010x}.bin'), 'rb').read()
                check_va, expect = a.check_va, end[a.check_va - va:a.check_va - va + a.check_len]
    for va, ln, fl, data in (regions if check_va is None else []):
        e = p(f'kick{kick}_end_{va:010x}.bin')
        if fl == 0 and os.path.exists(e):
            end = open(e, 'rb').read()
            if end != data[:len(end)] and b'\xfe\xca' in end[:64]:
                check_va, expect = va, end[:16]
                break
    assert check_va is not None, 'no output buffer found in the end dump'

    def find_u(val, fmt):
        hits = [(i, o) for i, (va, ln, fl, data) in enumerate(regions) if fl == 0
                for o in range(0, ln - struct.calcsize(fmt) + 1, struct.calcsize(fmt))
                if struct.unpack_from(fmt, data, o)[0] == val]
        assert len(hits) == 1, f'{val:#x} found {len(hits)} times'
        return hits[0]

    def poke(i, o, fmt, val):
        va, ln, fl, data = regions[i]
        b = bytearray(data); struct.pack_into(fmt, b, o, val)
        regions[i] = (va, ln, fl, bytes(b))
        print(f'  patched {va + o:#x} = {val:#x}')

    words = [struct.unpack_from('<I', expect, o)[0] for o in range(0, len(expect), 4)]
    if a.const is not None:
        i, o = find_u(words[0], '<I')
        poke(i, o, '<I', a.const)
        words = [a.const + n for n in range(len(words))]
    if a.out_va is not None:
        i, o = find_u(check_va, '<Q')
        poke(i, o, '<Q', a.out_va)
        old = next(r for r in regions if r[0] == check_va)
        regions.append((a.out_va, 0x1000, 0, old[3][:0x1000]))
        check_va = a.out_va
    expect = b''.join(struct.pack('<I', w) for w in words)

    blob = struct.pack('<6IQII', MAGIC, VERSION, len(regions), len(cmd), len(static), len(expect), check_va, jtype, 0)
    blob += pad8(expect) + pad8(cmd) + pad8(static)
    for va, ln, fl, data in regions:
        blob += struct.pack('<QII', va, ln, fl) + data
    open(out, 'wb').write(blob)
    total = sum(r[1] for r in regions)
    print(f'{out}: type {jtype}, {len(regions)} regions, {total // 1024} KiB GPU memory, {len(blob)} bytes; '
          f'check {check_va:#x} = {expect[:16].hex()} ({len(expect)} bytes)')
    for va, ln, fl, data in regions:
        print(f'  {va:010x} {ln:6x} {"zero" if fl & ZERO else "data"}')

def parse_log(cap):
    res, fls, hwrt = {}, [], None
    lines = open(os.path.join(cap, 'log.txt')).read().splitlines()
    for i, l in enumerate(lines):
        m = re.match(r'\s+reserve va ([0-9a-f]+) len ([0-9a-f]+) -> res ([0-9a-f]+)', l)
        if m:
            res[int(m.group(3), 16)] = (int(m.group(1), 16), int(m.group(2), 16))
        m = re.match(r'bridge 130\.(15|16) in', l)
        if m and i + 1 < len(lines) and lines[i + 1].strip().startswith('in:'):
            raw = bytes.fromhex(lines[i + 1].strip()[3:].replace(' ', ''))
            if m.group(1) == '15':
                fls.append(raw)
            else:
                hwrt = raw
    return res, fls, hwrt

def pack_v3(a, cap, rgxsh, out):
    p = lambda n: os.path.join(cap, n)
    sh = open(rgxsh, 'rb').read()
    _v, _n, size_frag, _nt, _st, size_cli = struct.unpack_from('<6I', sh, 0)
    usc = sh[size_cli:size_cli + size_frag]
    kicks = sorted(int(m.group(1)) for f in os.listdir(cap) for m in [re.match(r'kick(\d+)_type\.txt$', f)] if m)
    regions, seen = [], set()
    for k in kicks:
        for line in open(p(f'kick{k}_in_buffers.txt')):
            m = re.match(r'va ([0-9a-f]+) len ([0-9a-f]+) ', line)
            if not m:
                continue
            va, ln = int(m.group(1), 16), (int(m.group(2), 16) + 0xFFF) & ~0xFFF
            if va in seen:
                continue
            seen.add(va)
            f = p(f'kick{k}_in_{va:010x}.bin')
            if va == USC_SHADERS_VA:
                regions.append((va, ln, 0, usc + b'\0' * (ln - len(usc))))
            elif os.path.exists(f):
                d = open(f, 'rb').read()
                regions.append((va, ln, 0, (d + b'\0' * ln)[:ln]))
            else:
                regions.append((va, ln, ZERO, b''))
    last = kicks[-1]
    region = next(r for r in regions if r[0] <= a.check_va < r[0] + r[1])
    end = open(p(f'kick{last}_end_{region[0]:010x}.bin'), 'rb').read()
    expect = end[a.check_va - region[0]:a.check_va - region[0] + a.check_len]

    res, fls, hwrt = parse_log(cap)
    jobs = b''
    njobs = 0
    prev = None
    for k in kicks:
        if prev is not None:
            for line in open(p(f'kick{k}_in_buffers.txt')):
                m = re.match(r'va ([0-9a-f]+) ', line)
                if not m:
                    continue
                va = int(m.group(1), 16)
                a_, b_ = p(f'kick{prev}_in_{va:010x}.bin'), p(f'kick{k}_in_{va:010x}.bin')
                if os.path.exists(a_) and os.path.exists(b_) and open(a_, 'rb').read() != open(b_, 'rb').read():
                    d = open(b_, 'rb').read()
                    body = struct.pack('<QII', va, len(d), 0) + pad8(d)
                    jobs += struct.pack('<II', 0, len(body)) + body
                    njobs += 1
                    print(f'  upload before kick {k}: {va:010x} ({len(d):#x} bytes)')
        prev = k
        t = open(p(f'kick{k}_type.txt')).read().strip()
        if t == 'TDM':
            cmd = open(p(f'kick{k}_dmcmd.bin'), 'rb').read()
            body = struct.pack('<II', 0, len(cmd)) + pad8(cmd)
            jtype = TYPE_TDM
        elif t == 'TA3D':
            static = next(open(p(f'ctx{i}_static.bin'), 'rb').read() for i in range(8)
                          if os.path.exists(p(f'ctx{i}_static.bin')) and os.path.getsize(p(f'ctx{i}_static.bin')) == 256)
            ta, d3 = open(p(f'kick{k}_tacmd.bin'), 'rb').read(), open(p(f'kick{k}_3dcmd.bin'), 'rb').read()
            pr = open(p(f'kick{k}_prcmd.bin'), 'rb').read() if os.path.exists(p(f'kick{k}_prcmd.bin')) else b''
            body = struct.pack('<4I', len(static), len(ta), len(d3), len(pr)) + pad8(static) + pad8(ta) + pad8(d3) + pad8(pr)
            fl = {}
            for raw in fls:
                hres, _mc, glob, _chk, grow, thr, init, mx = struct.unpack_from('<QQQIIIII', raw, 0)
                va, ln = res[hres]
                fl['local' if glob else 'global'] = struct.pack('<QQIIII', va, ln, mx, init, grow, thr)
            body += fl['local'] + fl['global']
            tail, vheap, msctl, hml, hsec, hst, _fl = struct.unpack_from('<QQQQQQQ', hwrt, 0)
            u = struct.unpack_from('<14I', hwrt, 56)
            maxrts = struct.unpack_from('<H', hwrt, 112)[0]
            body += struct.pack('<6Q', tail, vheap, msctl, res[hml][0], res[hst][0], res[hsec][0])
            body += struct.pack('<15I', *u, maxrts) + b'\0' * 4
            jtype = 3
        else:
            continue
        jobs += struct.pack('<II', jtype, len(body)) + pad8(body)
        njobs += 1
        print(f'  job {k}: {t}, {len(body)} bytes')
    blob = struct.pack('<6IQ', MAGIC, 3, len(regions), njobs, len(expect), 0, a.check_va)
    blob += pad8(expect) + jobs
    for va, ln, fl_, data in regions:
        blob += struct.pack('<QII', va, ln, fl_) + data
    open(out, 'wb').write(blob)
    print(f'{out}: version 3, {njobs} steps, {len(regions)} regions, {sum(r[1] for r in regions) // 1024} KiB; '
          f'check {a.check_va:#x} = {expect[:16].hex()} ({len(expect)} bytes)')

if __name__ == '__main__':
    main()
