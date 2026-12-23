// Copyright (C) Microsoft Corporation. All rights reserved.

#include "wifitransition.h"

template<typename Param, typename ParserFn>
NTSTATUS ParseTlvCommon(TransitionContext& ctx,
    UINT16 messageId,
    ParserFn parser,
    Param& outParams,
    bool dumpStream = true)
{
    if (ctx.InLen < sizeof(WDI_MESSAGE_HEADER))
    {
        return STATUS_INVALID_PARAMETER;
    }

    auto* tlvBytes = static_cast<UCHAR*>(ctx.RawBuffer) + sizeof(WDI_MESSAGE_HEADER);
    auto tlvLen = static_cast<ULONG>(ctx.InLen - sizeof(WDI_MESSAGE_HEADER));

    if (dumpStream)
    {
        DumpMessageTlvByteStream(
            messageId,
            TRUE,
            ctx.DevCtx->TlvContext.PeerVersion,
            tlvLen,
            tlvBytes,
            0,
            nullptr);
    }

    auto ndisStatus = parser(tlvLen, tlvBytes, &ctx.DevCtx->TlvContext, &outParams);
    return Wifi::ConvertNDISSTATUSToNTSTATUS(ndisStatus);
}

template<UINT16 MsgId>
struct TransitionTraits;

template<
    UINT16 TMsgId,
    typename TParam,
    UINT16 TCompleteIndication,
    bool TDumpTlvStream,
    NDIS_STATUS (*TParseFn)(ULONG, const UINT8*, PCTLV_CONTEXT, TParam*),
    void (*TCleanupFn)(TParam*),
    NTSTATUS (WifiHAL::*TPreM3Fn)(),
    NTSTATUS (WifiHAL::*THalM3Fn)(const TParam&, const PWDI_MESSAGE_HEADER, UINT BytesWriten),
    NTSTATUS (WifiHAL::*TPreM4Fn)(),
    NTSTATUS (WifiHAL::*THalM4Fn)(const PWDI_MESSAGE_HEADER)
>
struct GenericTransitionTraits
{
    using ParamType = TParam;
    enum : UINT16 { CompleteIndication = TCompleteIndication };

    NTSTATUS Parse(TransitionContext& ctx, ParamType& p)
    {
        if (ctx.InLen < sizeof(WDI_MESSAGE_HEADER))
        {
            return STATUS_INVALID_PARAMETER;
        }

        auto* tlvBytes = static_cast<UCHAR*>(ctx.RawBuffer) + sizeof(WDI_MESSAGE_HEADER);
        auto tlvLen = static_cast<ULONG>(ctx.InLen - sizeof(WDI_MESSAGE_HEADER));

        if (TDumpTlvStream)
        {
            DumpMessageTlvByteStream(
                TMsgId,
                TRUE,
                ctx.DevCtx->TlvContext.PeerVersion,
                tlvLen,
                tlvBytes,
                0,
                nullptr);
        }

        auto ndisStatus = TParseFn(tlvLen, tlvBytes, &ctx.DevCtx->TlvContext, &p);
        return Wifi::ConvertNDISSTATUSToNTSTATUS(ndisStatus);
    }

    void Cleanup(ParamType& p) { TCleanupFn(&p); }

    static NTSTATUS StepM3(TransitionContext& c, ParamType& p, UINT& bytesWritten)
    {
        bytesWritten = sizeof(WDI_MESSAGE_HEADER);
        ASSERT(TPreM3Fn);

        if (TPreM3Fn)
        {
            NTSTATUS preStatus = (GetWifiHalFromHandle(c.DevCtx->WdfDevice)->*TPreM3Fn)();
            if (!NT_SUCCESS(preStatus))
            {
                return preStatus;
            }
        }

        if (THalM3Fn)
        {
            return (GetWifiHalFromHandle(c.DevCtx->WdfDevice)->*THalM3Fn)(p, c.Header, bytesWritten);
        }

        return STATUS_SUCCESS;
    }

    static NTSTATUS StepM4(TransitionContext& c, ParamType&)
    {
        if (TPreM4Fn)
        {
            NTSTATUS preStatus = (GetWifiHalFromHandle(c.DevCtx->WdfDevice)->*TPreM4Fn)();
            if (!NT_SUCCESS(preStatus))
            {
                return preStatus;
            }
        }

        if (THalM4Fn)
        {
            return (GetWifiHalFromHandle(c.DevCtx->WdfDevice)->*THalM4Fn)(c.Header);
        }

        return (TPreM4Fn == nullptr && THalM4Fn == nullptr) ? STATUS_PENDING : STATUS_SUCCESS;
    }

