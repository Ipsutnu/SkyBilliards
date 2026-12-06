#include "Bridge.h"
#include "SkyBridgeAPI.h"

namespace billiards::bridge
{
    bool Available()
    {
        const auto api = SkyBridge::Get();
        return api && api->available();
    }
    bool RequestEnableForSend()
    {
        const auto api = SkyBridge::GetV2();
        return api && api->requestEnableForSend();
    }
    void MarkActivity()
    {
        if (const auto api = SkyBridge::GetV3()) api->markActivity(SkyBridge::Billiards);
    }
    bool Ready()
    {
        const auto api = SkyBridge::Get();
        return api && api->ready(SkyBridge::Billiards);
    }
    void Reset()
    {
        if (const auto api = SkyBridge::Get()) api->clear(SkyBridge::Billiards);
    }
    void Transmit(Packet packet)
    {
        if (const auto api = SkyBridge::Get())
            api->send(SkyBridge::Billiards, {static_cast<unsigned>(packet.kind), packet.table, 0, 0, packet.data});
    }
    void Tick(const std::function<void(std::uint32_t, Packet)>& receive)
    {
        const auto api = SkyBridge::Get();
        if (!api) return;
        SkyBridge::Packet packet;
        while (api->receive(SkyBridge::Billiards, &packet))
            receive(packet.actor, {static_cast<Kind>(packet.kind), packet.session, packet.serial, packet.data});
    }
}
