/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The mobile data adapter Windows sees. Taken from MtkMdm of the windows-t70pro project and changed for the MT6855 modem by the moto-windows project. */
#include <ntifs.h>
#define NDIS630 1
#include <wdf.h>
#include <netadaptercx.h>
#include <net/virtualaddress.h>
#include <mbbcx.h>
#include "MbimCore.h"
#include "NetTx.h"
#include "hw.h"

#define IP_MTU 1500U
#define CONTROL_MTU 4096U
#define SLOTS 1024U
#define SLOT_BYTES 2048U
#define SESSIONS 1U

typedef struct {
    WDFDEVICE Device;
    WDFWAITLOCK ControlLock;
    HANDLE Thread;
    KEVENT Wake;
    MBIM_CORE Mbim;
    KSPIN_LOCK ObjectLock, RxLock, TxLock;
    NETADAPTER Adapter;
    NETPACKETQUEUE RxQueue, TxQueue;
    volatile LONG Active, Ready, Response, Up, LinkChanged, RxArmed, TxArmed, TxOpen, Traffic;
    ULONG Channel;
    UCHAR *Pool;
    USHORT *Bytes;
    ULONG Read, Write;
    ULONGLONG RxPackets, RxOctets, TxPackets, TxOctets;
    ULONG RxDrops, TxDrops;
    BOOLEAN RadioSaved;
} MDM_DEVICE;

typedef struct { MDM_DEVICE *Device; } MDM_ADAPTER;

typedef struct {
    MDM_DEVICE *Device;
    const NET_RING_COLLECTION *Rings;
    NET_EXTENSION VirtualAddress;
    BOOLEAN Rx;
    __declspec(align(8)) UCHAR Frame[IP_MTU + 4];
} MDM_QUEUE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MDM_DEVICE, ModemDevice);
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MDM_ADAPTER, ModemAdapter);
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MDM_QUEUE, ModemQueue);

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
static EVT_WDF_DEVICE_PREPARE_HARDWARE PrepareHardware;
static EVT_WDF_DEVICE_D0_ENTRY StartDevice;
static EVT_WDF_DEVICE_D0_EXIT StopDevice;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP DeviceCleanup, QueueCleanup, AdapterCleanup;
static EVT_MBB_DEVICE_SEND_MBIM_FRAGMENT SendFragment;
static EVT_MBB_DEVICE_RECEIVE_MBIM_FRAGMENT ReceiveFragment;
static EVT_MBB_DEVICE_SEND_DEVICE_SERVICE_SESSION_DATA SendService;
static EVT_MBB_DEVICE_CREATE_ADAPTER CreateAdapter;
static KSTART_ROUTINE ModemThread;

static PVOID volatile Owner;

static uint64_t NowMs(void) { return KeQueryInterruptTime() / 10000U; }

static ULONG Setting(PCWSTR Name, ULONG Default)
{
    WDFKEY Key;
    UNICODE_STRING N;
    ULONG Value = Default;
    RtlInitUnicodeString(&N, Name);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(Key, &N, &Value)))
            Value = Default;
        WdfRegistryClose(Key);
    }
    return Value;
}

static void Save(PCWSTR Name, ULONG Value, BOOLEAN Flush)
{
    WDFKEY Key;
    UNICODE_STRING N;
    RtlInitUnicodeString(&N, Name);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
        (void)WdfRegistryAssignULong(Key, &N, Value);
        if (Flush)
            (void)ZwFlushKey(WdfRegistryWdmGetHandle(Key));
        WdfRegistryClose(Key);
    }
}

static bool AtWrite(void *Context, const uint8_t *Bytes, size_t Length)
{
    MDM_DEVICE *D = Context;
    return D->Ready && HwAt(Bytes, (ULONG)Length);
}

static void AtReceive(void *Context, const unsigned char *Bytes, unsigned long Length)
{
    MbimCoreAtReceive(&((MDM_DEVICE *)Context)->Mbim, Bytes, Length, NowMs());
}

