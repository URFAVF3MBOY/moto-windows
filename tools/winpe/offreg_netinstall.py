import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ

def delete_tree(root, path):
    h = H()
    if off.OROpenKey(root, ctypes.c_wchar_p(path), ctypes.byref(h)) != 0:
        return False
    while True:
        name = ctypes.create_unicode_buffer(256)
        n = ctypes.c_uint32(256)
        if off.OREnumKey(h, 0, name, ctypes.byref(n), None, None, None) != 0:
            break
        delete_tree(root, path + "\\" + name.value)
    off.ORCloseKey(h)
    ck(off.ORDeleteKey(root, ctypes.c_wchar_p(path)), "delete " + path)
    return True

def save(hive, dst):
    if os.path.exists(dst):
        os.remove(dst)
    ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save " + dst)
    off.ORCloseHive(hive)

sys_in, sys_out, sw_in, sw_out, hid, name, inf, log = sys.argv[1:9]
s = H()
ck(off.OROpenHive(ctypes.c_wchar_p(sys_in), ctypes.byref(s)), "open SYSTEM")
print("removed old device instance" if delete_tree(s, rf"ControlSet001\Enum\ACPI\{hid}") else "no old device instance")
save(s, sys_out)
w = H()
ck(off.OROpenHive(ctypes.c_wchar_p(sw_in), ctypes.byref(w)), "open SOFTWARE")
r = key(w, r"Microsoft\Windows\CurrentVersion\RunOnce")
d = os.path.dirname(inf.replace('/', '\\'))
cmd = (rf'cmd /c (for %c in ("{d}\*.cer") do certutil -addstore -f Root "%c" & certutil -addstore -f TrustedPublisher "%c")'
       rf' > "{log}" 2>&1 & pnputil /add-driver "{inf}" /install >> "{log}" 2>&1')
setv(r, name, REG_SZ, cmd)
print("RunOnce:", cmd)
save(w, sw_out)
