import bisect, re, struct, subprocess, sys

exe_path, pub_path = sys.argv[1], sys.argv[2]
exe = open(exe_path, 'rb').read()
pe = struct.unpack_from('<I', exe, 0x3C)[0]
nsec = struct.unpack_from('<H', exe, pe + 6)[0]
base = struct.unpack_from('<Q', exe, pe + 24 + 24)[0]
sh = pe + 24 + struct.unpack_from('<H', exe, pe + 20)[0]
secva = [struct.unpack_from('<I', exe, sh + i * 40 + 12)[0] for i in range(nsec)]
syms = []
for name, sec, off in re.findall(r"`([^`]+)`\s+flags = [^\n]*addr = ([0-9]+):([0-9]+)",
                                 open(pub_path, encoding='utf-8', errors='replace').read()):
    s = int(sec)
    if 1 <= s <= nsec:
        syms.append((secva[s - 1] + int(off), name))
syms.sort()
addrs = [a for a, _ in syms]
by_name = {n: a for a, n in syms}

def name(rva):
    i = bisect.bisect_right(addrs, rva) - 1
    return f'{syms[i][1]}+{rva - syms[i][0]:x}' if i >= 0 else '?'

wsl_exe = '/mnt/' + exe_path[0].lower() + exe_path[2:].replace('\\', '/')
for sym in sys.argv[3:]:
    rva = by_name[sym]
    nxt = addrs[bisect.bisect_right(addrs, rva)]
    end = min(nxt, rva + 0x600)
    out = subprocess.run(['wsl', 'llvm-objdump', '-d', '--no-show-raw-insn',
                          f'--start-address={base + rva:#x}', f'--stop-address={base + end:#x}', wsl_exe],
                         capture_output=True, text=True).stdout
    print(f'===== {sym} (rva {rva:#x})')
    for line in out.splitlines():
        m = re.match(r'\s*([0-9a-f]+):\s+(.*)', line)
        if not m:
            continue
        ins = m.group(2)
        t = re.search(r'0x([0-9a-f]{9,})', ins)
        if t:
            ins += '   ; ' + name(int(t.group(1), 16) - base)
        print(f'  {int(m.group(1), 16) - base - rva:4x}: {ins}')