static const UCHAR *Announced(const UCHAR *P, ULONG Bytes)
{
    if (Bytes < 56 || P[0] >> 4 != 6 || P[6] != 58 || P[40] != 134)
        return NULL;
    for (ULONG At = 56; At + 8 <= Bytes && P[At + 1]; At += 8UL * P[At + 1])
        if (P[At] == 3 && P[At + 1] == 4 && At + 32 <= Bytes && P[At + 2] == 64)
            return P + At + 16;
    return NULL;
}

static void PacketArrived(void *Context, unsigned long Channel, const unsigned char *Packet, unsigned long Bytes)
{
    MDM_DEVICE *D = Context;
    const UCHAR *Prefix = Announced(Packet, Bytes);
    KIRQL Irql;
    if (Prefix)
        MbimCoreRange(&D->Mbim, Channel, Prefix, NowMs());
    KeAcquireSpinLock(&D->RxLock, &Irql);
    if (!D->Up || Channel != D->Channel || Bytes > IP_MTU || D->Write - D->Read >= SLOTS) {
        if (D->Up && Channel == D->Channel)
            D->RxDrops++;
    } else {
        const ULONG Slot = D->Write % SLOTS;
        RtlCopyMemory(D->Pool + Slot * SLOT_BYTES, Packet, Bytes);
        D->Bytes[Slot] = (USHORT)Bytes;
        D->Write++;
        D->RxPackets++;
        D->RxOctets += Bytes;
    }
    KeReleaseSpinLock(&D->RxLock, Irql);
}

static void ResponseReady(void *Context) { InterlockedExchange(&((MDM_DEVICE *)Context)->Response, 1); }

static void SessionChanged(void *Context, uint32_t Session, bool Up, const MBIM_CORE_IP_INFO *Info)
{
    MDM_DEVICE *D = Context;
    KIRQL Irql;
    if (Session >= SESSIONS)
        return;
    KeAcquireSpinLock(&D->TxLock, &Irql);
    if (Up)
        D->Channel = Info->Interface;
    InterlockedExchange(&D->TxOpen, Up);
    KeReleaseSpinLock(&D->TxLock, Irql);
    KeAcquireSpinLock(&D->RxLock, &Irql);
    InterlockedExchange(&D->Up, Up);
    D->Read = D->Write;
    KeReleaseSpinLock(&D->RxLock, Irql);
    InterlockedExchange(&D->LinkChanged, 1);
}

static void PacketStats(void *Context, MBIM_CORE_PACKET_STATS *Stats)
{
    const MDM_DEVICE *D = Context;
    Stats->InPackets = D->RxPackets;
    Stats->InOctets = D->RxOctets;
    Stats->InDiscards = D->RxDrops;
    Stats->OutPackets = D->TxPackets;
    Stats->OutOctets = D->TxOctets;
    Stats->OutDiscards = D->TxDrops;
}

static void SetLink(NETADAPTER Adapter, BOOLEAN Up)
{
    NET_ADAPTER_LINK_STATE State;
    if (Up)
        NET_ADAPTER_LINK_STATE_INIT(&State, NET_ADAPTER_LINK_SPEED_UNKNOWN, MediaConnectStateConnected,
                                    MediaDuplexStateUnknown, NetAdapterPauseFunctionTypeUnsupported,
                                    NetAdapterAutoNegotiationFlagNone);
    else
        NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&State);
    NetAdapterSetLinkState(Adapter, &State);
}

static void Publish(MDM_DEVICE *D)
{
    if (InterlockedExchange(&D->Response, 0))
        MbbDeviceResponseAvailable(D->Device);
    if (InterlockedExchange(&D->LinkChanged, 0)) {
        KIRQL Irql;
        KeAcquireSpinLock(&D->ObjectLock, &Irql);
        NETADAPTER Adapter = D->Adapter;
        if (Adapter)
            WdfObjectReference(Adapter);
        KeReleaseSpinLock(&D->ObjectLock, Irql);
        if (Adapter) {
            SetLink(Adapter, D->Up != 0);
            WdfObjectDereference(Adapter);
        }
    }
}

