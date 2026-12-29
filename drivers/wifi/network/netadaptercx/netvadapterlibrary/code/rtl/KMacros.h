// Copyright (C) Microsoft Corporation. All rights reserved.

#pragma once

#include <wil/common.h>

#ifdef _KERNEL_MODE

namespace std { typedef decltype(__nullptr) nullptr_t; }
using ::std::nullptr_t;

#undef offsetof
#define offsetof(s,m) __builtin_offsetof(s,m)

#endif

#define BEGIN_MACRO do {
#define END_MACRO } while (0)

#ifdef _KERNEL_MODE
#define CODE_SEG(segment) __declspec(code_seg(segment))
#else
#define CODE_SEG(segment)
#endif

#ifndef KRTL_PAGE_SEGMENT
#  define KRTL_PAGE_SEGMENT "PAGE"
#endif
#ifndef KRTL_INIT_SEGMENT
#  define KRTL_INIT_SEGMENT "INIT"
#endif
#ifndef KRTL_NONPAGED_SEGMENT
#  define KRTL_NONPAGED_SEGMENT ".text"
#endif

#define PAGED CODE_SEG(KRTL_PAGE_SEGMENT) _IRQL_always_function_max_(PASSIVE_LEVEL)

#define PAGEDX CODE_SEG(KRTL_PAGE_SEGMENT)

#define INITCODE CODE_SEG(KRTL_INIT_SEGMENT)

#define NONPAGED CODE_SEG(KRTL_NONPAGED_SEGMENT) _IRQL_requires_max_(DISPATCH_LEVEL)

#define NONPAGEDX CODE_SEG(KRTL_NONPAGED_SEGMENT)

#ifndef _KERNEL_MODE

#ifndef PAGED_CODE
#define PAGED_CODE() (void)0
#endif

#endif

#define KRTL_CLASS CODE_SEG(KRTL_PAGE_SEGMENT) __declspec(empty_bases)

#define KRTL_CLASS_DPC_ALLOC __declspec(empty_bases)

enum CallRunMode
{
    RunSynchronous,
    RunAsynchronous,
    RunAsynchronousButOkayToBlock,
};

