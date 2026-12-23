import hashlib, os, subprocess, sys, xml.etree.ElementTree as ET

fw = sys.argv[1]
custom_boot = sys.argv[sys.argv.index("--boot") + 1] if "--boot" in sys.argv else None

def fastboot(*args):
    print("$ fastboot " + " ".join(args), flush=True)
    r = subprocess.run(["fastboot", *args], capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip()
    for line in out.splitlines()[-4:]:
        print("   " + line, flush=True)
    return r.returncode == 0 and "FAILED" not in out

def md5(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

steps = ET.parse(os.path.join(fw, "flashfile.xml")).getroot().iter("step")
for st in steps:
    op, part, fn, want = st.get("operation"), st.get("partition"), st.get("filename"), st.get("MD5")
    if op == "flash":
        path = os.path.join(fw, fn)
        if want and md5(path) != want.lower():
            sys.exit(f"MD5 mismatch for {fn} - stopping")
        if part == "boot_a" and custom_boot:
            if fastboot("flash", part, custom_boot):
                print("   custom boot image accepted", flush=True)
                continue
            print("   custom boot image refused - flashing the stock boot.img", flush=True)
        ok = fastboot("flash", part, path)
    elif op == "erase":
        ok = fastboot("erase", part)
    elif op == "getvar":
        ok = fastboot("getvar", st.get("var")) or True
    elif op == "oem":
        ok = fastboot("oem", *st.get("var").split())
    else:
        print(f"skipping unknown step {op}")
        ok = True
    if not ok:
        sys.exit(f"step failed: {op} {part or st.get('var')} - stopping here")
print("ALL STEPS OK", flush=True)