static void NotifyQueues(MDM_DEVICE *D)
{
    KIRQL Irql;
    const BOOLEAN Rx = D->Read != D->Write, Tx = !D->TxOpen || HwRoom();
    if (!(Rx && D->RxArmed) && !(Tx && D->TxArmed))
        return;
    KeAcquireSpinLock(&D->ObjectLock, &Irql);
    NETPACKETQUEUE RxQueue = Rx && InterlockedExchange(&D->RxArmed, 0) ? D->RxQueue : NULL;
    NETPACKETQUEUE TxQueue = Tx && InterlockedExchange(&D->TxArmed, 0) ? D->TxQueue : NULL;
    if (RxQueue)
        WdfObjectReference(RxQueue);
    if (TxQueue)
        WdfObjectReference(TxQueue);
    KeReleaseSpinLock(&D->ObjectLock, Irql);
    if (RxQueue) {
        NetRxQueueNotifyMoreReceivedPacketsAvailable(RxQueue);
        WdfObjectDereference(RxQueue);
    }
    if (TxQueue) {
        NetTxQueueNotifyMoreCompletedPacketsAvailable(TxQueue);
        WdfObjectDereference(TxQueue);
    }
}

static VOID SendFragment(WDFDEVICE Device, MBBREQUEST Request)
{
    MDM_DEVICE *D = ModemDevice(Device);
    size_t Bytes;
    const void *Buffer = MbbRequestGetBuffer(Request, &Bytes);
    WdfWaitLockAcquire(D->ControlLock, NULL);
    MBIM_CORE_RESULT Result = MbimCoreSubmitFragment(&D->Mbim, Buffer, Bytes, NowMs());
    WdfWaitLockRelease(D->ControlLock);
    KeSetEvent(&D->Wake, IO_NO_INCREMENT, FALSE);
    MbbRequestComplete(Request, Result == MbimCoreOk ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER);
    Publish(D);
}

static VOID ReceiveFragment(WDFDEVICE Device, MBBREQUEST Request)
{
    MDM_DEVICE *D = ModemDevice(Device);
    size_t Capacity, Bytes = 0;
    bool More = false;
    void *Buffer = MbbRequestGetBuffer(Request, &Capacity);
    WdfWaitLockAcquire(D->ControlLock, NULL);
    MBIM_CORE_RESULT Result = MbimCoreFetchResponse(&D->Mbim, Buffer, Capacity, &Bytes, &More);
    WdfWaitLockRelease(D->ControlLock);
    NTSTATUS Status = Result == MbimCoreOk ? STATUS_SUCCESS :
                      Result == MbimCoreBufferTooSmall ? STATUS_BUFFER_TOO_SMALL : STATUS_NO_MORE_ENTRIES;
    MbbRequestCompleteWithInformation(Request, Status, Result == MbimCoreOk ? Bytes : 0);
    if (More)
        InterlockedExchange(&D->Response, 1);
    Publish(D);
}

static VOID SendService(WDFDEVICE Device, DSS_SESSION_ID Session, WDFMEMORY Memory)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Session);
    MbbDeviceSendDeviceServiceSessionDataComplete(Memory, STATUS_NOT_SUPPORTED);
}

static BOOLEAN SendPacket(MDM_DEVICE *D, const UCHAR *Frame, ULONG Bytes)
{
    KIRQL Irql;
    int Done = -1;
    KeAcquireSpinLock(&D->TxLock, &Irql);
    if (D->TxOpen)
        Done = HwSend(D->Channel, Frame, Bytes);
    if (Done > 0) {
        D->TxPackets++;
        D->TxOctets += Bytes;
    } else if (Done < 0)
        D->TxDrops++;
    KeReleaseSpinLock(&D->TxLock, Irql);
    return Done != 0;
}

