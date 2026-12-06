#pragma once
#include <cstdint>
#include <functional>

namespace billiards::bridge
{
    enum class Kind : unsigned { X = 1, Y, Z, Lobby, Join, Seats, Commit, Intent, Close, Cancel, Mode, Funds, Consent, Bet, Payout };
    struct Packet
    {
        Kind kind{};
        unsigned table{}, serial{};
        std::uint64_t data{};
        explicit operator bool() const { return table != 0; }
        bool operator==(const Packet&) const = default;
    };

    void Tick(const std::function<void(std::uint32_t, Packet)>& receive);
    void Transmit(Packet packet);
    bool Ready();
    bool Available();
    bool RequestEnableForSend();
    void MarkActivity();
    void Reset();
}
