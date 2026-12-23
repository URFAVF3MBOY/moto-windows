import bisect, re, struct, sys

exe = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', exe, 0x3C)[0]
nsec = struct.unpack_from('<H', exe, pe + 6)[0]
sh = pe + 24 + struct.unpack_from('<H', exe, pe + 20)[0]
secva = [struct.unpack_from('<I', exe, sh + i * 40 + 12)[0] for i in range(nsec)]

syms = []
txt = open(sys.argv[2], encoding='utf-8', errors='replace').read()
for name, sec, off in re.findall(r"`([^`]+)`\s+flags = [^\n]*addr = ([0-9]+):([0-9]+)", txt):
    s = int(sec)
    if 1 <= s <= nsec:
        syms.append((secva[s - 1] + int(off), name))
syms.sort()
addrs = [a for a, _ in syms]

def name(rva):
    i = bisect.bisect_right(addrs, rva) - 1
    return f'{syms[i][1]}+{rva - syms[i][0]:x}' if i >= 0 else '?'

for line in open(sys.argv[3], encoding='latin1'):
    line = line.rstrip('\n')
    m = re.search(r'ntoskrnl\.exe\+([0-9a-f]+)', line)
    print(line + ('   ' + name(int(m.group(1), 16)) if m else ''))
