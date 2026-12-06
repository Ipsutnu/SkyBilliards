#pragma once
#include <cstdint>
#include <Windows.h>

namespace SkyBridge
{
    inline constexpr std::uint32_t Billiards = 13;
    inline constexpr std::uint32_t TV = 12;
    inline constexpr std::uint32_t FirstPrivateChannel = 10, LastPrivateChannel = 25;
    inline constexpr std::uint32_t FirstPublicChannel = 26, LastPublicChannel = 255;

    struct Packet
    {
        std::uint32_t kind{}, session{}, serial{}, actor{};
        std::uint64_t data{};
    };
    struct API
    {
        bool (*available)();
        bool (*ready)(std::uint32_t channel);
        bool (*send)(std::uint32_t channel, Packet packet);
        bool (*receive)(std::uint32_t channel, Packet* packet);
        void (*clear)(std::uint32_t channel);
    };
    struct API2 : API
    {
        // Call on the game thread, only for a new user-initiated send.
        bool (*requestEnableForSend)();
    };

    struct API3 : API2
    {
        // Call on the game thread for an explicit action or while a session is in use.
        void (*markActivity)(std::uint32_t channel);
    };

    struct API4 : API3
    {
        // Claim an assigned channel on the game thread. The handle is local to this process.
        // Use a stable, unique ASCII mod ID. A different ID cannot claim the same channel.
        std::uint32_t (*claimChannel)(std::uint32_t channel, const char* modId);
        bool (*channelReady)(std::uint32_t handle);
        bool (*channelSend)(std::uint32_t handle, Packet packet);
        bool (*channelReceive)(std::uint32_t handle, Packet* packet);
        void (*channelClear)(std::uint32_t handle);
    };

    enum class Priority : std::uint32_t { Discovery, Normal, Critical };

    struct API5 : API4
    {
        // Game thread. Positions in Skyrim world units. Actor 0 sets a session-wide position.
        // Refresh this hint periodically while the session is active.
        bool (*setSessionPosition)(std::uint32_t handle, std::uint32_t session, std::uint32_t actor, float x, float y, float z);
        // Optional packet.actor identifies the remote session owner for distance scheduling.
        // Priority is local to this send queue and does not change the wire format.
        bool (*sendScheduled)(std::uint32_t handle, Packet packet, Priority priority);
    };

    inline const API* Get(std::uint32_t version = 1)
    {
        const auto module = GetModuleHandleW(L"SkyBridge.dll");
        if (!module) return nullptr;
        const auto get = reinterpret_cast<const API* (*)(std::uint32_t)>(
            GetProcAddress(module, "SkyBridge_GetAPI"));
        return get ? get(version) : nullptr;
    }

    inline const API2* GetV2() { return static_cast<const API2*>(Get(2)); }
    inline const API3* GetV3() { return static_cast<const API3*>(Get(3)); }
    inline const API4* GetV4() { return static_cast<const API4*>(Get(4)); }
    inline const API5* GetV5() { return static_cast<const API5*>(Get(5)); }
}
