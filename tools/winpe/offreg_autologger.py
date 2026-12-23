import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_DWORD

REG_QWORD = 11
PROVIDERS = {
    "{2ED6006E-4729-4609-B423-3EE7BCD678EF}": 5,
    "{CDEAD503-17F5-4A3E-B7AE-DF8CC2902EB9}": 5,
    "{0BD3506A-9030-4F76-9B88-3E8FE1F7CFB6}": 5,
    "{AB0D8EF9-866D-4D39-B83F-453F3B8F6325}": 5,
    "{9580D7DD-0379-4658-9870-D5BE7D52D6DE}": 5,
    "{DAA6A96B-F3E7-4D4D-A0D6-31A350E6A445}": 5,
}

def setq(h, name, val):
    b = ctypes.c_uint64(val)
    ck(off.ORSetValue(h, ctypes.c_wchar_p(name), REG_QWORD, ctypes.byref(b), 8), "set " + name)

src, dst, mode = sys.argv[1:4]
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
s = key(hive, r"ControlSet001\Control\WMI\Autologger\MwWifiTrace")
setv(s, "Start", REG_DWORD, 1 if mode == "on" else 0)
setv(s, "Guid", REG_SZ, "{6C1D4E2A-5B3F-4F7E-9A51-2D7C0B8E4F11}")
setv(s, "FileName", REG_SZ, r"%SystemRoot%\System32\LogFiles\WMI\MwWifiTrace.etl")
setv(s, "BufferSize", REG_DWORD, 64)
setv(s, "MinimumBuffers", REG_DWORD, 16)
setv(s, "MaximumBuffers", REG_DWORD, 64)
setv(s, "MaxFileSize", REG_DWORD, 64)
setv(s, "LogFileMode", REG_DWORD, 0x2)
setv(s, "ClockType", REG_DWORD, 1)
for guid, level in PROVIDERS.items():
    p = key(hive, r"ControlSet001\Control\WMI\Autologger\MwWifiTrace" + "\\" + guid)
    setv(p, "Enabled", REG_DWORD, 1 if mode == "on" else 0)
    setv(p, "EnableLevel", REG_DWORD, level)
    setq(p, "MatchAnyKeyword", 0xFFFFFFFFFFFFFFFF)
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst, "autologger", mode)
