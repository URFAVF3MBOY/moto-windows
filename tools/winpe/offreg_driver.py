import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_EXPAND_SZ, REG_DWORD, REG_MULTI_SZ

src, dst, svc, hid, cls, desc = sys.argv[1:7]
bustype = int(sys.argv[7], 0) if len(sys.argv) > 7 else None
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
s = key(hive, rf"ControlSet001\Services\{svc}")
setv(s, "Type", REG_DWORD, 1)
setv(s, "Start", REG_DWORD, 3)
setv(s, "ErrorControl", REG_DWORD, 1)
setv(s, "ImagePath", REG_EXPAND_SZ, rf"\SystemRoot\System32\drivers\{svc}.sys")
setv(s, "DisplayName", REG_SZ, desc)
if bustype is None:
    w = key(hive, rf"ControlSet001\Services\{svc}\Parameters\Wdf")
    setv(w, "KmdfLibraryVersion", REG_SZ, "1.15")
else:
    setv(s, "Group", REG_SZ, "SCSI miniport")
    p = key(hive, rf"ControlSet001\Services\{svc}\Parameters")
    setv(p, "BusType", REG_DWORD, bustype)
d = key(hive, rf"ControlSet001\Enum\ACPI\{hid}\0")
setv(d, "Service", REG_SZ, svc)
setv(d, "ClassGUID", REG_SZ, cls)
setv(d, "DeviceDesc", REG_SZ, desc)
setv(d, "HardwareID", REG_MULTI_SZ, [rf"ACPI\{hid}", f"*{hid}"])
setv(d, "ConfigFlags", REG_DWORD, 0)
setv(d, "Mfg", REG_SZ, "moto-windows")
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst)
