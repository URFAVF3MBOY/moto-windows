# wifi

WiFiCx (Wi-Fi class extension) driver for the cancunn's Wi-Fi, bound to `ACPI\MWWF0001`.

Starting point: Microsoft's WiFiCx sample client (Windows-driver-samples, `network/wlan/wificx` and
`network/netadaptercx/netvadapterlibrary`), MS-PL licensed (`LICENSE-MS-PL.txt`), kept in its original layout.
Step 1 is the sample unchanged apart from the INF (hardware id, names), to check that the WiFiCx / NetAdapterCx
path works on this Windows build. The sample's emulated hardware layer (`drivercode/wifihal.cpp`) is then replaced
by the CONNSYS bring-up and firmware commands from `MwWifiDxe/ConnsysCore.c` (see `drivers/wifi-probe`).

The project, INF and binary are renamed from the sample's `wificxsampleclientkm` to `wifi` (`km/wifi.vcxproj`,
`wifi.sys`, service `wifi`). It shows up as "MediaTek MT6631 Wi-Fi Adapter". A Windows that still has the
old `wificxsampleclientkm` package installed gets `wifi` as a new driver package; the old service is left unused.
