# Windows 11 ARM64 & UEFI on the Moto G Power 5G (2024)

Experimental port for the **Moto G Power 5G (2024) (`cancunn`, MediaTek MT6855 / Dimensity 7020)**. Windows boots
next to Android with all eight CPU cores, the display, touch, UFS storage, the microSD card, battery status and
Wi-Fi. Android stays installed and boots by default; Windows starts when Android asks for it.

> [!CAUTION]
> If you are unsure or afraid to install this, close this repository. Install at your own risk. This unfinished
> port changes the boot partition and the partition table and can leave your phone unusable. Back up your data
> first; I am not responsible for damaged devices.

- [Status](guide/status.md)
- [WOA Helper for Android](https://github.com/URFAVF3MBOY/moto-windows/releases) (Quickboot into Windows)
- [Android kernel](https://github.com/URFAVF3MBOY/mrow_cancunn)

A public Windows installation guide is not available yet.

The UEFI is a port of [Project Silicium](https://github.com/Project-Silicium/Mu-Silicium).

Maintainer: [URFAVF3MBOY](https://github.com/URFAVF3MBOY).
