import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_DWORD

src, dst = sys.argv[1:3]
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
setv(key(hive, r"ControlSet001\Control\TimeZoneInformation"), "RealTimeIsUniversal", REG_DWORD, 1)
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst)
