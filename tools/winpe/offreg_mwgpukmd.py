import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_DWORD

src, dst, what = sys.argv[1:4]
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
setv(key(hive, r"ControlSet001\Services\MwGpuKmd"), "Start", REG_DWORD, 4 if what == "off" else 3)
setv(key(hive, r"ControlSet001\Control\GraphicsDrivers"), "DisableAutoAcpiPostDeivce", REG_DWORD, 1)
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("MwGpuKmd", what)