    NTSTATUS Handle(TransitionContext& ctx, ParamType& p)
    {
        return ExecuteSteps(ctx, p, &GenericTransitionTraits::StepM3, &GenericTransitionTraits::StepM4);
    }

    bool ShouldSendComplete(NTSTATUS s) const { return s != STATUS_PENDING; }
};

template<typename Param, typename StepM3Fn, typename StepM4Fn>
NTSTATUS ExecuteSteps(TransitionContext& ctx, Param& p, StepM3Fn stepM3, StepM4Fn stepM4)
{
    UINT bytesWritten = sizeof(WDI_MESSAGE_HEADER);
    NTSTATUS m3Status = stepM3(ctx, p, bytesWritten);
    WifiIhvNotifyM3Completion(ctx.WifiRequest, m3Status, bytesWritten);
    if (!NT_SUCCESS(m3Status))
    {
        return m3Status;
    }
    return stepM4(ctx, p);
}

template<UINT16 MsgId>
NTSTATUS RunTransition(TransitionContext& ctx)
{
    TransitionTraits<MsgId> traits;
    typename TransitionTraits<MsgId>::ParamType params{};
    NTSTATUS parseStatus = traits.Parse(ctx, params);
    if (!NT_SUCCESS(parseStatus))
    {
        traits.Cleanup(params);
        WifiIhvNotifyM3Completion(ctx.WifiRequest, parseStatus, 0);
        return parseStatus;
    }

    NTSTATUS m4Status = traits.Handle(ctx, params);

    if (traits.ShouldSendComplete(m4Status))
    {
        WifiIhvSendM4IndicationToOs(
            ctx.Device,
            TransitionTraits<MsgId>::CompleteIndication,
            ctx.Header,
            m4Status);
    }

    traits.Cleanup(params);
    return m4Status;
}

template<
    UINT16 TMsgId,
    typename TParam,
    bool TDumpTlvStream,
    NDIS_STATUS (*TParseFn)(ULONG, const UINT8*, PCTLV_CONTEXT, TParam*),
    void (*TCleanupFn)(TParam*),
    NTSTATUS (WifiHAL::*TPreFn)(),
    NTSTATUS (WifiHAL::*TPropertyFn)(const TParam&, void*, ULONG, ULONG&)
>
struct PropertyM3Traits
{
    using ParamType = TParam;

    NTSTATUS Parse(TransitionContext& ctx, ParamType& p)
    {
        if (ctx.InLen < sizeof(WDI_MESSAGE_HEADER))
        {
            return STATUS_INVALID_PARAMETER;
        }

        auto* tlvBytes = static_cast<UCHAR*>(ctx.RawBuffer) + sizeof(WDI_MESSAGE_HEADER);
        auto tlvLen = static_cast<ULONG>(ctx.InLen - sizeof(WDI_MESSAGE_HEADER));

        if (TDumpTlvStream)
        {
            DumpMessageTlvByteStream(TMsgId, TRUE, ctx.DevCtx->TlvContext.PeerVersion, tlvLen, tlvBytes, 0, nullptr);
        }

        auto ndisStatus = TParseFn(tlvLen, tlvBytes, &ctx.DevCtx->TlvContext, &p);
        return Wifi::ConvertNDISSTATUSToNTSTATUS(ndisStatus);
    }

    void Cleanup(ParamType& p) { TCleanupFn(&p); }

    NTSTATUS Handle(TransitionContext& ctx, ParamType& p, ULONG& bytesWritten)
    {
        bytesWritten = sizeof(WDI_MESSAGE_HEADER);

        WifiHAL* hal = GetWifiHalFromHandle(ctx.Device);

        if (TPreFn)
        {
            NTSTATUS preStatus = (hal->*TPreFn)();
            if (!NT_SUCCESS(preStatus))
            {
                return preStatus;
            }
        }

        return (hal->*TPropertyFn)(p, ctx.RawBuffer, ctx.OutLen, bytesWritten);
    }
};

template<UINT16 MsgId>
struct PropertyTraits;

