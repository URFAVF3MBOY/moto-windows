import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_EXPAND_SZ, REG_DWORD, REG_MULTI_SZ

def save(hive, dst):
    if os.path.exists(dst):
        os.remove(dst)
    ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save " + dst)
    off.ORCloseHive(hive)

sys_in, sys_out, sw_in, sw_out = sys.argv[1:5]
start = 4 if len(sys.argv) > 5 and sys.argv[5] == "off" else 2

s = H()
ck(off.OROpenHive(ctypes.c_wchar_p(sys_in), ctypes.byref(s)), "open SYSTEM")
k = key(s, r"ControlSet001\Services\MwUsbIo")
setv(k, "Type", REG_DWORD, 1)
setv(k, "Start", REG_DWORD, start)
setv(k, "ErrorControl", REG_DWORD, 1)
setv(k, "ImagePath", REG_EXPAND_SZ, r"\SystemRoot\System32\drivers\MwUsbIo.sys")
setv(k, "DisplayName", REG_SZ, "MwUsbIo (USB controller access for mwusbd)")
d = key(s, r"ControlSet001\Services\mwusbd")
setv(d, "Type", REG_DWORD, 0x10)
setv(d, "Start", REG_DWORD, start)
setv(d, "ErrorControl", REG_DWORD, 1)
setv(d, "ImagePath", REG_EXPAND_SZ, r'"C:\mwgpu\mwusbd.exe"')
setv(d, "ObjectName", REG_SZ, "LocalSystem")
setv(d, "DisplayName", REG_SZ, "moto-windows USB link")
setv(d, "DependOnService", REG_MULTI_SZ, ["MwUsbIo"])
a = key(s, r"ControlSet001\Services\mwagent")
setv(a, "Type", REG_DWORD, 0x10)
setv(a, "Start", REG_DWORD, start)
setv(a, "ErrorControl", REG_DWORD, 1)
setv(a, "ImagePath", REG_EXPAND_SZ, r'"C:\mwgpu\mwagent.exe"')
setv(a, "ObjectName", REG_SZ, "LocalSystem")
setv(a, "DisplayName", REG_SZ, "moto-windows agent (commands and files over the USB link)")
v = key(s, r"ControlSet001\Services\mwvnc")
setv(v, "Type", REG_DWORD, 0x10)
setv(v, "Start", REG_DWORD, start)
setv(v, "ErrorControl", REG_DWORD, 1)
setv(v, "ImagePath", REG_EXPAND_SZ, r'"C:\mwgpu\mwvnc.exe"')
setv(v, "ObjectName", REG_SZ, "LocalSystem")
setv(v, "DisplayName", REG_SZ, "moto-windows VNC server (127.0.0.1:5910, over the USB link)")
print("SYSTEM: MwUsbIo + mwusbd + mwagent + mwvnc, Start", start)
save(s, sys_out)

w = H()
ck(off.OROpenHive(ctypes.c_wchar_p(sw_in), ctypes.byref(w)), "open SOFTWARE")
setv(key(w, r"TightVNC\Server"), "AllowLoopback", REG_DWORD, 1)
print("SOFTWARE: TightVNC AllowLoopback 1")
save(w, sw_out)