static VOID TxAdvance(NETPACKETQUEUE Object)
{
    MDM_QUEUE *Q = ModemQueue(Object);
    MDM_DEVICE *D = Q->Device;
    NET_RING *Packets = NetRingCollectionGetPacketRing(Q->Rings);
    NET_RING *Fragments = NetRingCollectionGetFragmentRing(Q->Rings);
    BOOLEAN Sent = FALSE;
    while (Packets->NextIndex != Packets->EndIndex) {
        const NET_PACKET *Packet = NetRingGetPacketAtIndex(Packets, Packets->NextIndex);
        ULONG Bytes = T70CopyTxPacket(Packet, Fragments, &Q->VirtualAddress, Q->Frame, IP_MTU);
        if (Bytes) {
            Sent = TRUE;
            if (!SendPacket(D, Q->Frame, Bytes))
                break;
        }
        T70ReturnTxPacket(Packets, Fragments, Packet);
    }
    if (Sent && !InterlockedExchange(&D->Traffic, 1))
        KeSetEvent(&D->Wake, IO_NO_INCREMENT, FALSE);
}

static VOID RxAdvance(NETPACKETQUEUE Object)
{
    MDM_QUEUE *Q = ModemQueue(Object);
    MDM_DEVICE *D = Q->Device;
    NET_RING *Packets = NetRingCollectionGetPacketRing(Q->Rings);
    NET_RING *Fragments = NetRingCollectionGetFragmentRing(Q->Rings);
    Fragments->NextIndex = Fragments->EndIndex;
    while (Packets->BeginIndex != Packets->EndIndex && Fragments->BeginIndex != Fragments->NextIndex) {
        NET_FRAGMENT *F = NetRingGetFragmentAtIndex(Fragments, Fragments->BeginIndex);
        const NET_FRAGMENT_VIRTUAL_ADDRESS *Va = NetExtensionGetFragmentVirtualAddress(&Q->VirtualAddress,
                                                                                       Fragments->BeginIndex);
        ULONG Bytes = 0;
        KIRQL Irql;
        if (!Va->VirtualAddress)
            break;
        KeAcquireSpinLock(&D->RxLock, &Irql);
        while (!Bytes && D->Read != D->Write) {
            const ULONG Slot = D->Read++ % SLOTS;
            if (D->Bytes[Slot] <= F->Capacity) {
                Bytes = D->Bytes[Slot];
                RtlCopyMemory(Va->VirtualAddress, D->Pool + Slot * SLOT_BYTES, Bytes);
            } else
                D->RxDrops++;
        }
        KeReleaseSpinLock(&D->RxLock, Irql);
        if (!Bytes)
            break;
        F->Offset = 0;
        F->ValidLength = Bytes;
        NET_PACKET *Packet = NetRingGetPacketAtIndex(Packets, Packets->BeginIndex);
        RtlZeroMemory(Packet, sizeof(*Packet));
        Packet->FragmentIndex = Fragments->BeginIndex;
        Packet->FragmentCount = 1;
        Packet->Layout.Layer2Type = NetPacketLayer2TypeNull;
        Fragments->BeginIndex = NetRingIncrementIndex(Fragments, Fragments->BeginIndex);
        Packets->BeginIndex = NetRingIncrementIndex(Packets, Packets->BeginIndex);
    }
}

static VOID TxNotify(NETPACKETQUEUE Object, BOOLEAN Enabled)
{
    MDM_DEVICE *D = ModemQueue(Object)->Device;
    InterlockedExchange(&D->TxArmed, Enabled);
    if (Enabled)
        KeSetEvent(&D->Wake, IO_NO_INCREMENT, FALSE);
}

static VOID RxNotify(NETPACKETQUEUE Object, BOOLEAN Enabled)
{
    MDM_DEVICE *D = ModemQueue(Object)->Device;
    InterlockedExchange(&D->RxArmed, Enabled);
    if (Enabled) {
        KIRQL Irql;
        KeAcquireSpinLock(&D->RxLock, &Irql);
        const BOOLEAN Have = D->Read != D->Write;
        KeReleaseSpinLock(&D->RxLock, Irql);
        if (Have && InterlockedExchange(&D->RxArmed, 0))
            NetRxQueueNotifyMoreReceivedPacketsAvailable(Object);
    }
}

static VOID TxCancel(NETPACKETQUEUE Object)
{
    const NET_RING_COLLECTION *Rings = ModemQueue(Object)->Rings;
    NET_RING *Packets = NetRingCollectionGetPacketRing(Rings);
    NET_RING *Fragments = NetRingCollectionGetFragmentRing(Rings);
    Packets->NextIndex = Packets->BeginIndex = Packets->EndIndex;
    Fragments->NextIndex = Fragments->BeginIndex = Fragments->EndIndex;
}

