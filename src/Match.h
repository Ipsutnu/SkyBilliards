#pragma once
#include <array>
#include <bitset>
#include <optional>

namespace billiards
{
    struct Vec
    {
        float x{}, y{};
        Vec operator+(Vec rhs) const;
        Vec operator-(Vec rhs) const;
        Vec operator*(float scale) const;
        float Dot(Vec rhs) const;
        float Length() const;
    };

    struct Ball
    {
        Vec position{};
        Vec velocity{};
        bool pocketed{};
        Vec pocketCenter{};
        float sinkAge{};
    };

    struct Shot
    {
        float angle;
        float power;
    };

    class Match
    {
    public:
        static constexpr float HalfLength = 50;
        static constexpr float HalfWidth = 25;
        static constexpr float Radius = 10.0f / 7;
        static constexpr float SinkSeconds = 0.24f;
        static constexpr float Tick = 1.0f / 240;
        Match();
        void RestoreRack(const std::array<Ball, 16>& balls, int turn, int winner,
            std::array<int, 2> groups, bool breaking);
        void Shoot(float angle, float power);
        void ShootComputer();
        std::optional<Shot> PlanComputerShot() const;
        void Step();
        bool Moving() const { return moving_; }
        int Turn() const { return turn_; }
        int Winner() const { return winner_; }
        int Group(int player) const { return groups_[player]; }
        const auto& Balls() const { return balls_; }
    private:
        bool CanPlayEight() const;
        void FinishShot();
        void Respot(int number);
        std::array<Ball, 16> balls_{};
        std::array<int, 2> groups_{};
        std::bitset<16> sunk_{};
        int turn_{};
        int winner_{-1};
        int firstGroup_{};
        int firstContact_{-1};
        bool break_{true};
        bool moving_{};
        bool legalEight_{};
    };
}



