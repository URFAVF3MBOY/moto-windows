#ifndef _COSLOGGING_H_
#define _COSLOGGING_H_ 1

//
// Copyright (C) Microsoft. All rights reserved.
//
// WPP tracing configuration file shared between usermode and kernel mode.
//

#ifdef __cplusplus
extern "C" {
#endif

extern int _CosLogBugcheck (ULONG Level);
extern int _CosLogDebug (ULONG Level);
    

#define WPP_LEVEL_FLAGS_POST(LEVEL,FLAGS) \
    ,(((WPP_BIT_ ## FLAGS) == WPP_BIT_COS_TRACING_BUGCHECK) ? \
            _CosLogBugcheck(LEVEL) : \
            (((WPP_BIT_ ## FLAGS) == WPP_BIT_COS_TRACING_DEBUG) ? \
                _CosLogDebug(LEVEL) : 1))

#define WPP_RECORDER_LEVEL_FLAGS_COS_CRIT_ASSERT_EXP_FILTER(LEVEL, FLAGS, COS_CRIT_ASSERT_EXP) \
    (!(COS_CRIT_ASSERT_EXP))

#define WPP_RECORDER_LEVEL_FLAGS_COS_CRIT_ASSERT_EXP_ARGS(LEVEL, FLAGS, COS_CRIT_ASSERT_EXP) \
    WPP_CONTROL(WPP_BIT_ ## FLAGS).AutoLogContext, LEVEL, WPP_BIT_ ## FLAGS

#define WPP_LEVEL_FLAGS_COS_CRIT_ASSERT_EXP_POST(LEVEL, FLAGS, COS_CRIT_ASSERT_EXP) \
    ,((!(COS_CRIT_ASSERT_EXP)) ? _CosLogBugcheck(LEVEL) : 1)

#define WPP_RECORDER_LEVEL_FLAGS_COS_ASSERT_EXP_FILTER(LEVEL, FLAGS, COS_ASSERT_EXP) \
    (!(COS_ASSERT_EXP))

#define WPP_RECORDER_LEVEL_FLAGS_COS_ASSERT_EXP_ARGS(LEVEL, FLAGS, COS_ASSERT_EXP) \
    WPP_CONTROL(WPP_BIT_ ## FLAGS).AutoLogContext, LEVEL, WPP_BIT_ ## FLAGS

#define WPP_LEVEL_FLAGS_COS_ASSERT_EXP_POST(LEVEL, FLAGS, COS_ASSERT_EXP) \
    ,((!(COS_ASSERT_EXP)) ? _CosLogDebug(LEVEL) : 1)

#ifdef __cplusplus
}
#endif

#endif

