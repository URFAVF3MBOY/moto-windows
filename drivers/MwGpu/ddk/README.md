# DDK headers

Headers from Imagination's PowerVR Rogue/Volcanic DDK 1.15 (`m1.15RTM26133109`, as shipped in
MediaTek's MT6855 kernel source), dual-licensed MIT / GPLv2 as stated at the top of each file. Only the ones
`GpuFw.c` needs are here, in the DDK's own folder layout. `include/config_kernel_user_mt6855.h` is MediaTek's
build config for this GPU, so the firmware interface structures come out the same as in Android's driver.

One change: `tools/gpu/fix-ddk-align.py` moved each `} UNCACHED_ALIGN NAME;` / `} RGXFW_ALIGN NAME;` to
`typedef struct UNCACHED_ALIGN { ... } NAME;`. MSVC ignores `__declspec(align(8))` after a struct body, so without
this some structures (OSINIT among them) come out smaller than in the firmware, and the firmware halts in its
alignment check at boot.

`shim/` is ours: `msvc_types.h` (the DDK expects it for MSVC builds) and `km/stdbool.h` for the WDK kernel build.
