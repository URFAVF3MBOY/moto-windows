// Copyright (C) Microsoft Corporation. All rights reserved.
#pragma once

class WifiHAL
{
public:
    static NTSTATUS _Create(_In_ WDFDEVICE Device);
    static void _OnCleanup(_In_ WDFOBJECT Object);

    WifiHAL() = default;

    void Initialize(_In_ WDFDEVICE Device, _In_ PCTLV_CONTEXT TlvContext);

    NTSTATUS WifiIhvIsDeviceReadyForRequest();

    NTSTATUS WifiIhvGetPendingTransitionStatus();

    NTSTATUS WifiIhvSetDeviceCapabilities();
    NTSTATUS WifiIhvReset(_In_ const WDI_TASK_DOT11_RESET_PARAMETERS& ResetParameters, _In_ const PWDI_MESSAGE_HEADER pWdiHeader, _In_ UINT BytesWritten);
    NTSTATUS WifiIhvSetRadioState(_In_ const WDI_SET_RADIO_STATE_PARAMETERS& RadioState, _In_ const PWDI_MESSAGE_HEADER pWdiHeader, _In_ UINT BytesWritten);
    NTSTATUS WifiIhvScan(_In_ const WDI_SCAN_PARAMETERS& ScanParameters, _In_ const PWDI_MESSAGE_HEADER pWdiHeader, _In_ UINT BytesWritten);
    NTSTATUS WifiIhvConnect(_In_ const WDI_TASK_CONNECT_PARAMETERS& ConnectParameters, _In_ const PWDI_MESSAGE_HEADER pWdiHeader, _In_ UINT BytesWritten);
    NTSTATUS WifiIhvSetSaeAuthParams(_In_ const WDI_SET_SAE_AUTH_PARAMS_COMMAND& setSAEAuthParams, _In_ const PWDI_MESSAGE_HEADER pWdiHeader, _In_ UINT BytesWritten);
    NTSTATUS WifiIhvDisconnect(_In_ const WDI_TASK_DISCONNECT_PARAMETERS& disconnectParameters, _In_ const PWDI_MESSAGE_HEADER pWdiHeader, _In_ UINT BytesWritten);

    NTSTATUS WifiIhvGetSupportedDeviceServices(
        _In_ const WDI_GET_SUPPORTED_DEVICE_SERVICES_INPUTS& Inputs,
        _Out_writes_bytes_to_(OutBufferLen, BytesWritten) void* OutBuffer,
        _In_ ULONG OutBufferLen,
        _Out_ ULONG& BytesWritten);
    NTSTATUS WifiIhvDeviceServiceCommand(
        _In_ const WDI_DEVICE_SERVICE_COMMAND_INPUTS& Inputs,
        _Out_writes_bytes_to_(OutBufferLen, BytesWritten) void* OutBuffer,
        _In_ ULONG OutBufferLen,
        _Out_ ULONG& BytesWritten);
    NTSTATUS WifiIhvAddCipherKeys(
        _In_ const WDI_SET_ADD_CIPHER_KEYS_PARAMETERS& Params,
        _Out_writes_bytes_to_(OutBufferLen, BytesWritten) void* OutBuffer,
        _In_ ULONG OutBufferLen,
        _Out_ ULONG& BytesWritten);
    NTSTATUS WifiIhvDeleteCipherKeys(
        _In_ const WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS& Params,
        _Out_writes_bytes_to_(OutBufferLen, BytesWritten) void* OutBuffer,
        _In_ ULONG OutBufferLen,
        _Out_ ULONG& BytesWritten);
    static void _OnLinkLost(void* Ctx);
    NTSTATUS WifiIhvSetPrivacyExemptionList(
        _In_ const WDI_SET_PRIVACY_EXEMPTION_LIST_PARAMETERS& Params,
        _Out_writes_bytes_to_(OutBufferLen, BytesWritten) void* OutBuffer,
        _In_ ULONG OutBufferLen,
        _Out_ ULONG& BytesWritten);
    NTSTATUS WifiIhvGetStatistics(
        _In_ const WDI_GET_STATISTICS_INPUTS& Params,
        _Out_writes_bytes_to_(OutBufferLen, BytesWritten) void* OutBuffer,
        _In_ ULONG OutBufferLen,
        _Out_ ULONG& BytesWritten);
private:
    NTSTATUS WifiIhvPerformAssociation(_In_ const struct ArrayOfElements<WDI_CONNECT_BSS_ENTRY_CONTAINER>* pPreferredBSSEntryList, _In_ const struct ArrayOfElements<WDI_AUTH_ALGORITHM>* pAuthenticationAlgorithms, _In_ const PWDI_MESSAGE_HEADER pWdiHeader);
    NTSTATUS WifiIhvSendLinkStateIndication(_In_ const PWDI_MESSAGE_HEADER pWdiHeader, ULONG numLinks);

    WDFDEVICE m_Device{};
    PCTLV_CONTEXT m_TlvContext{};
    
    UCHAR m_CurrentRadioState{};
    UINT32 m_LastConnectEntryId{};
    UINT32 m_LastConnectTransactionId{};
    WDI_AUTH_ALGORITHM m_LastAuthAlgo{};
    DOT11_MAC_ADDRESS m_ConnectedPeer{};

    WDI_MAC_ADDRESS m_LocalLinkAddresses[2];
    ULONG m_SupportedBands;
    UCHAR m_ConnectedChannel{};
    UCHAR m_ConnectedBand{};
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WifiHAL, GetWifiHalFromHandle);
