# drivers

Driver packages (`.inf` + `.sys` + `.cat`) that `install-windows.bat` adds to the new Windows with
`dism /Add-Driver /Recurse /ForceUnsigned`. Test signing is switched on in the BCD, so test-signed drivers load.

- `MwUfs`: UFS storage (boot-start). Without it Windows can't find its own disk.
- `MwTouch`: touchscreen.
- `MwBattery`: battery level and charging.

They are not in git. `python tools/update-drivers.py` fetches the newest builds from CI; run it again after a driver
changes. It also fills `installer/drivers-manual` with Wi-Fi, GPU, CPU speed and SD card: those need settings or
firmware files as well, so the installer leaves them alone.

To add drivers to an installed Windows later (USB drive on with `winmsc.sh start`, WINMOTO = W:):
```
dism /Image:W:\ /Add-Driver /Driver:drivers /Recurse /ForceUnsigned
```
