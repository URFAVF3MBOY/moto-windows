// Copyright (c) Microsoft Corporation. All rights reserved

#include "pch.hpp"
#include "netvadapter.h"
#include "txqueue.h"
#include "MwConnsys.h"

NetvTxQueue::NetvTxQueue(
    NETPACKETQUEUE Handle,
    NetvAdapter & Adapter
) noexcept
    : NetvQueue{Handle, Adapter, NetTxQueueGetRingCollection(Handle)}
{
    NET_EXTENSION_QUERY extension;
    NET_EXTENSION_QUERY_INIT(
        &extension,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
        NetExtensionTypeFragment);

    NetTxQueueGetExtension(m_handle, &extension, &VirtualAddressExtension);

    NET_EXTENSION_QUERY_INIT(
        &extension,
        NET_PACKET_EXTENSION_GSO_NAME,
        NET_PACKET_EXTENSION_GSO_VERSION_1,
        NetExtensionTypePacket);

    NetTxQueueGetExtension(m_handle, &extension, &UsoExtension);

    EnlQueueHandle = nullptr;
}

_Use_decl_annotations_
void
NetvTxQueue::Destroy(
    void
)
{
}

void
NetvTxQueue::Start(
    void
)
{
    MwLog(1, "MwWifiCx: TX queue started\n");
}

void
NetvTxQueue::Stop(
    void
)
{
}

_Use_decl_annotations_
void
NetvTxQueue::Advance(
    void
)
{
    static unsigned char frame[1600];
    auto pr = GetPacketRing();
    auto fr = GetFragmentRing();
    UINT32 pi = pr->BeginIndex;

    while (pi != pr->EndIndex)
    {
        auto packet = NetRingGetPacketAtIndex(pr, pi);
        if (!packet->Ignore && packet->FragmentCount != 0)
        {
            ULONG len = 0;
            bool fits = true;
            for (UINT32 k = 0; k < packet->FragmentCount; k++)
            {
                UINT32 idx = NetRingAdvanceIndex(fr, packet->FragmentIndex, k);
                auto fragment = NetRingGetFragmentAtIndex(fr, idx);
                auto va = NetExtensionGetFragmentVirtualAddress(&VirtualAddressExtension, idx);
                if (len + fragment->ValidLength > sizeof(frame))
                {
                    fits = false;
                    break;
                }
                RtlCopyMemory(frame + len, static_cast<unsigned char *>(va->VirtualAddress) + fragment->Offset,
                              static_cast<size_t>(fragment->ValidLength));
                len += static_cast<ULONG>(fragment->ValidLength);
            }
            static ULONG traced;
            if (traced < 30)
            {
                traced++;
                MwLog(1, "MwWifiCx: TX packet %u: %u bytes in %u fragments, layer 2 type %u, first bytes %02x%02x\n", traced,
                      len, packet->FragmentCount, packet->Layout.Layer2Type, len >= 2 ? frame[0] : 0, len >= 2 ? frame[1] : 0);
            }
            if (fits)
            {
                if (packet->Layout.Layer2Type == NetPacketLayer2TypeEthernet)
                {
                    MwConnsysTx(frame, len);
                }
                else
                {
                    MwConnsysTx80211(frame, len);
                }
            }
        }
        if (packet->FragmentCount != 0)
        {
            fr->BeginIndex = NetRingAdvanceIndex(fr, packet->FragmentIndex, packet->FragmentCount);
        }
        pi = NetRingIncrementIndex(pr, pi);
    }
    pr->BeginIndex = pi;
}

_Use_decl_annotations_
void
NetvTxQueue::Cancel(
    void
)
{
    auto pr = GetPacketRing();
    auto fr = GetFragmentRing();
    pr->BeginIndex = pr->EndIndex;
    fr->BeginIndex = fr->EndIndex;
}

_Use_decl_annotations_
void
NetvTxQueue::SetNotify(
    bool NotificationEnabled
)
{
    UNREFERENCED_PARAMETER(NotificationEnabled);
}
