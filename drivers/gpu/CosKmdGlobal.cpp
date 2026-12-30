#include "CosKmd.h"

#include "CosKmdLogging.h"
#include "MwLog.h"
extern "C" {
DXGKDDI_PATCH MwDdiPatch;
DXGKDDI_QUERYCURRENTFENCE MwDdiQueryCurrentFence;
DXGKDDI_ACQUIRESWIZZLINGRANGE MwDdiAcquireSwizzlingRange;
DXGKDDI_RELEASESWIZZLINGRANGE MwDdiReleaseSwizzlingRange;
DXGKDDI_PRESENT MwDdiPresent;
DXGKDDI_CONTROLINTERRUPT MwDdiControlInterrupt;
void MwDisplaySetEnabled(bool on);
DXGKDDI_QUERY_CHILD_RELATIONS MwDdiQueryChildRelations;
DXGKDDI_QUERY_CHILD_STATUS MwDdiQueryChildStatus;
DXGKDDI_QUERY_DEVICE_DESCRIPTOR MwDdiQueryDeviceDescriptor;
DXGKDDI_RECOMMENDMONITORMODES MwDdiRecommendMonitorModes;
DXGKDDI_RECOMMENDFUNCTIONALVIDPN MwDdiRecommendFunctionalVidPn;
DXGKDDI_RECOMMENDVIDPNTOPOLOGY MwDdiRecommendVidPnTopology;
DXGKDDI_ISSUPPORTEDVIDPN MwDdiIsSupportedVidPn;
DXGKDDI_ENUMVIDPNCOFUNCMODALITY MwDdiEnumVidPnCofuncModality;
DXGKDDI_COMMITVIDPN MwDdiCommitVidPn;
DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH MwDdiUpdateActiveVidPnPresentPath;
DXGKDDI_SETVIDPNSOURCEVISIBILITY MwDdiSetVidPnSourceVisibility;
DXGKDDI_SETVIDPNSOURCEADDRESS MwDdiSetVidPnSourceAddress;
DXGKDDI_QUERYVIDPNHWCAPABILITY MwDdiQueryVidPnHWCapability;
DXGKDDI_GETSCANLINE MwDdiGetScanLine;
DXGKDDI_SETPALETTE MwDdiSetPalette;
DXGKDDI_SETPOINTERPOSITION MwDdiSetPointerPosition;
DXGKDDI_SETPOINTERSHAPE MwDdiSetPointerShape;
DXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP MwDdiStopDeviceAndReleasePostDisplayOwnership;
DXGKDDI_SYSTEM_DISPLAY_ENABLE MwDdiSystemDisplayEnable;
DXGKDDI_SYSTEM_DISPLAY_WRITE MwDdiSystemDisplayWrite;
DXGKDDI_UPDATEMONITORLINKINFO MwDdiUpdateMonitorLinkInfo;
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY MwDdiSetVidPnSourceAddressWithMultiPlaneOverlay;
DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 MwDdiSetVidPnSourceAddressWithMultiPlaneOverlay3;
ULONG g_MwWddm24;
ULONG g_MwVram;
ULONG g_MwDirectFlip;
extern "C" ULONG g_MwClkMaxMhz;
static bool s_mwDisplay;
}
#include "CosKmdGlobal.tmh"

#include "CosKmdGlobal.h"
#include "CosKmdDevice.h"
#include "CosKmdAdapter.h"
#include "CosKmdContext.h"
#include "CosKmdDdi.h"
#include "CosKmdUtil.h"

#include <ntverp.h>

DRIVER_OBJECT* CosKmdGlobal::s_pDriverObject;
bool CosKmdGlobal::s_bDoNotInstall = false;
size_t CosKmdGlobal::s_videoMemorySize = 0;
void * CosKmdGlobal::s_pVideoMemory = NULL;
PHYSICAL_ADDRESS CosKmdGlobal::s_videoMemoryPhysicalAddress;
bool CosKmdGlobal::s_bRenderOnly;
size_t CosKmdGlobal::s_vpuMemorySize = 0;
void * CosKmdGlobal::s_pVpuMemory = NULL;

