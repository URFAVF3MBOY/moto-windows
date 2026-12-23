/* <stdbool.h> for the WDK kernel build, which has none (img_types.h includes it under MSVC). */
#pragma once
#ifndef __cplusplus
#define bool  unsigned char   /* only dllist.h helpers use it; IMG_BOOL is separate */
#define true  1
#define false 0
#endif
