#include "Match.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace billiards
{
    namespace
    {
        constexpr float CenterHalfMouth = 20.0f / 7;
        constexpr float CornerMouth = 24.0f / 7;
        constexpr float CatchOffset = 16.0f / 7;
        constexpr float CornerOffset = CatchOffset * 0.70710678f;
        constexpr float CatchRadius = 2.0f;
        constexpr float RailLoss = 0.6f;
        constexpr float RollingDeceleration = 21.0f;
        constexpr float MaxSpeed = 115.0f;
        constexpr float X = Match::HalfLength;
        constexpr float Y = Match::HalfWidth;
        constexpr std::array<Vec, 6> pockets{{
            {-X-CornerOffset,-Y-CornerOffset}, {0,-Y-CatchOffset}, {X+CornerOffset,-Y-CornerOffset},
            {-X-CornerOffset,Y+CornerOffset}, {0,Y+CatchOffset}, {X+CornerOffset,Y+CornerOffset}
        }};

        struct Rail
        {
            Vec from;
            Vec to;
            Vec inward;
        };

        constexpr std::array<Rail, 6> rails{{
            {{-X+CornerMouth,-Y}, {-CenterHalfMouth,-Y}, {0,1}},
            {{CenterHalfMouth,-Y}, {X-CornerMouth,-Y}, {0,1}},
            {{-X+CornerMouth,Y}, {-CenterHalfMouth,Y}, {0,-1}},
            {{CenterHalfMouth,Y}, {X-CornerMouth,Y}, {0,-1}},
            {{-X,-Y+CornerMouth}, {-X,Y-CornerMouth}, {1,0}},
            {{X,-Y+CornerMouth}, {X,Y-CornerMouth}, {-1,0}}
        }};

        void Bounce(Ball& ball, const Rail& rail)
        {
            const Vec edge = rail.to - rail.from;
            const float along = (ball.position - rail.from).Dot(edge) / edge.Dot(edge);
            const Vec closest = rail.from + edge * std::clamp(along, 0.0f, 1.0f);
            const Vec offset = ball.position - closest;
            const float distance = offset.Length();
            if (distance >= Match::Radius) {
                return;
            }
            const bool onFace = along >= 0 && along <= 1;
            const Vec normal = onFace || distance < 0.0001f ? rail.inward : offset * (1 / distance);
            const float penetration = Match::Radius - offset.Dot(normal);
            ball.position = ball.position + normal * penetration;
            const float towards = ball.velocity.Dot(normal);
            if (towards < 0) {
                const float rebound = std::max(0.0f, -towards - RailLoss);
                ball.velocity = ball.velocity + normal * (rebound - towards);
            }
        }
        constexpr int GroupOf(int number)
        {
            if (number == 0 || number == 8) {
                return 0;
            }
            return number < 8 ? 1 : 2;
        }
    }

    Vec Vec::operator+(Vec v) const { return {x + v.x, y + v.y}; }
    Vec Vec::operator-(Vec v) const { return {x - v.x, y - v.y}; }
    Vec Vec::operator*(float k) const { return {x * k, y * k}; }
    float Vec::Dot(Vec v) const { return x * v.x + y * v.y; }
    float Vec::Length() const { return std::sqrt(Dot(*this)); }

    Match::Match()
    {
        balls_[0].position = {-180.0f / 7, 0};
        constexpr std::array rack{1, 10, 2, 11, 8, 3, 4, 12, 5, 13, 6, 14, 7, 15, 9};
        int slot = 0;
        for (int row = 0; row < 5; ++row) {
            for (int column = 0; column <= row; ++column) {
                balls_[rack[slot++]].position = {(170.0f + row * 18.0f) / 7, (2 * column - row) * 11.0f / 7};
            }
        }
    }

    bool Match::CanPlayEight() const
    {
        if (!groups_[turn_]) {
            return false;
        }
        for (int i = 1; i < 16; ++i) {
            if (GroupOf(i) == groups_[turn_] && !balls_[i].pocketed) {
                return false;
            }
        }
        return true;
    }

    void Match::RestoreRack(const std::array<Ball, 16>& balls, int turn, int winner,
        std::array<int, 2> groups, bool breaking)
    {
        *this = Match{};
        balls_ = balls;
        turn_ = turn;
        winner_ = winner;
        groups_ = groups;
        break_ = breaking;
    }

    void Match::Shoot(float angle, float power)
    {
        if (moving_ || winner_ >= 0 || !std::isfinite(angle) || !(power > 0)) {
            return;
        }
        balls_[0].velocity = Vec{std::cos(angle), std::sin(angle)} * (MaxSpeed * std::clamp(power, 1.0f / 23, 1.0f));
        sunk_.reset();
        firstGroup_ = 0;
        firstContact_ = -1;
        legalEight_ = CanPlayEight();
        moving_ = true;
    }

    void Match::ShootComputer()
    {
        if (const auto shot = PlanComputerShot()) {
            Shoot(shot->angle, shot->power);
        }
    }

    std::optional<Shot> Match::PlanComputerShot() const
    {
        const Vec cue = balls_[0].position;
        const bool eight = CanPlayEight();
        float best = std::numeric_limits<float>::infinity();
        Vec target{};
        for (int i = 1; i < 16; ++i) {
            const bool legal = eight ? i == 8 : i != 8 && (!groups_[turn_] || GroupOf(i) == groups_[turn_]);
            if (!legal || balls_[i].pocketed) {
                continue;
            }
            const Vec object = balls_[i].position;
            const float direct = 200 + (object - cue).Length();
            if (direct < best) {
                best = direct;
                target = object;
            }
            for (const Vec pocket : pockets) {
                const Vec path = pocket - object;
                const float length = path.Length();
                const Vec ghost = object - path * (2 * Radius / length);
                const Vec stroke = ghost - cue;
                const float travel = stroke.Length();
                if (travel < Radius || stroke.Dot(path) < travel * length * 0.45f ||
                    std::abs(ghost.x) > HalfLength - Radius || std::abs(ghost.y) > HalfWidth - Radius) {
                    continue;
                }
                bool blocked = false;
                for (int j = 1; j < 16; ++j) {
                    if (j == i || balls_[j].pocketed) {
                        continue;
                    }
                    const Vec offset = balls_[j].position - cue;
                    const float along = offset.Dot(stroke) / stroke.Dot(stroke);
                    if (along > 0 && along < 1 && (offset - stroke * along).Length() < 2 * Radius) {
                        blocked = true;
                        break;
                    }
                }
                const float score = travel + length;
                if (!blocked && score < best) {
                    best = score;
                    target = ghost;
                }
            }
        }
        if (std::isfinite(best)) {
            const Vec stroke = target - cue;
            return Shot{std::atan2(stroke.y, stroke.x), std::clamp(0.55f + stroke.Length() / 140, 0.55f, 0.95f)};
        }
        return std::nullopt;
    }

    void Match::Step()
    {
        if (!moving_) {
            return;
        }
        for (auto& ball : balls_) {
            if (!ball.pocketed) {
                ball.position = ball.position + ball.velocity * Tick;
            }
        }
        for (unsigned i = 0; i < balls_.size(); ++i) {
            auto& left = balls_[i];
            if (left.pocketed) {
                continue;
            }
            for (unsigned j = i + 1; j < balls_.size(); ++j) {
                auto& right = balls_[j];
                if (right.pocketed) {
                    continue;
                }
                const Vec offset = right.position - left.position;
                const float distance = offset.Length();
                if (distance >= 2 * Radius) {
                    continue;
                }
                const Vec normal = distance > 0.0001f ? offset * (1 / distance) : Vec{1, 0};
                const Vec adjustment = normal * (Radius - distance * 0.5f);
                left.position = left.position - adjustment;
                right.position = right.position + adjustment;
                const float closing = (left.velocity - right.velocity).Dot(normal);
                if (closing > 0) {
                    if (i == 0 && firstContact_ < 0) {
                        firstContact_ = static_cast<int>(j);
                    }
                    const Vec impulse = normal * closing;
                    left.velocity = left.velocity - impulse;
                    right.velocity = right.velocity + impulse;
                }
            }
        }
        bool stillMoving = false;
        for (unsigned i = 0; i < balls_.size(); ++i) {
            auto& ball = balls_[i];
            if (ball.pocketed) {
                ball.sinkAge = std::min(SinkSeconds, ball.sinkAge + Tick);
                stillMoving |= ball.sinkAge < SinkSeconds;
                continue;
            }
            for (const auto& rail : rails) {
                Bounce(ball, rail);
            }
            const auto position = ball.position;
            const bool beyondRail = std::abs(position.x) > X || std::abs(position.y) > Y;
            if (beyondRail && (std::ranges::any_of(pockets, [&](Vec pocket) {
                    return (position - pocket).Length() < CatchRadius;
                }) || std::abs(position.x) > X + 3 || std::abs(position.y) > Y + 3 ||
                ball.velocity.Length() < 0.12f)) {
                ball.pocketed = true;
                stillMoving = true;
                ball.pocketCenter = *std::ranges::min_element(pockets, {}, [&](Vec pocket) {
                    const auto offset = pocket - position;
                    return offset.Dot(offset);
                });
                ball.velocity = {};
                sunk_.set(i);
                if (!firstGroup_) {
                    firstGroup_ = GroupOf(i);
                }
                continue;
            }
            const float speed = ball.velocity.Length();
            if (speed > 0.12f) {
                ball.velocity = ball.velocity * (std::max(0.0f, speed - RollingDeceleration * Tick) / speed);
                stillMoving = true;
            } else {
                ball.velocity = {};
            }
        }
        if (!stillMoving) {
            FinishShot();
        }
    }

    void Match::FinishShot()
    {
        moving_ = false;
        const int opponent = 1 - turn_;
        const int group = groups_[turn_];
        const bool scratch = sunk_[0];
        const bool legalFirst = firstContact_ > 0 &&
            (legalEight_ ? firstContact_ == 8 : firstContact_ != 8 &&
                (!group || GroupOf(firstContact_) == group));
        if (sunk_[8]) {
            winner_ = break_ || (legalEight_ && legalFirst && !scratch) ? turn_ : opponent;
            return;
        }
        if (scratch && legalEight_) {
            winner_ = opponent;
            return;
        }

        if (!group && firstGroup_ && !scratch && legalFirst) {
            groups_[turn_] = firstGroup_;
            groups_[opponent] = 3 - firstGroup_;
        }

        bool retain = false;
        for (int i = 1; i < 16; ++i) {
            if (!sunk_[i]) {
                continue;
            }
            const int ballGroup = GroupOf(i);
            if ((scratch && !group) || ((scratch || !legalFirst) && group == ballGroup)) {
                Respot(i);
            } else if (ballGroup == groups_[turn_]) {
                retain = true;
            }
        }
        if (scratch) {
            Respot(0);
        }
        if (scratch || !legalFirst || !retain) {
            turn_ = opponent;
        }
        break_ = false;
    }

    void Match::Respot(int number)
    {
        const float start = number == 0 ? -180.0f / 7 : 170.0f / 7;
        for (int column = 0; column < 31; ++column) {
            const float x = -45 + 3 * std::fmod((start + 45) / 3 + column, 31.0f);
            for (int row = 0; row <= 12; ++row) {
                const int side = row % 2 ? -1 : 1;
                const float y = static_cast<float>((row + 1) / 2 * side * 3);
                const Vec position{x, y};
                const bool occupied = std::ranges::any_of(balls_, [&](const Ball& ball) {
                    return !ball.pocketed && (ball.position - position).Length() < 2 * Radius;
                });
                if (!occupied) {
                    balls_[number] = Ball{position};
                    return;
                }
            }
        }
    }
}



