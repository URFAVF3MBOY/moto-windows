import ctypes, os, sys
from offreg_mwtouch import off, H, ck, setv, REG_SZ

DEVICES = {
    "MWUF0001": ("MediaTek UFS Host Controller", "MediaTek"),
    "MWTP0001": ("ILITEK ILI7807S Touch Screen", "ILITEK"),
    "MWBT0001": ("MediaTek MT6375 Battery", "MediaTek"),
    "MWSD0001": ("MediaTek SD Host Controller", "MediaTek"),
    "MWWF0001": ("MediaTek Wi-Fi 5 MT6631 Wireless LAN Card", "MediaTek"),
}
SERVICES = {
    "MwUfs": "MediaTek UFS Host Controller",
    "MwTouch": "ILITEK ILI7807S Touch Screen",
    "MwBattery": "MediaTek MT6375 Battery",
    "MwSd": "MediaTek SD Host Controller",
    "MwWifi": "MediaTek MT6631 Wireless Interface",
    "wificxsampleclientkm": "MediaTek Wi-Fi 5 MT6631 Wireless LAN Card",
    "MwWifiCx": "MediaTek Wi-Fi 5 MT6631 Wireless LAN Card",
}

def opened(hive, path):
    k = H()
    return k if off.OROpenKey(hive, ctypes.c_wchar_p(path), ctypes.byref(k)) == 0 else None

src, dst = sys.argv[1:3]
hive = H()
ck(off.OROpenHive(ctypes.c_wchar_p(src), ctypes.byref(hive)), "open hive")
for hid, (name, mfg) in DEVICES.items():
    k = opened(hive, rf"ControlSet001\Enum\ACPI\{hid}\0")
    if not k:
        continue
    setv(k, "DeviceDesc", REG_SZ, name)
    setv(k, "FriendlyName", REG_SZ, name)
    setv(k, "Mfg", REG_SZ, mfg)
    print(f"{hid}: {name}")
for svc, name in SERVICES.items():
    k = opened(hive, rf"ControlSet001\Services\{svc}")
    if not k:
        continue
    setv(k, "DisplayName", REG_SZ, name)
    print(f"service {svc}: {name}")
if os.path.exists(dst):
    os.remove(dst)
ck(off.ORSaveHive(hive, ctypes.c_wchar_p(dst), 10, 0), "save hive")
off.ORCloseHive(hive)
print("saved", dst)
