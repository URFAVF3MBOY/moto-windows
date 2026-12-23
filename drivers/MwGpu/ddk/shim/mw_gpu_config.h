/* SPDX-License-Identifier: MIT */
/* The build settings the DDK headers need here, so that the firmware structures match the phone's rgx.fw */
#pragma once

#define RGX_BVNC_CORE_KM_HEADER                     "cores/rgxcore_km_35.3.408.101.h"
#define RGX_BNC_CONFIG_KM_HEADER                    "configs/rgxconfig_km_35.V.408.101.h"
#define RGX_NUM_OS_SUPPORTED                        1
#define RGX_FW_HEAP_SHIFT                           25
#define RGX_HCS_DEFAULT_DEADLINE_MS                 0xFFFFFFFFU
#define RGXFW_SAFETY_WATCHDOG_PERIOD_IN_US          1000000
#define PVRSRV_HWPERF_COUNTERS_PERBLK               12
#define PVR_ANNOTATION_MAX_LEN                      63
#define PVRSRV_APPHINT_KCCB_SIZE_LOG2               7
#define PVRSRV_APPHINT_ISPSCHEDULINGLATENCYMODE     1
#define PVRSRV_APPHINT_GENERALNON4KHEAPPAGESIZE     0x4000
#define PVRSRV_APPHINT_ENABLEFWCONTEXTSWITCH        RGXFWIF_INICFG_OS_CTXSWITCH_DM_ALL
#define SUPPORT_POWMON_COMPONENT
#define SUPPORT_POWER_VALIDATION_VIA_DEBUGFS
#define SUPPORT_SOC_TIMER
#define PVRSRV_STALLED_CCB_ACTION
