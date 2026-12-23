import ctypes, os, sys
from offreg_mwtouch import off, H, ck, key, setv, REG_MULTI_SZ

src, dst = sys.argv[1:3]
manifest = sys.argv[3] if len(sys.argv) > 3 else r"C:\Windows\System32\pvr_vk.json"
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
k = H()
ck(off.OROpenKey(hive, ctypes.c_wchar_p(r"ControlSet001\Enum\ACPI\MWGP0001\0"), ctypes.byref(k)), "open GPU device")
typ = ctypes.c_uint32(); buf = ctypes.create_string_buffer(1024); n = ctypes.c_uint32(1024)
ck(off.ORGetValue(k, None, ctypes.c_wchar_p("Driver"), ctypes.byref(typ), buf, ctypes.byref(n)), "read Driver")
drv = buf.raw[:n.value].decode("utf-16-le").rstrip("\0")
c = key(hive, rf"ControlSet001\Control\Class\{drv}")
setv(c, "VulkanDriverName", REG_MULTI_SZ, [manifest])
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("VulkanDriverName", manifest, "in", drv)
