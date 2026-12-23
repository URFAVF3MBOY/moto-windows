import ctypes, os, sys
from Crypto.Cipher import DES
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_EXPAND_SZ, REG_DWORD

REG_BINARY = 3
VNC_KEY = bytes.fromhex("e84ad660c4721ae0")

def setbin(h, name, data):
    buf = ctypes.create_string_buffer(data, len(data))
    ck(off.ORSetValue(h, ctypes.c_wchar_p(name), REG_BINARY, buf, len(data)), "set " + name)

def save(hive, dst):
    if os.path.exists(dst):
        os.remove(dst)
    ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save " + dst)
    off.ORCloseHive(hive)

sys_in, sys_out, sw_in, sw_out, password, touch = sys.argv[1:7]
if touch not in ("on", "off") or not 1 <= len(password) <= 8:
    raise SystemExit("usage: ... <password, 1-8 chars> <touch on|off>")
exe = r"C:\Program Files\TightVNC\tvnserver.exe"

s = H()
ck(off.OROpenHive(ctypes.c_wchar_p(sys_in), ctypes.byref(s)), "open SYSTEM")
svc = key(s, r"ControlSet001\Services\tvnserver")
setv(svc, "Type", REG_DWORD, 0x10)
setv(svc, "Start", REG_DWORD, 2)
setv(svc, "ErrorControl", REG_DWORD, 1)
setv(svc, "ImagePath", REG_EXPAND_SZ, f'"{exe}" -service')
setv(svc, "ObjectName", REG_SZ, "LocalSystem")
setv(svc, "DisplayName", REG_SZ, "TightVNC Server")
fw = key(s, r"ControlSet001\Services\SharedAccess\Parameters\FirewallPolicy\FirewallRules")
setv(fw, "MwVnc-TCP-In", REG_SZ, "v2.10|Action=Allow|Active=TRUE|Dir=In|Protocol=6|LPort=5900|Name=TightVNC (moto-windows)|")
t = H()
ck(off.OROpenKey(s, ctypes.c_wchar_p(r"ControlSet001\Services\MwTouch"), ctypes.byref(t)), "open MwTouch")
setv(t, "Start", REG_DWORD, 0 if touch == "on" else 4)
print("SYSTEM: service tvnserver, firewall TCP 5900 in, touch", touch)
save(s, sys_out)

w = H()
ck(off.OROpenHive(ctypes.c_wchar_p(sw_in), ctypes.byref(w)), "open SOFTWARE")
v = key(w, r"TightVNC\Server")
setbin(v, "Password", DES.new(VNC_KEY, DES.MODE_ECB).encrypt(password.encode().ljust(8, b"\0")))
for name, val in (("UseVncAuthentication", 1), ("RfbPort", 5900), ("AcceptRfbConnections", 1),
                  ("LoopbackOnly", 0), ("AllowLoopback", 1), ("RemoveWallpaper", 1), ("UseControlAuthentication", 0)):
    setv(v, name, REG_DWORD, val)
p = key(w, r"Microsoft\Windows\CurrentVersion\Policies\System")
setv(p, "SoftwareSASGeneration", REG_DWORD, 1)
print("SOFTWARE: TightVNC settings, SoftwareSASGeneration 1")
save(w, sw_out)