template<UINT16 MsgId>
NTSTATUS RunPropertyM3(TransitionContext& ctx)
{
    PropertyTraits<MsgId> traits;
    typename PropertyTraits<MsgId>::ParamType params{};

    NTSTATUS status = traits.Parse(ctx, params);
    if (!NT_SUCCESS(status))
    {
        traits.Cleanup(params);
        WifiRequestComplete(ctx.WifiRequest, status, sizeof(WDI_MESSAGE_HEADER));
        return status;
    }

    ULONG bytesWritten = sizeof(WDI_MESSAGE_HEADER);
    status = traits.Handle(ctx, params, bytesWritten);

    traits.Cleanup(params);
    WifiRequestComplete(ctx.WifiRequest, status, bytesWritten);
    return status;
}

template<>
struct TransitionTraits<WDI_TASK_CONNECT>
    : GenericTransitionTraits <
    WDI_TASK_CONNECT,
    WDI_TASK_CONNECT_PARAMETERS,
    WDI_INDICATION_CONNECT_COMPLETE,
    true,
    ParseWdiTaskConnect,
    CleanupParsedWdiTaskConnect,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvConnect,
    &WifiHAL::WifiIhvGetPendingTransitionStatus,
    nullptr
    >
{
};

template<>
struct TransitionTraits<WDI_SET_SAE_AUTH_PARAMS>
    : GenericTransitionTraits<
        WDI_SET_SAE_AUTH_PARAMS,
        WDI_SET_SAE_AUTH_PARAMS_COMMAND,
        WDI_INDICATION_CONNECT_COMPLETE,
        false,
        ParseWdiSetSaeAuthParams,
        CleanupParsedWdiSetSaeAuthParams,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvSetSaeAuthParams,
    &WifiHAL::WifiIhvGetPendingTransitionStatus,
    nullptr
    >
{};

template<>
struct TransitionTraits<WDI_TASK_DISCONNECT>
    : GenericTransitionTraits<
    WDI_TASK_DISCONNECT,
    WDI_TASK_DISCONNECT_PARAMETERS,
    WDI_INDICATION_DISCONNECT_COMPLETE,
    false,
    ParseWdiTaskDisconnect,
    CleanupParsedWdiTaskDisconnect,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvDisconnect,
    &WifiHAL::WifiIhvGetPendingTransitionStatus,
    nullptr
    >
{
};

template<>
struct TransitionTraits<WDI_TASK_DOT11_RESET>
    : GenericTransitionTraits <
    WDI_TASK_DOT11_RESET,
    WDI_TASK_DOT11_RESET_PARAMETERS,
    WDI_INDICATION_DOT11_RESET_COMPLETE,
    false,
    ParseWdiTaskDot11Reset,
    CleanupParsedWdiTaskDot11Reset,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvReset,
    &WifiHAL::WifiIhvGetPendingTransitionStatus,
    nullptr
    >
{
};

template<>
struct TransitionTraits<WDI_TASK_SCAN>
    : GenericTransitionTraits <
    WDI_TASK_SCAN,
    WDI_SCAN_PARAMETERS,
    WDI_INDICATION_SCAN_COMPLETE,
    true,
    ParseWdiTaskScan,
    CleanupParsedWdiTaskScan,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvScan,
    &WifiHAL::WifiIhvGetPendingTransitionStatus,
    nullptr
    >
{
};

template<>
struct TransitionTraits<WDI_TASK_SET_RADIO_STATE>
    : GenericTransitionTraits <
    WDI_TASK_SET_RADIO_STATE,
    WDI_SET_RADIO_STATE_PARAMETERS,
    WDI_INDICATION_SET_RADIO_STATE_COMPLETE,
    true,
    ParseWdiTaskSetRadioState,
    CleanupParsedWdiTaskSetRadioState,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvSetRadioState,
    &WifiHAL::WifiIhvGetPendingTransitionStatus,
    nullptr
    >
{
};

template<>
struct PropertyTraits<WDI_GET_SUPPORTED_DEVICE_SERVICES>
    : PropertyM3Traits<
    WDI_GET_SUPPORTED_DEVICE_SERVICES,
    WDI_GET_SUPPORTED_DEVICE_SERVICES_INPUTS,
    true,
    ParseWdiGetSupportedDeviceServices,
    CleanupParsedWdiGetSupportedDeviceServices,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvGetSupportedDeviceServices
    >
{};