static VOID RxCancel(NETPACKETQUEUE Object)
{
    const NET_RING_COLLECTION *Rings = ModemQueue(Object)->Rings;
    NET_RING *Packets = NetRingCollectionGetPacketRing(Rings);
    NET_RING *Fragments = NetRingCollectionGetFragmentRing(Rings);
    while (Packets->BeginIndex != Packets->EndIndex) {
        NetRingGetPacketAtIndex(Packets, Packets->BeginIndex)->Ignore = 1;
        Packets->BeginIndex = NetRingIncrementIndex(Packets, Packets->BeginIndex);
    }
    Fragments->NextIndex = Fragments->BeginIndex = Fragments->EndIndex;
}

static VOID QueueCleanup(WDFOBJECT Object)
{
    MDM_QUEUE *Q = ModemQueue(Object);
    MDM_DEVICE *D = Q->Device;
    KIRQL Irql;
    if (!D)
        return;
    KeAcquireSpinLock(&D->ObjectLock, &Irql);
    NETPACKETQUEUE *Slot = Q->Rx ? &D->RxQueue : &D->TxQueue;
    if (*Slot == (NETPACKETQUEUE)Object) {
        *Slot = NULL;
        InterlockedExchange(Q->Rx ? &D->RxArmed : &D->TxArmed, 0);
    }
    KeReleaseSpinLock(&D->ObjectLock, Irql);
}

static NTSTATUS InitQueue(NETADAPTER Adapter, NETPACKETQUEUE Queue, BOOLEAN Rx)
{
    MDM_QUEUE *Q = ModemQueue(Queue);
    NET_EXTENSION_QUERY Query;
    KIRQL Irql;
    Q->Rx = Rx;
    Q->Rings = Rx ? NetRxQueueGetRingCollection(Queue) : NetTxQueueGetRingCollection(Queue);
    NET_EXTENSION_QUERY_INIT(&Query, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    if (Rx)
        NetRxQueueGetExtension(Queue, &Query, &Q->VirtualAddress);
    else
        NetTxQueueGetExtension(Queue, &Query, &Q->VirtualAddress);
    if (!Q->VirtualAddress.Enabled)
        return STATUS_NOT_SUPPORTED;
    Q->Device = ModemAdapter(Adapter)->Device;
    KeAcquireSpinLock(&Q->Device->ObjectLock, &Irql);
    *(Rx ? &Q->Device->RxQueue : &Q->Device->TxQueue) = Queue;
    KeReleaseSpinLock(&Q->Device->ObjectLock, Irql);
    return STATUS_SUCCESS;
}

static NTSTATUS CreateTx(NETADAPTER Adapter, NETTXQUEUE_INIT *Init)
{
    NET_PACKET_QUEUE_CONFIG Config;
    WDF_OBJECT_ATTRIBUTES Attributes;
    NETPACKETQUEUE Queue;
    NET_PACKET_QUEUE_CONFIG_INIT(&Config, TxAdvance, TxNotify, TxCancel);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, MDM_QUEUE);
    Attributes.EvtCleanupCallback = QueueCleanup;
    NTSTATUS Status = NetTxQueueCreate(Init, &Attributes, &Config, &Queue);
    return NT_SUCCESS(Status) ? InitQueue(Adapter, Queue, FALSE) : Status;
}

static NTSTATUS CreateRx(NETADAPTER Adapter, NETRXQUEUE_INIT *Init)
{
    NET_PACKET_QUEUE_CONFIG Config;
    WDF_OBJECT_ATTRIBUTES Attributes;
    NETPACKETQUEUE Queue;
    NET_PACKET_QUEUE_CONFIG_INIT(&Config, RxAdvance, RxNotify, RxCancel);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, MDM_QUEUE);
    Attributes.EvtCleanupCallback = QueueCleanup;
    NTSTATUS Status = NetRxQueueCreate(Init, &Attributes, &Config, &Queue);
    return NT_SUCCESS(Status) ? InitQueue(Adapter, Queue, TRUE) : Status;
}