void
CosKmdGlobal::DdiUnload(
    void)
{
    MW_TRACE_DDI();
    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "%s\n",
        __FUNCTION__);

    if (s_pVideoMemory != NULL)
    {
        MmFreeContiguousMemory(s_pVideoMemory);
        s_pVideoMemory = NULL;
        s_videoMemorySize = 0;
    }

	if (s_pVpuMemory != NULL)
	{
		ExFreePoolWithTag(s_pVpuMemory, 'cosd');
		s_pVpuMemory = NULL;
		s_vpuMemorySize = 0;
	}

    NT_ASSERT(s_pDriverObject);
    WPP_CLEANUP(s_pDriverObject);
    s_pDriverObject = nullptr;
}

void
CosKmdGlobal::DdiControlEtwLogging(
    IN_BOOLEAN  Enable,
    IN_ULONG    Flags,
    IN_UCHAR    Level)
{
    MW_TRACE_DDI();

    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "%s Enable=%d Flags=%lx Level=%lx\n",
        __FUNCTION__, Enable, (ULONG)Flags, (ULONG)Level);

}

extern "C" __control_entrypoint(DeviceDriver)
    NTSTATUS DriverEntry(__in IN DRIVER_OBJECT* pDriverObject, __in IN UNICODE_STRING* pRegistryPath)
{
    return CosKmdGlobal::DriverEntry(pDriverObject, pRegistryPath);
}

