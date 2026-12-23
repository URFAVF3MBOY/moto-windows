import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_DWORD, REG_MULTI_SZ

src, dst = sys.argv[1], sys.argv[2]
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
ufs = key(hive, r"ControlSet001\Enum\ACPI\MWUF0001\0")
setv(ufs, "Service", REG_SZ, "MwUfs")
setv(ufs, "ClassGUID", REG_SZ, "{4d36e97b-e325-11ce-bfc1-08002be10318}")
setv(ufs, "Class", REG_SZ, "SCSIAdapter")
setv(ufs, "DeviceDesc", REG_SZ, "UFS host controller (cancunn)")
setv(ufs, "HardwareID", REG_MULTI_SZ, [r"ACPI\MWUF0001", "*MWUF0001"])
setv(ufs, "ConfigFlags", REG_DWORD, 0)
setv(ufs, "Mfg", REG_SZ, "moto-windows")
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst)