static VOID AdapterCleanup(WDFOBJECT Object)
{
    MDM_DEVICE *D = ModemAdapter(Object)->Device;
    KIRQL Irql;
    if (!D)
        return;
    KeAcquireSpinLock(&D->ObjectLock, &Irql);
    if (D->Adapter == (NETADAPTER)Object)
        D->Adapter = NULL;
    KeReleaseSpinLock(&D->ObjectLock, Irql);
}

static NTSTATUS CreateAdapter(WDFDEVICE Device, NETADAPTER_INIT *Init)
{
    MDM_DEVICE *D = ModemDevice(Device);
    NET_ADAPTER_DATAPATH_CALLBACKS Datapath;
    WDF_OBJECT_ATTRIBUTES Attr;
    NETADAPTER Adapter;
    KIRQL Irql;
    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&Datapath, CreateTx, CreateRx);
    NetAdapterInitSetDatapathCallbacks(Init, &Datapath);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, MDM_ADAPTER);
    Attr.EvtCleanupCallback = AdapterCleanup;
    NTSTATUS Status = NetAdapterCreate(Init, &Attr, &Adapter);
    if (NT_SUCCESS(Status))
        Status = MbbAdapterInitialize(Adapter);
    if (!NT_SUCCESS(Status))
        return Status;
    if (MbbAdapterGetSessionId(Adapter) >= SESSIONS)
        return STATUS_NOT_SUPPORTED;
    ModemAdapter(Adapter)->Device = D;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES Link;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&Link, 50000000ULL, 150000000ULL);
    NetAdapterSetLinkLayerCapabilities(Adapter, &Link);
    NetAdapterSetLinkLayerMtuSize(Adapter, IP_MTU);
    NET_ADAPTER_TX_CAPABILITIES Tx;
    NET_ADAPTER_TX_CAPABILITIES_INIT(&Tx, 1);
    NET_ADAPTER_RX_CAPABILITIES Rx;
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&Rx, IP_MTU, 1);
    NetAdapterSetDataPathCapabilities(Adapter, &Tx, &Rx);
    SetLink(Adapter, FALSE);
    KeAcquireSpinLock(&D->ObjectLock, &Irql);
    const BOOLEAN Free = D->Adapter == NULL;
    if (Free)
        D->Adapter = Adapter;
    KeReleaseSpinLock(&D->ObjectLock, Irql);
    if (!Free)
        return STATUS_OBJECT_NAME_COLLISION;
    Status = NetAdapterStart(Adapter);
    if (NT_SUCCESS(Status)) {
        InterlockedExchange(&D->LinkChanged, 1);
        Publish(D);
    }
    return Status;
}

static void ModemState(MDM_DEVICE *D, MBIM_CORE_MODEM_STATE State)
{
    WdfWaitLockAcquire(D->ControlLock, NULL);
    InterlockedExchange(&D->Ready, State == MbimModemReady);
    MbimCoreSetModemState(&D->Mbim, State, NowMs());
    WdfWaitLockRelease(D->ControlLock);
    Publish(D);
}

static void Pause(MDM_DEVICE *D, ULONG Microseconds)
{
    LARGE_INTEGER Interval;
    Interval.QuadPart = -10LL * Microseconds;
    (void)KeWaitForSingleObject(&D->Wake, Executive, KernelMode, FALSE, &Interval);
}

static void Record(MDM_DEVICE *D, const MBIM_CORE_SNAPSHOT *Now)
{
    WDFKEY Key;
    DECLARE_CONST_UNICODE_STRING(Name, L"State");
    if (Now->RadioWanted != D->RadioSaved) {
        D->RadioSaved = Now->RadioWanted != 0;
        Save(L"RadioOff", !D->RadioSaved, FALSE);
    }
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
        (void)WdfRegistryAssignValue(Key, &Name, REG_BINARY, sizeof(*Now), (PVOID)Now);
        WdfRegistryClose(Key);
    }
}

