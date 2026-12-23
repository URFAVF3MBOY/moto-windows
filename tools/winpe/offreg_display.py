import ctypes, os, struct, sys, time
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_EXPAND_SZ, REG_DWORD, REG_MULTI_SZ

DISPLAY = "{4d36e968-e325-11ce-bfc1-08002be10318}"
src, dst, svc, hid, desc = sys.argv[1:6]
umd = sys.argv[6] if len(sys.argv) > 6 else "MwGpuUmd.dll"
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")

def exists(path):
    k = H()
    return off.OROpenKey(hive, ctypes.c_wchar_p(path), ctypes.byref(k)) == 0

def getsz(path, name):
    k = H()
    if off.OROpenKey(hive, ctypes.c_wchar_p(path), ctypes.byref(k)) != 0:
        return None
    typ = ctypes.c_uint32(); buf = ctypes.create_string_buffer(1024); n = ctypes.c_uint32(1024)
    if off.ORGetValue(k, None, ctypes.c_wchar_p(name), ctypes.byref(typ), buf, ctypes.byref(n)) != 0:
        return None
    return buf.raw[:n.value].decode("utf-16-le").rstrip("\0")

inst = rf"ControlSet001\Enum\ACPI\{hid}\0"
drv = getsz(inst, "Driver")
if not drv or not drv.lower().startswith(DISPLAY):
    idx = next(i for i in range(10000) if not exists(rf"ControlSet001\Control\Class\{DISPLAY}\{i:04d}"))
    drv = rf"{DISPLAY}\{idx:04d}"
print("driver key", drv)

s = key(hive, rf"ControlSet001\Services\{svc}")
setv(s, "Type", REG_DWORD, 1)
setv(s, "Start", REG_DWORD, 3)
setv(s, "ErrorControl", REG_DWORD, 0)
setv(s, "Group", REG_SZ, "Video")
setv(s, "ImagePath", REG_EXPAND_SZ, rf"\SystemRoot\System32\drivers\{svc}.sys")
setv(s, "DisplayName", REG_SZ, desc)

c = key(hive, rf"ControlSet001\Control\Class\{drv}")
setv(c, "DriverDesc", REG_SZ, desc)
setv(c, "ProviderName", REG_SZ, "moto-windows")
setv(c, "DriverVersion", REG_SZ, "1.0.0.0")
setv(c, "DriverDate", REG_SZ, time.strftime("%m-%d-%Y", time.gmtime()))
setv(c, "MatchingDeviceId", REG_SZ, rf"acpi\{hid.lower()}")
setv(c, "FeatureScore", REG_DWORD, 0xFB)
setv(c, "UserModeDriverName", REG_MULTI_SZ, [umd] * 4)
setv(c, "InstalledDisplayDrivers", REG_MULTI_SZ, [umd.rsplit(".", 1)[0]] * 4)
setv(c, "VgaCompatible", REG_DWORD, 0)

d = key(hive, inst)
setv(d, "Service", REG_SZ, svc)
setv(d, "ClassGUID", REG_SZ, DISPLAY)
setv(d, "Class", REG_SZ, "Display")
setv(d, "Driver", REG_SZ, drv)
setv(d, "DeviceDesc", REG_SZ, desc)
setv(d, "HardwareID", REG_MULTI_SZ, [rf"ACPI\{hid}", f"*{hid}"])
setv(d, "ConfigFlags", REG_DWORD, 0)
setv(d, "Mfg", REG_SZ, "moto-windows")
setv(d, "LocationInformation", REG_SZ, "MediaTek MT6855 SoC")

def setprop(guid, pid, devtype, data):
    k = key(hive, rf"{inst}\Properties\{guid}\{pid:04X}")
    ck(off.ORSetValue(k, None, 0xFFFF0000 | devtype, data, len(data)), f"property {guid} {pid}")

def propsz(v):
    return (v + "\0").encode("utf-16-le")

DRV = "{a8b865dd-2e3d-4094-ad97-e593a70c75d6}"
filetime = (int(time.time()) // 86400 * 86400 + 11644473600) * 10000000
setprop(DRV, 2, 0x10, struct.pack("<Q", filetime))
setprop(DRV, 3, 0x12, propsz("1.0.0.0"))
setprop(DRV, 4, 0x12, propsz(desc))
setprop(DRV, 9, 0x12, propsz("moto-windows"))
setv(key(hive, r"ControlSet001\Control\GraphicsDrivers"), "DisableAutoAcpiPostDeivce", REG_DWORD, 1)
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst)
