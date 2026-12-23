import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_SZ, REG_DWORD

REG_QWORD = 11
DXGKRNL = "{802EC45A-1E99-4B83-9920-87C98277BA9D}"

def setq(h, name, val):
    b = ctypes.c_uint64(val)
    ck(off.ORSetValue(h, ctypes.c_wchar_p(name), REG_QWORD, ctypes.byref(b), 8), "set " + name)

src, dst, mode = sys.argv[1:4]
on = mode in ("on", "pe")
pe = mode == "pe"
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
setv(key(hive, r"ControlSet001\Services\MwGpuKmd"), "Start", REG_DWORD, 3 if on else 4)
setv(key(hive, r"ControlSet001\Control\GraphicsDrivers"), "DisableAutoAcpiPostDeivce", REG_DWORD, 1)
s = key(hive, r"ControlSet001\Control\WMI\Autologger\MwGpuTrace")
setv(s, "Start", REG_DWORD, 1 if on else 0)
setv(s, "Guid", REG_SZ, "{6C1D4E2A-5B3F-4F7E-9A51-2D7C0B8E4F12}")
setv(s, "FileName", REG_SZ, r"X:\MwGpuTrace.etl" if pe else r"%SystemRoot%\System32\LogFiles\WMI\MwGpuTrace.etl")
setv(s, "BufferSize", REG_DWORD, 64)
setv(s, "MinimumBuffers", REG_DWORD, 16)
setv(s, "MaximumBuffers", REG_DWORD, 64)
setv(s, "MaxFileSize", REG_DWORD, 16 if pe else 64)
setv(s, "LogFileMode", REG_DWORD, 0x1 if pe else 0x2)
setv(s, "FlushTimer", REG_DWORD, 1)
setv(s, "ClockType", REG_DWORD, 1)
p = key(hive, r"ControlSet001\Control\WMI\Autologger\MwGpuTrace" + "\\" + DXGKRNL)
setv(p, "Enabled", REG_DWORD, 1 if on else 0)
setv(p, "EnableLevel", REG_DWORD, 5)
setq(p, "MatchAnyKeyword", 0xFFFFFFFFFFFFFFFF)
if pe:
    setv(key(hive, "Setup"), "CmdLine", REG_SZ, r"cmd.exe /c X:\mwgpu.cmd")
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst, "gputrace", mode)