static BOOLEAN Serve(MDM_DEVICE *D)
{
    const uint64_t Start = NowMs();
    uint64_t Busy = 0, Looked = 0;
    MBIM_CORE_SNAPSHOT Last = {0}, Now;
    BOOLEAN Fine = FALSE, Fast = FALSE, Good = TRUE;
    while (D->Active) {
        WdfWaitLockAcquire(D->ControlLock, NULL);
        const int Done = HwPoll();
        if (Done >= 0)
            MbimCoreTick(&D->Mbim, NowMs());
        MbimCoreGetSnapshot(&D->Mbim, &Now);
        WdfWaitLockRelease(D->ControlLock);
        const uint64_t T = NowMs();
        if (Done < 0 || (!D->Ready && T - Start > 30000)) {
            Good = FALSE;
            break;
        }
        if (!D->Ready && HwUp())
            ModemState(D, MbimModemReady);
        Publish(D);
        NotifyQueues(D);
        if (T - Looked >= 1000) {
            Looked = T;
            if (!RtlEqualMemory(&Now, &Last, sizeof(Now)))
                Record(D, &Now);
            Last = Now;
            if (!Fine && T - Start > 60000) {
                Fine = TRUE;
                Save(L"Starts", 0, FALSE);
            }
        }
        if (Done > 0 || InterlockedExchange(&D->Traffic, 0))
            Busy = T;
        const BOOLEAN Want = Busy != 0 && T - Busy < 300;
        if (Want != Fast) {
            Fast = Want;
            (void)ExSetTimerResolution(10000, Fast);
        }
        Pause(D, Fast ? 500 : 10000);
    }
    if (Fast)
        (void)ExSetTimerResolution(0, FALSE);
    return Good;
}

static VOID ModemThread(PVOID Context)
{
    MDM_DEVICE *D = Context;
    const HWCB Callbacks = {D, AtReceive, PacketArrived};
    const ULONG Starts = Setting(L"Starts", 0);
    BOOLEAN Good = FALSE, Again = FALSE;
    KIRQL Irql;
    if (Starts < 3) {
        Save(L"Starts", Starts + 1, TRUE);
        for (ULONG Try = 0; D->Active && !(Good = (BOOLEAN)HwOpen(&Callbacks)) && Try < 60; Try++)
            Pause(D, 1000000);
        if (Good) {
            Good = (BOOLEAN)HwStart(&D->Active);
            if (Good) {
                Good = Serve(D);
                Again = !Good;
            }
            ModemState(D, D->Active ? MbimModemFailed : MbimModemOff);
            KeAcquireSpinLock(&D->TxLock, &Irql);
            InterlockedExchange(&D->TxOpen, 0);
            KeReleaseSpinLock(&D->TxLock, Irql);
            HwClose();
            if (!D->Active)
                Save(L"Starts", 0, FALSE);
        }
    }
    if (D->Active) {
        ModemState(D, MbimModemFailed);
        WdfDeviceSetFailed(D->Device, Again ? WdfDeviceFailedAttemptRestart : WdfDeviceFailedNoRestart);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS PrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    MBB_DEVICE_MBIM_PARAMETERS Params;
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);
    MBB_DEVICE_MBIM_PARAMETERS_INIT(&Params, MbbMbimVersion1Dot0, CONTROL_MTU, MbbMbimExtendedVersion1Dot0);
    MbbDeviceSetMbimParameters(Device, &Params);
    return STATUS_SUCCESS;
}

static NTSTATUS StartDevice(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    MDM_DEVICE *D = ModemDevice(Device);
    OBJECT_ATTRIBUTES Attributes;
    UNREFERENCED_PARAMETER(PreviousState);
    InterlockedExchange(&D->Active, 1);
    ModemState(D, MbimModemBooting);
    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS Status = PsCreateSystemThread(&D->Thread, SYNCHRONIZE, &Attributes, NULL, NULL, ModemThread, D);
    if (!NT_SUCCESS(Status)) {
        D->Thread = NULL;
        InterlockedExchange(&D->Active, 0);
    }
    return Status;
}

