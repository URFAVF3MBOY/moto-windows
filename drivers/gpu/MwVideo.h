// SPDX-License-Identifier: MIT
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
VOID     MwVideoInit(VOID);
NTSTATUS MwVideoEscape(MW_ESC_VIDEO *Data);
VOID     MwVideoStop(VOID);
#ifdef __cplusplus
}
#endif
