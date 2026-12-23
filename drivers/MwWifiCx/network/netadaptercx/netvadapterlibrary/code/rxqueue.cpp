// Copyright (c) Microsoft Corporation. All rights reserved

#include "pch.hpp"
#include "netvadapter.h"
#include "rxqueue.h"
#include "memory.h"
#include "MwConnsys.h"

NetvRxQueue::NetvRxQueue(
    NETPACKETQUEUE Handle,
    NetvAdapter & Adapter
)
    : NetvQueue{Handle, Adapter, NetRxQueueGetRingCollection(Handle)}
{
    NET_EXTENSION_QUERY extension;

    NET_EXTENSION_QUERY_INIT(
        &extension,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
        NetExtensionTypeFragment);

    NetRxQueueGetExtension(m_handle, &extension, &VirtualAddressExtension);

    NET_EXTENSION_QUERY_INIT(
        &extension,
        NET_PACKET_EXTENSION_RSC_NAME,
        NET_PACKET_EXTENSION_RSC_VERSION_2,
        NetExtensionTypePacket);

    NetRxQueueGetExtension(m_handle, &extension, &UdpRscExtension);

    NET_EXTENSION_QUERY_INIT(
        &extension,
        NET_PACKET_EXTENSION_CHECKSUM_NAME,
        NET_PACKET_EXTENSION_CHECKSUM_VERSION_1,
        NetExtensionTypePacket);

    NetRxQueueGetExtension(m_handle, &extension, &RxXSumExtension);

    EnlQueueHandle = nullptr;
}

_Use_decl_annotations_
void
NetvRxQueue::Destroy(
    void
)
{
}

static
void
MwRxNotify(
    void * Context
)
{
    auto rx = static_cast<NetvRxQueue *>(Context);
    if (InterlockedExchange(&rx->NotifyArmed, 0) != 0)
    {
        NetRxQueueNotifyMoreReceivedPacketsAvailable(rx->m_handle);
    }
}

void
NetvRxQueue::Start(
    void
)
{
    NotifyArmed = 0;
    MwConnsysSetRxNotify(MwRxNotify, this);
}

void
NetvRxQueue::Stop(
    void
)
{
    MwConnsysSetRxNotify(nullptr, nullptr);
}

_Use_decl_annotations_
void
NetvRxQueue::Advance(
    void
)
{
    auto pr = GetPacketRing();
    auto fr = GetFragmentRing();
    UINT32 pi = pr->BeginIndex;
    UINT32 fi = fr->BeginIndex;

    while (pi != pr->EndIndex && fi != fr->EndIndex)
    {
        auto fragment = NetRingGetFragmentAtIndex(fr, fi);
        auto va = NetExtensionGetFragmentVirtualAddress(&VirtualAddressExtension, fi);
        ULONG n = MwConnsysRxPop80211(static_cast<unsigned char *>(va->VirtualAddress) + fragment->Offset,
                                      static_cast<ULONG>(fragment->Capacity - fragment->Offset));
        if (n == 0)
        {
            break;
        }
        fragment->ValidLength = n;

        auto packet = NetRingGetPacketAtIndex(pr, pi);
        packet->FragmentIndex = fi;
        packet->FragmentCount = 1;
        packet->Layout = {};
        packet->Layout.Layer2Type = NetPacketLayer2TypeIeee80211;
        packet->Layout.Layer2HeaderLength = 24;
        if (RxXSumExtension.Enabled)
        {
            auto xsum = NetExtensionGetPacketChecksum(&RxXSumExtension, pi);
            *xsum = {};
        }

        pi = NetRingIncrementIndex(pr, pi);
        fi = NetRingIncrementIndex(fr, fi);
    }
    pr->BeginIndex = pi;
    fr->BeginIndex = fi;
}

_Use_decl_annotations_
void
NetvRxQueue::Cancel(
    void
)
{
    CancelRxPackets(m_rings);
}

_Use_decl_annotations_
void
NetvRxQueue::SetNotify(
    bool NotificationEnabled
)
{
    InterlockedExchange(&NotifyArmed, NotificationEnabled ? 1 : 0);
    if (NotificationEnabled && MwConnsysRxWaiting())
    {
        MwRxNotify(this);
    }
}
