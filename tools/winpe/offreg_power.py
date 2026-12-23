import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_DWORD

src, dst, spec = sys.argv[1:4]
BALANCED = "381b4222-f694-41f0-9685-ff5bb260df2e"
PROC = "54533251-82be-4824-96c1-47b60b740d00"
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
for item in spec.split(","):
    guid, val = item.split("=")
    k = key(hive, rf"ControlSet001\Control\Power\User\PowerSchemes\{BALANCED}\{PROC}\{guid}")
    setv(k, "ACSettingIndex", REG_DWORD, int(val, 0))
    setv(k, "DCSettingIndex", REG_DWORD, int(val, 0))
    print(f"Balanced {guid} = {int(val, 0)} (AC and DC)")
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst)
