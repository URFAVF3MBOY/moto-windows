import ctypes, os, sys
from ctypes import wintypes as W

REG_SZ, REG_EXPAND_SZ, REG_DWORD, REG_MULTI_SZ = 1, 2, 4, 7
off = ctypes.WinDLL("offreg.dll")
H = ctypes.c_void_p

def ck(rc, what):
    if rc != 0:
        raise OSError(rc, what)

def key(root, path):
    h = root
    for part in path.split("\\"):
        n = H()
        ck(off.ORCreateKey(h, ctypes.c_wchar_p(part), None, 0, None, ctypes.byref(n), None), "create " + path)
        h = n
    return h

def setv(h, name, typ, val):
    if typ == REG_DWORD:
        b = ctypes.c_uint32(val); data, n = ctypes.byref(b), 4
    else:
        s = ("\0".join(val) + "\0\0") if typ == REG_MULTI_SZ else (val + "\0")
        buf = ctypes.create_unicode_buffer(s, len(s)); data, n = buf, len(s) * 2
    ck(off.ORSetValue(h, ctypes.c_wchar_p(name), typ, data, n), "set " + name)

def main(src, dst):
    hive = H()
    ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
    svc = key(hive, r"ControlSet001\Services\MwTouch")
    setv(svc, "Type", REG_DWORD, 1)
    setv(svc, "Start", REG_DWORD, 0)
    setv(svc, "Group", REG_SZ, "Boot Bus Extender")
    setv(svc, "ErrorControl", REG_DWORD, 1)
    setv(svc, "ImagePath", REG_EXPAND_SZ, r"\SystemRoot\System32\drivers\MwTouch.sys")
    setv(svc, "DisplayName", REG_SZ, "MwTouch")
    wdf = key(hive, r"ControlSet001\Services\MwTouch\Parameters\Wdf")
    setv(wdf, "KmdfLibraryVersion", REG_SZ, "1.15")
    dev = key(hive, r"ControlSet001\Enum\ACPI\MWTP0001\0")
    setv(dev, "Service", REG_SZ, "MwTouch")
    setv(dev, "UpperFilters", REG_MULTI_SZ, ["mshidkmdf"])
    setv(dev, "ClassGUID", REG_SZ, "{745a17a0-74d3-11d0-b6fe-00a0c90f57da}")
    setv(dev, "Class", REG_SZ, "HIDClass")
    setv(dev, "DeviceDesc", REG_SZ, "ILITEK ILI7807S touch screen (cancunn)")
    setv(dev, "HardwareID", REG_MULTI_SZ, [r"ACPI\MWTP0001", "*MWTP0001"])
    setv(dev, "ConfigFlags", REG_DWORD, 0)
    setv(dev, "Mfg", REG_SZ, "moto-windows")
    us = key(hive, r"ControlSet001\Services\MwUfs")
    setv(us, "Type", REG_DWORD, 1)
    setv(us, "Start", REG_DWORD, 4 if os.environ.get("MWNOUFS") == "1" else 0)
    setv(us, "ErrorControl", REG_DWORD, 1)
    setv(us, "Group", REG_SZ, "SCSI miniport")
    setv(us, "ImagePath", REG_EXPAND_SZ, r"\SystemRoot\System32\drivers\MwUfs.sys")
    setv(us, "DisplayName", REG_SZ, "MwUfs")
    up = key(hive, r"ControlSet001\Services\MwUfs\Parameters")
    setv(up, "BusType", REG_DWORD, 0x13)
    ufs = key(hive, r"ControlSet001\Enum\ACPI\MWUF0001\0")
    setv(ufs, "Service", REG_SZ, "MwUfs")
    setv(ufs, "ClassGUID", REG_SZ, "{4d36e97b-e325-11ce-bfc1-08002be10318}")
    setv(ufs, "Class", REG_SZ, "SCSIAdapter")
    setv(ufs, "DeviceDesc", REG_SZ, "UFS host controller (cancunn)")
    setv(ufs, "HardwareID", REG_MULTI_SZ, [r"ACPI\MWUF0001", "*MWUF0001"])
    setv(ufs, "ConfigFlags", REG_DWORD, 0)
    setv(ufs, "Mfg", REG_SZ, "moto-windows")
    mm = key(hive, r"ControlSet001\Services\mountmgr")
    setv(mm, "NoAutoMount", REG_DWORD, 1)
    for svc_name in ("mshidkmdf",):
        v = H()
        rc = off.OROpenKey(hive, ctypes.c_wchar_p("ControlSet001\\Services\\" + svc_name), ctypes.byref(v))
        print(svc_name, "service present:", rc == 0)
    if os.environ.get("MWINFO") == "1":
        st = key(hive, "Setup")
        buf = ctypes.create_unicode_buffer(512); n = ctypes.c_uint32(1024); t = ctypes.c_uint32()
        off.ORGetValue(st, None, ctypes.c_wchar_p("CmdLine"), ctypes.byref(t), buf, ctypes.byref(n))
        print("Setup CmdLine was:", buf.value)
        setv(st, "CmdLine", REG_SZ, r"cmd.exe /k X:\mwinfo.cmd")
    if os.path.exists(dst):
        os.remove(dst)
    ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
    off.ORCloseHive(hive)
    print("saved", dst)

if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
