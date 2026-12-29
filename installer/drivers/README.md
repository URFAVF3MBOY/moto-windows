# drivers

Driver packages (`.inf` + `.sys` + `.cat`) that `install-windows.bat` adds to the new Windows with
`dism /Add-Driver /Recurse /ForceUnsigned`. Test signing is switched on in the BCD, so test-signed drivers load.

- `MwUfs`: UFS storage (boot-start). Without it Windows can't find its own disk.
- `MwTouch`: touchscreen.
- `MwBattery`: battery level and charging.

They are not in git. `python tools/update-drivers.py` fetches the newest builds from CI; run it again after a driver
changes. It also fills `installer/drivers-manual` (Wi-Fi, SD card, GPU, CPU speed, sound, mobile data): the installer builds those in too, with
their files and settings (`setup/offline.ps1`), and its menu item 4 can take them out again.

To add drivers to an installed Windows later (USB drive on with `winmsc.sh start`, WINMOTO = W:):
```
dism /Image:W:\ /Add-Driver /Driver:drivers /Recurse /ForceUnsigned
```