template<>
struct PropertyTraits<WDI_DEVICE_SERVICE_COMMAND>
    : PropertyM3Traits<
    WDI_DEVICE_SERVICE_COMMAND,
    WDI_DEVICE_SERVICE_COMMAND_INPUTS,
    true,
    ParseWdiDeviceServiceCommand,
    CleanupParsedWdiDeviceServiceCommand,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvDeviceServiceCommand
    >
{};

template<>
struct PropertyTraits<WDI_SET_ADD_CIPHER_KEYS>
    : PropertyM3Traits<
    WDI_SET_ADD_CIPHER_KEYS,
    WDI_SET_ADD_CIPHER_KEYS_PARAMETERS,
    false,
    ParseWdiSetAddCipherKeysToIhv,
    CleanupParsedWdiSetAddCipherKeysToIhv,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvAddCipherKeys
    >
{};

template<>
struct PropertyTraits<WDI_SET_DELETE_CIPHER_KEYS>
    : PropertyM3Traits<
    WDI_SET_DELETE_CIPHER_KEYS,
    WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS,
    false,
    ParseWdiSetDeleteCipherKeysToIhv,
    CleanupParsedWdiSetDeleteCipherKeysToIhv,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvDeleteCipherKeys
    >
{};

template<>
struct PropertyTraits<WDI_SET_PRIVACY_EXEMPTION_LIST>
    : PropertyM3Traits<
    WDI_SET_PRIVACY_EXEMPTION_LIST,
    WDI_SET_PRIVACY_EXEMPTION_LIST_PARAMETERS,
    false,
    ParseWdiSetPrivacyExemptionListToIhv,
    CleanupParsedWdiSetPrivacyExemptionListToIhv,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvSetPrivacyExemptionList
    >
{};

template<>
struct PropertyTraits<WDI_GET_STATISTICS>
    : PropertyM3Traits<
    WDI_GET_STATISTICS,
    WDI_GET_STATISTICS_INPUTS,
    false,
    ParseWdiGetStatisticsToIhv,
    CleanupParsedWdiGetStatisticsToIhv,
    &WifiHAL::WifiIhvIsDeviceReadyForRequest,
    &WifiHAL::WifiIhvGetStatistics
    >
{};

NTSTATUS RunTransitionByMessage(TransitionContext& ctx, UINT16 messageId)
{
    switch (messageId)
    {
    case WDI_TASK_SET_RADIO_STATE:
        return RunTransition<WDI_TASK_SET_RADIO_STATE>(ctx);
    case WDI_TASK_SCAN:
        return RunTransition<WDI_TASK_SCAN>(ctx);
    case WDI_TASK_DOT11_RESET:
        return RunTransition<WDI_TASK_DOT11_RESET>(ctx);
    case WDI_TASK_CONNECT:
        return RunTransition<WDI_TASK_CONNECT>(ctx);
    case WDI_TASK_DISCONNECT:
        return RunTransition<WDI_TASK_DISCONNECT>(ctx);
    case WDI_SET_SAE_AUTH_PARAMS:
        return RunTransition<WDI_SET_SAE_AUTH_PARAMS>(ctx);
    case WDI_GET_SUPPORTED_DEVICE_SERVICES:
        return RunPropertyM3<WDI_GET_SUPPORTED_DEVICE_SERVICES>(ctx);
    case WDI_DEVICE_SERVICE_COMMAND:
        return RunPropertyM3<WDI_DEVICE_SERVICE_COMMAND>(ctx);
    case WDI_SET_ADD_CIPHER_KEYS:
        return RunPropertyM3<WDI_SET_ADD_CIPHER_KEYS>(ctx);
    case WDI_SET_DELETE_CIPHER_KEYS:
        return RunPropertyM3<WDI_SET_DELETE_CIPHER_KEYS>(ctx);
    case WDI_SET_PRIVACY_EXEMPTION_LIST:
        return RunPropertyM3<WDI_SET_PRIVACY_EXEMPTION_LIST>(ctx);
    case WDI_GET_STATISTICS:
        return RunPropertyM3<WDI_GET_STATISTICS>(ctx);
    default:
        MwLog(0, "MwWifiCx: message %u not supported\n", messageId);
        UINT bytesWritten = sizeof(WDI_MESSAGE_HEADER);
        WifiRequestComplete(ctx.WifiRequest, STATUS_NOT_SUPPORTED, bytesWritten);
        return STATUS_NOT_SUPPORTED;
    }
}