static NTSTATUS StopDevice(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    MDM_DEVICE *D = ModemDevice(Device);
    UNREFERENCED_PARAMETER(TargetState);
    InterlockedExchange(&D->Active, 0);
    KeSetEvent(&D->Wake, IO_NO_INCREMENT, FALSE);
    if (D->Thread) {
        (void)ZwWaitForSingleObject(D->Thread, FALSE, NULL);
        (void)ZwClose(D->Thread);
        D->Thread = NULL;
    }
    ModemState(D, MbimModemOff);
    return STATUS_SUCCESS;
}

static VOID DeviceCleanup(WDFOBJECT Object)
{
    MDM_DEVICE *D = ModemDevice(Object);
    if (D->Pool)
        ExFreePoolWithTag(D->Pool, 'mdwM');
    if (D->Bytes)
        ExFreePoolWithTag(D->Bytes, 'mdwM');
    D->Pool = NULL;
    D->Bytes = NULL;
    (void)InterlockedCompareExchangePointer(&Owner, NULL, Object);
}

static NTSTATUS AddDevice(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_OBJECT_ATTRIBUTES Attr;
    WDFDEVICE Device;
    UNREFERENCED_PARAMETER(Driver);
    NTSTATUS Status = NetDeviceInitConfig(Init);
    if (NT_SUCCESS(Status))
        Status = MbbDeviceInitConfig(Init);
    if (!NT_SUCCESS(Status))
        return Status;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Pnp);
    Pnp.EvtDevicePrepareHardware = PrepareHardware;
    Pnp.EvtDeviceD0Entry = StartDevice;
    Pnp.EvtDeviceD0Exit = StopDevice;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &Pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, MDM_DEVICE);
    Attr.ExecutionLevel = WdfExecutionLevelPassive;
    Attr.SynchronizationScope = WdfSynchronizationScopeNone;
    Attr.EvtCleanupCallback = DeviceCleanup;
    Status = WdfDeviceCreate(&Init, &Attr, &Device);
    if (!NT_SUCCESS(Status))
        return Status;

    if (InterlockedCompareExchangePointer(&Owner, Device, NULL))
        return STATUS_DEVICE_BUSY;
    MDM_DEVICE *D = ModemDevice(Device);
    D->Device = Device;
    KeInitializeSpinLock(&D->ObjectLock);
    KeInitializeSpinLock(&D->RxLock);
    KeInitializeSpinLock(&D->TxLock);
    KeInitializeEvent(&D->Wake, SynchronizationEvent, FALSE);
    D->Pool = ExAllocatePool2(POOL_FLAG_NON_PAGED, SLOTS * SLOT_BYTES, 'mdwM');
    D->Bytes = ExAllocatePool2(POOL_FLAG_NON_PAGED, SLOTS * sizeof(USHORT), 'mdwM');
    if (!D->Pool || !D->Bytes)
        return STATUS_INSUFFICIENT_RESOURCES;
    const ULONG RadioOff = Setting(L"RadioOff", 0);
    D->RadioSaved = !RadioOff;
    MBIM_CORE_CONFIG Mbim = {.MaxControlTransfer = CONTROL_MTU, .MaxSessions = SESSIONS, .DefaultMtu = 1428,
                             .HardwareInfo = "MediaTek MT6855", .RadioOff = RadioOff != 0};
    MBIM_CORE_IO Io = {D, AtWrite, ResponseReady, SessionChanged, PacketStats};
    MbimCoreInitialize(&D->Mbim, &Mbim, &Io);
    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = Device;
    Status = WdfWaitLockCreate(&Attr, &D->ControlLock);
    if (!NT_SUCCESS(Status))
        return Status;
    MBB_DEVICE_CONFIG Mbb;
    MBB_DEVICE_CONFIG_INIT(&Mbb, SendFragment, ReceiveFragment, SendService, CreateAdapter);
    return MbbDeviceInitialize(Device, &Mbb);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING Registry)
{
    WDF_DRIVER_CONFIG Config;
    WDF_DRIVER_CONFIG_INIT(&Config, AddDevice);
    return WdfDriverCreate(Driver, Registry, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
