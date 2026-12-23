import re, sys

TRAIL = re.compile(r"\}\s*(UNCACHED_ALIGN|RGXFW_ALIGN_DCACHEL|RGXFW_ALIGN)\s+(\w+)\s*;")

def fix(text):
    out, n, pos = text, 0, 0
    while True:
        m = TRAIL.search(out, pos)
        if not m:
            return out, n
        pos = m.end()
        depth, i = 0, m.start()
        while i >= 0:
            if out[i] == "}": depth += 1
            elif out[i] == "{":
                depth -= 1
                if depth == 0: break
            i -= 1
        head = out.rfind("typedef", 0, i)
        kw = re.compile(r"typedef\s+(struct|union)\b").match(out, head)
        if head < 0 or not kw or out[kw.end():i].count(";"):
            continue
        macro = m.group(1)
        pos = 0
        out = (out[:kw.end()] + " " + macro + out[kw.end():m.start()] + "} " + m.group(2) + ";" + out[m.end():])
        n += 1

for path in sys.argv[1:]:
    src = open(path, newline="").read()
    new, n = fix(src)
    if n:
        open(path, "w", newline="").write(new)
    print(f"{path}: {n}")