NTSTATUS CosKmdGlobal::DriverEntry(__in IN DRIVER_OBJECT* pDriverObject, __in IN UNICODE_STRING* pRegistryPath)
{
    NTSTATUS    Status;
    DRIVER_INITIALIZATION_DATA DriverInitializationData;

    MwLogInit();
    MwLog("gpu: DriverEntry\n");
    NT_ASSERT(!CosKmdGlobal::s_pDriverObject);
    CosKmdGlobal::s_pDriverObject = pDriverObject;

    {
        WPP_INIT_TRACING(pDriverObject, pRegistryPath);
        RECORDER_CONFIGURE_PARAMS recorderConfigureParams;
        RECORDER_CONFIGURE_PARAMS_INIT(&recorderConfigureParams);
        WppRecorderConfigure(&recorderConfigureParams);
        WPP_RECORDER_LEVEL_FILTER(COS_TRACING_VIDPN) = FALSE;
        WPP_RECORDER_LEVEL_FILTER(COS_TRACING_PRESENT) = FALSE;
#if DBG
        WPP_RECORDER_LEVEL_FILTER(COS_TRACING_DEFAULT) = TRUE;
#endif
    }

    COS_LOG_INFORMATION(
        "Initializing roskmd. (pDriverObject=0x%p, pRegistryPath=%wZ)",
        pDriverObject,
        pRegistryPath);

    if (s_bDoNotInstall)
    {
        COS_LOG_INFORMATION("s_bDoNotInstall is set; aborting driver initialization.");
        return STATUS_UNSUCCESSFUL;
    }

    PHYSICAL_ADDRESS lowestAcceptableAddress;
    lowestAcceptableAddress.QuadPart = 0;

    PHYSICAL_ADDRESS highestAcceptableAddress;
    highestAcceptableAddress.QuadPart = -1;

    PHYSICAL_ADDRESS boundaryAddressMultiple;
    boundaryAddressMultiple.QuadPart = 0;

    s_videoMemorySize = kMaxVideoMemorySize;

    while (s_pVideoMemory == NULL)
    {

        s_pVideoMemory = MmAllocateContiguousMemorySpecifyCache(
                            s_videoMemorySize,
                            lowestAcceptableAddress,
                            highestAcceptableAddress,
                            boundaryAddressMultiple,
                            MmWriteCombined);
        if (s_pVideoMemory != NULL)
        {
            break;
        }

        s_videoMemorySize >>= 1;
    }

    s_videoMemoryPhysicalAddress = MmGetPhysicalAddress(s_pVideoMemory);

    {
        OBJECT_ATTRIBUTES attributes;
        InitializeObjectAttributes(
            &attributes,
            pRegistryPath,
            OBJ_KERNEL_HANDLE,
            nullptr,
            nullptr);

        HANDLE keyHandle;
        Status = ZwOpenKey(&keyHandle, GENERIC_READ, &attributes);
        if (!NT_SUCCESS(Status))
        {
            COS_LOG_ERROR(
                "Failed to open driver registry key. (Status=%!STATUS!, pRegistryPath=%wZ, pDriverObject=0x%p)",
                Status,
                pRegistryPath,
                pDriverObject);
            return Status;
        }
        auto closeRegKey = COS_FINALLY::Do([&]
        {
            PAGED_CODE();
            NTSTATUS tempStatus = ZwClose(keyHandle);
            UNREFERENCED_PARAMETER(tempStatus);
            NT_ASSERT(NT_SUCCESS(tempStatus));
        });

        DECLARE_CONST_UNICODE_STRING(renderOnlyValueName, L"RenderOnly");

        #pragma warning(disable:4201)
        union {
            KEY_VALUE_PARTIAL_INFORMATION PartialInfo;
            struct {
                ULONG TitleIndex;
                ULONG Type;
                ULONG DataLength;
                ULONG Data;
            } DUMMYSTRUCTNAME;
        } valueInfo;
        #pragma warning(default:4201)

        ULONG resultLength;
        Status = ZwQueryValueKey(
                keyHandle,
                const_cast<UNICODE_STRING*>(&renderOnlyValueName),
                KeyValuePartialInformation,
                &valueInfo.PartialInfo,
                sizeof(valueInfo),
                &resultLength);

        if (NT_SUCCESS(Status))
        {
            if (valueInfo.Type == REG_DWORD)
            {
                NT_ASSERT(valueInfo.DataLength == sizeof(valueInfo.Data));
                if (valueInfo.Data != 0)
                {
                    COS_LOG_INFORMATION("Configuring driver as render-only.");
                    s_bRenderOnly = true;
                }
            }
            else
            {
                COS_LOG_WARNING(
                    "RenderOnly registry value was found, but is not a REG_DWORD. (valueInfo.Type=%d, valueInfo.DataLength=%d)",
                    valueInfo.Type,
                    valueInfo.DataLength);
            }
        }
        else if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
        {
            COS_LOG_ASSERTION(
                "Unexpected error occurred querying RenderOnly registry key. (Status=%!STATUS!)",
                Status);

        }

        DECLARE_CONST_UNICODE_STRING(mwDisplayValueName, L"MwDisplay");
        RtlZeroMemory(&valueInfo, sizeof(valueInfo));
        if (NT_SUCCESS(ZwQueryValueKey(keyHandle, const_cast<UNICODE_STRING*>(&mwDisplayValueName),
                KeyValuePartialInformation, &valueInfo.PartialInfo, sizeof(valueInfo), &resultLength)) &&
            valueInfo.Type == REG_DWORD && valueInfo.Data != 0)
        {
            s_mwDisplay = true;
        }
        DECLARE_CONST_UNICODE_STRING(mwClkValueName, L"ClkMaxMhz");
        RtlZeroMemory(&valueInfo, sizeof(valueInfo));
        if (NT_SUCCESS(ZwQueryValueKey(keyHandle, const_cast<UNICODE_STRING*>(&mwClkValueName),
                KeyValuePartialInformation, &valueInfo.PartialInfo, sizeof(valueInfo), &resultLength)) &&
            valueInfo.Type == REG_DWORD && valueInfo.Data >= 390 && valueInfo.Data <= 720)
        {
            g_MwClkMaxMhz = valueInfo.Data;
        }
        DECLARE_CONST_UNICODE_STRING(mwWddmValueName, L"MwWddm24");
        RtlZeroMemory(&valueInfo, sizeof(valueInfo));
        if (s_mwDisplay && NT_SUCCESS(ZwQueryValueKey(keyHandle, const_cast<UNICODE_STRING*>(&mwWddmValueName),
                KeyValuePartialInformation, &valueInfo.PartialInfo, sizeof(valueInfo), &resultLength)) &&
            valueInfo.Type == REG_DWORD && valueInfo.Data != 0)
        {
            g_MwWddm24 = MwTryStart(valueInfo.Data) ? valueInfo.Data : 0;
            MwLog("gpu: WDDM 2.4 (try %u): %s\n", valueInfo.Data, g_MwWddm24 ? "on" : "off, the last start with it was never confirmed");
        }
        DECLARE_CONST_UNICODE_STRING(mwVramValueName, L"VramMb");
        RtlZeroMemory(&valueInfo, sizeof(valueInfo));
        if (s_mwDisplay && NT_SUCCESS(ZwQueryValueKey(keyHandle, const_cast<UNICODE_STRING*>(&mwVramValueName),
                KeyValuePartialInformation, &valueInfo.PartialInfo, sizeof(valueInfo), &resultLength)) &&
            valueInfo.Type == REG_DWORD && valueInfo.Data >= 32 && valueInfo.Data <= 1024)
        {
            g_MwVram = MwTryStartVram(valueInfo.Data) ? valueInfo.Data : 0;
            MwLog("gpu: %u MB of its own: %s\n", valueInfo.Data, g_MwVram ? "on" : "off, the last start with it was never confirmed");
        }
        DECLARE_CONST_UNICODE_STRING(mwFlipValueName, L"DirectFlip");
        RtlZeroMemory(&valueInfo, sizeof(valueInfo));
        if (s_mwDisplay && NT_SUCCESS(ZwQueryValueKey(keyHandle, const_cast<UNICODE_STRING*>(&mwFlipValueName),
                KeyValuePartialInformation, &valueInfo.PartialInfo, sizeof(valueInfo), &resultLength)) &&
            valueInfo.Type == REG_DWORD && valueInfo.Data != 0)
        {
            g_MwDirectFlip = MwTryStartFlip(valueInfo.Data) ? valueInfo.Data : 0;
            MwLog("gpu: programs' pictures on the panel (try %u): %s\n", valueInfo.Data, g_MwDirectFlip ? "on" : "off, the last start with it was never confirmed");
        }
    }
    MwDisplaySetEnabled(s_mwDisplay);
    MwLog("gpu: display half %s\n", s_mwDisplay ? "on (MwDisplay = 1)" : "off");

    memset(&DriverInitializationData, 0, sizeof(DriverInitializationData));

    DriverInitializationData.Version = DXGKDDI_INTERFACE_VERSION;

    DriverInitializationData.DxgkDdiAddDevice = CosKmdDdi::DdiAddAdapter;
    DriverInitializationData.DxgkDdiStartDevice = CosKmdDdi::DdiStartAdapter;
    DriverInitializationData.DxgkDdiStopDevice = CosKmdDdi::DdiStopAdapter;
    DriverInitializationData.DxgkDdiRemoveDevice = CosKmdDdi::DdiRemoveAdapter;

    DriverInitializationData.DxgkDdiDispatchIoRequest = CosKmdDdi::DdiDispatchIoRequest;
    DriverInitializationData.DxgkDdiInterruptRoutine = CosKmdDdi::DdiInterruptRoutine;
    DriverInitializationData.DxgkDdiDpcRoutine = CosKmdDdi::DdiDpcRoutine;

    DriverInitializationData.DxgkDdiQueryChildRelations = CosKmdDdi::DdiQueryChildRelations;
    DriverInitializationData.DxgkDdiQueryChildStatus = CosKmdDdi::DdiQueryChildStatus;
    DriverInitializationData.DxgkDdiQueryDeviceDescriptor = CosKmdDdi::DdiQueryDeviceDescriptor;
    DriverInitializationData.DxgkDdiSetPowerState = CosKmdDdi::DdiSetPowerState;
    DriverInitializationData.DxgkDdiNotifyAcpiEvent = CosKmdDdi::DdiNotifyAcpiEvent;
    DriverInitializationData.DxgkDdiResetDevice = CosKmdDdi::DdiResetDevice;
    DriverInitializationData.DxgkDdiUnload = CosKmdGlobal::DdiUnload;
    DriverInitializationData.DxgkDdiQueryInterface = CosKmdDdi::DdiQueryInterface;
    DriverInitializationData.DxgkDdiControlEtwLogging = CosKmdGlobal::DdiControlEtwLogging;

    DriverInitializationData.DxgkDdiQueryAdapterInfo = CosKmdDdi::DdiQueryAdapterInfo;

    DriverInitializationData.DxgkDdiCreateDevice = CosKmDevice::DdiCreateDevice;

    DriverInitializationData.DxgkDdiCreateAllocation = CosKmdDdi::DdiCreateAllocation;
    DriverInitializationData.DxgkDdiDestroyAllocation = CosKmdDdi::DdiDestroyAllocation;

    DriverInitializationData.DxgkDdiDescribeAllocation = CosKmdDdi::DdiDescribeAllocation;
    DriverInitializationData.DxgkDdiGetStandardAllocationDriverData = CosKmdDdi::DdiGetStandardAllocationDriverData;

    DriverInitializationData.DxgkDdiOpenAllocation = CosKmdDdi::DdiOpenAllocation;
    DriverInitializationData.DxgkDdiCloseAllocation = CosKmDevice::DdiCloseAllocation;

#if COS_PHYSICAL_SUPPORT
    DriverInitializationData.DxgkDdiPatch = CosKmdDdi::DdiPatch;
#else
    DriverInitializationData.DxgkDdiPatch = MwDdiPatch;
    DriverInitializationData.DxgkDdiQueryCurrentFence = MwDdiQueryCurrentFence;
    DriverInitializationData.DxgkDdiAcquireSwizzlingRange = MwDdiAcquireSwizzlingRange;
    DriverInitializationData.DxgkDdiReleaseSwizzlingRange = MwDdiReleaseSwizzlingRange;
    DriverInitializationData.DxgkDdiPresent = MwDdiPresent;
#endif
    DriverInitializationData.DxgkDdiControlInterrupt = MwDdiControlInterrupt;
    if (s_mwDisplay)
    {
        DriverInitializationData.DxgkDdiQueryChildRelations = MwDdiQueryChildRelations;
        DriverInitializationData.DxgkDdiQueryChildStatus = MwDdiQueryChildStatus;
        DriverInitializationData.DxgkDdiQueryDeviceDescriptor = MwDdiQueryDeviceDescriptor;
        DriverInitializationData.DxgkDdiRecommendMonitorModes = MwDdiRecommendMonitorModes;
        DriverInitializationData.DxgkDdiRecommendFunctionalVidPn = MwDdiRecommendFunctionalVidPn;
        DriverInitializationData.DxgkDdiRecommendVidPnTopology = MwDdiRecommendVidPnTopology;
        DriverInitializationData.DxgkDdiIsSupportedVidPn = MwDdiIsSupportedVidPn;
        DriverInitializationData.DxgkDdiEnumVidPnCofuncModality = MwDdiEnumVidPnCofuncModality;
        DriverInitializationData.DxgkDdiCommitVidPn = MwDdiCommitVidPn;
        DriverInitializationData.DxgkDdiUpdateActiveVidPnPresentPath = MwDdiUpdateActiveVidPnPresentPath;
        DriverInitializationData.DxgkDdiSetVidPnSourceVisibility = MwDdiSetVidPnSourceVisibility;
        DriverInitializationData.DxgkDdiSetVidPnSourceAddress = MwDdiSetVidPnSourceAddress;
        DriverInitializationData.DxgkDdiQueryVidPnHWCapability = MwDdiQueryVidPnHWCapability;
        DriverInitializationData.DxgkDdiGetScanLine = MwDdiGetScanLine;
        DriverInitializationData.DxgkDdiSetPalette = MwDdiSetPalette;
        DriverInitializationData.DxgkDdiSetPointerPosition = MwDdiSetPointerPosition;
        DriverInitializationData.DxgkDdiSetPointerShape = MwDdiSetPointerShape;
        DriverInitializationData.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = MwDdiStopDeviceAndReleasePostDisplayOwnership;
        DriverInitializationData.DxgkDdiSystemDisplayEnable = MwDdiSystemDisplayEnable;
        DriverInitializationData.DxgkDdiSystemDisplayWrite = MwDdiSystemDisplayWrite;
        if (g_MwWddm24)
        {
            DriverInitializationData.DxgkDdiUpdateMonitorLinkInfo = MwDdiUpdateMonitorLinkInfo;
            DriverInitializationData.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay = MwDdiSetVidPnSourceAddressWithMultiPlaneOverlay;
            DriverInitializationData.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = MwDdiSetVidPnSourceAddressWithMultiPlaneOverlay3;
        }
    }
    DriverInitializationData.DxgkDdiRender = CosKmContext::DdiRender;
    DriverInitializationData.DxgkDdiSubmitCommand = CosKmdDdi::DdiSubmitCommand;

    DriverInitializationData.DxgkDdiBuildPagingBuffer = CosKmdDdi::DdiBuildPagingBuffer;
    DriverInitializationData.DxgkDdiPreemptCommand = CosKmdDdi::DdiPreemptCommand;

    DriverInitializationData.DxgkDdiDestroyDevice = CosKmDevice::DdiDestroyDevice;

    DriverInitializationData.DxgkDdiResetFromTimeout = CosKmdDdi::DdiResetFromTimeout;
    DriverInitializationData.DxgkDdiRestartFromTimeout = CosKmdDdi::DdiRestartFromTimeout;
    DriverInitializationData.DxgkDdiEscape = CosKmdDdi::DdiEscape;
    DriverInitializationData.DxgkDdiCollectDbgInfo = CosKmdDdi::DdiCollectDbgInfo;

    DriverInitializationData.DxgkDdiCreateContext = CosKmContext::DdiCreateContext;
    DriverInitializationData.DxgkDdiDestroyContext = CosKmContext::DdiDestroyContext;

    DriverInitializationData.DxgkDdiQueryDependentEngineGroup = CosKmdDdi::DdiQueryDependentEngineGroup;
    DriverInitializationData.DxgkDdiQueryEngineStatus = CosKmdDdi::DdiQueryEngineStatus;
    DriverInitializationData.DxgkDdiResetEngine = CosKmdDdi::DdiResetEngine;

    DriverInitializationData.DxgkDdiCancelCommand = CosKmdDdi::DdiCancelCommand;

    DriverInitializationData.DxgkDdiSetPowerComponentFState = CosKmdDdi::DdiSetPowerComponentFState;
    DriverInitializationData.DxgkDdiPowerRuntimeControlRequest = CosKmdDdi::DdiPowerRuntimeControlRequest;

    DriverInitializationData.DxgkDdiGetNodeMetadata = CosKmdDdi::DdiGetNodeMetadata;

#if COS_GPUVA_SUPPORT
    DriverInitializationData.DxgkDdiSubmitCommandVirtual = CosKmdDdi::DdiSubmitCommandVirtual;
    DriverInitializationData.DxgkDdiSetRootPageTable = CosKmdDdi::DdiSetRootPageTable;
    DriverInitializationData.DxgkDdiGetRootPageTableSize = CosKmdDdi::DdiGetRootPageTableSize;

    DriverInitializationData.DxgkDdiCreateProcess = CosKmdDdi::DdiCreateProcess;
    DriverInitializationData.DxgkDdiDestroyProcess = CosKmdDdi::DdiDestroyProcess;
#endif

    DriverInitializationData.DxgkDdiCalibrateGpuClock = CosKmdDdi::DdiCalibrateGpuClock;
    DriverInitializationData.DxgkDdiFormatHistoryBuffer = CosKmContext::DdiFormatHistoryBuffer;

    DriverInitializationData.DxgkDdiSetStablePowerState = CosKmdDdi::DdiSetStablePowerState;

    DriverInitializationData.DxgkDdiSetVirtualMachineData = CosKmdDdi::DdiSetVirtualMachineData;

    Status = DxgkInitialize(pDriverObject, pRegistryPath, &DriverInitializationData);

    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    return Status;
}
