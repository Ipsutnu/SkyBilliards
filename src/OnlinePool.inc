    namespace NetworkPool
    {
        using billiards::bridge::Kind;
        using billiards::bridge::Packet;
        namespace Wire = billiards::bridge;
        constexpr auto Lease = 15s;
        constexpr auto ReconnectGrace = 10s;
        constexpr unsigned CoordinateBits = 24;
        constexpr std::uint64_t SnapshotCapability = 1ull << 34;
        // Y uses only the low 24 bits for its coordinate. A clear flag keeps legacy tables assisted.
        constexpr std::uint64_t AssistDisabled = 1ull << 24;
        constexpr std::uint64_t CoordinateMask = (1u << CoordinateBits) - 1;
        constexpr double Circle = 2 * std::numbers::pi;

        struct Member
        {
            RE::FormID actor{};
            Clock::time_point seen{};
        };

        struct Session
        {
            unsigned id{}, token{}, phase{}, cycle{}, mode{}, requestedMode{};
            bool started{}, accepting{};
            float trainingSkill{1.0f};
            unsigned betStage{}, stake{}, held{}, outcome{};
            bool settled{}, betWindow{}, reserveFailed{}, quitRequested{}, confirmation{};
            Clock::time_point quitDeadline{};
            std::array<std::optional<unsigned>, 2> funds{}, consent{};
            std::array<bool, 2> reserved{}, confirmed{};
            std::optional<unsigned> selection;
            unsigned Pot() const { return consent[0].value_or(0) + consent[1].value_or(0); }
            Clock::time_point betDeadline{}, nextFunds{};
            Clock::time_point finished{}, outOfArea{};
            RE::FormID host{};
            bool owner{};
            std::array<unsigned, 2> seats{};
            std::unordered_map<unsigned, Member> members;
            std::array<std::optional<std::uint64_t>, 3> geometry;
            std::map<unsigned, std::uint64_t> shots;
            std::optional<std::uint64_t> intent;
            unsigned applied{}, replay{};
            unsigned latestRepeats{};
            struct Snapshot
            {
                unsigned epoch{};
                std::array<std::optional<unsigned>, 17> parts{};
            } snapshot;
            std::array<unsigned, 17> snapshotOut{};
            unsigned snapshotPart{17};
            bool snapshotRequested{}, snapshotReady{};
            Clock::time_point snapshotRequestAt{}, snapshotWaitUntil{};
            Clock::time_point seen{}, requested{}, transmitAt{}, placeRetry{}, rackRetry{};
        } online;

        bool AssistAllowed()
        {
            if (online.id && !online.owner) return !(online.geometry[1].value_or(0) & AssistDisabled);
            return allowAssist.load();
        }

        struct Scene
        {
            std::optional<Table> table;
            std::optional<Game> game;
            Session session;
        };
        std::vector<Scene> scenes;
        bool background{}, followBackground{};
        constexpr float VisibleDistance = 4096.0f;
        constexpr float FollowDistance = 1200.0f;
        constexpr std::size_t VisibleLimit = 10, FollowLimit = 3;
        void UpdateScenes();
        void RemoveScenes();
        bool SelectAimedScene(RE::PlayerCharacter& player, bool select, const Scene** aimedScene,
            RE::ObjectRefHandle selected = {});

        void SwapScene(Scene& scene)
        {
            table.swap(scene.table);
            game.swap(scene.game);
            std::swap(online, scene.session);
        }

        Packet leave;
        unsigned leaveCopies{};
        Clock::time_point leaveUntil{};
        std::mt19937 random{std::random_device{}()};

        unsigned Token()
        {
            return std::uniform_int_distribution<unsigned>{1, 65535}(random);
        }

        std::uint64_t Coordinate(float position)
        {
            return static_cast<std::uint64_t>(std::llround(position * 4.0)) & CoordinateMask;
        }

        float Position(std::uint64_t value)
        {
            const auto magnitude = static_cast<int>(value & CoordinateMask);
            return static_cast<float>(magnitude - ((magnitude & (1 << 23)) ? (1 << 24) : 0)) / 4.0f;
        }

        std::uint64_t Heading(float heading)
        {
            return static_cast<unsigned>(std::llround(heading * 2048 / Circle)) & 2047u;
        }

        constexpr unsigned MaxStake = (1u << 18) - 1;
        constexpr unsigned ReservedBit = 1u << 18;
        constexpr unsigned FailedBit = 1u << 17;
        constexpr unsigned MaxBet = FailedBit - 1;
        constexpr unsigned ForfeitBit = 1u << 16;

        int Side();

        unsigned Gold()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) return 0;
            const auto inventory = player->GetInventoryCounts([](RE::TESBoundObject& form) { return form.GetFormID() == 0xF; });
            for (const auto& [item, count] : inventory) {
                if (item && item->GetFormID() == 0xF) return static_cast<unsigned>(std::max(0, count));
            }
            return 0;
        }

        void Settle(unsigned result)
        {
            if (online.settled || result < 1 || result > 3) return;
            const auto side = Side();
            const auto held = online.held;
            const unsigned credit = held && result == 1 ? held :
                side >= 0 && result == static_cast<unsigned>(side + 2) ? online.Pot() : 0;
            if (credit) {
                auto* player = RE::PlayerCharacter::GetSingleton();
                auto* gold = RE::TESForm::LookupByID<RE::TESBoundObject>(0xF);
                if (!player || !gold) return;
                player->AddObjectToContainer(gold, nullptr, static_cast<int>(credit), nullptr);
            }
            online.settled = true;
            online.outcome = result;
            online.held = 0;
            if (held || credit) Notify(result == 1 ? "SkyBilliards: wager refunded." :
                credit ? "SkyBilliards: you won the pot." : "SkyBilliards: wager lost.");
            if (held || credit) SKSE::log::warn("SkyBridge wager settled table={} result={} held={} credit={}", online.id, result, held, credit);
        }

        void Reserve()
        {
            if (Side() < 0 || online.reserved[Side()] || online.reserveFailed) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* gold = RE::TESForm::LookupByID<RE::TESBoundObject>(0xF);
            const auto before = online.stake ? Gold() : 0u;
            if (online.stake && (!player || !gold || before < online.stake)) {
                online.reserveFailed = true;
                return;
            }
            if (online.stake) {
                player->RemoveItem(gold, static_cast<int>(online.stake), RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
                const auto remaining = Gold();
                online.held = before > remaining ? before - remaining : 0;
                if (online.held != online.stake) {
                    online.reserveFailed = true;
                    return;
                }
            }
            online.reserved[Side()] = true;
            SKSE::log::warn("SkyBridge wager reserved table={} side={} gold={}", online.id, Side(), online.held);
        }

        constexpr unsigned TrainingMode = 3;

        bool WagerMatch() { return online.phase == 2 && online.mode == 0; }

        void SubmitWager(unsigned amount)
        {
            const auto side = Side();
            if (!WagerMatch() || side < 0 || online.betStage ||
                amount > MaxBet || amount > Gold()) return;
            if (!online.selection) {
                online.selection = amount;
                online.consent[side] = amount;
            } else if (online.consent[1 - side]) {
                online.confirmation = true;
                online.confirmed[side] = true;
            }
            online.transmitAt = {};
            SKSE::log::warn("SkyBridge wager selected table={} side={} amount={}", online.id, side, amount);
        }

        void Clear(bool announce)
        {
            if (online.owner && WagerMatch() && online.betStage == 2 && game && game->onlineMatch && game->match.Winner() >= 0)
                Settle(static_cast<unsigned>(game->match.Winner() + 2));
            if (WagerMatch() && !online.settled) Settle(1);
            if (announce && online.id) {
                if (online.owner) leave = {Kind::Close, online.id, 0, online.outcome};
                else if (online.token) leave = {Kind::Cancel, online.id, 0, online.token};

                if (leave) {
                    leaveCopies = 8;
                    leaveUntil = Clock::now() + 5s;
                }
            }
            if (!background) CloseWaitingWindow();
            if (online.id) SKSE::log::warn("SkyBridge session cleared table={} owner={}", online.id, online.owner);
            online = {};
        }

        int Side()
        {
            if (online.token) {
                for (int i = 0; i < 2; ++i) if (online.seats[i] == online.token) return i;
            }
            return -1;
        }

        RE::NiPointer<RE::Actor> ActorForSide(int side)
        {
            if (online.mode == TrainingMode && side == 1) return {};
            if (online.mode && side == 1) {
                if (online.mode == 2) return game->onlineSide == 0 ? game->opponent.get() : RE::NiPointer<RE::Actor>{};
                side = 0;
            }
            const auto token = online.seats[side];
            if (!token) return {};
            if (token == online.token) return RE::NiPointer<RE::Actor>{RE::PlayerCharacter::GetSingleton()};
            if (const auto member = online.members.find(token); member != online.members.end()) {
                return RE::NiPointer<RE::Actor>{RE::TESForm::LookupByID<RE::Actor>(member->second.actor)};
            }
            return {};
        }

        std::string Name(int side)
        {
            if (side == 1 && online.mode) {
                if (online.mode == 2) return game && !game->opponentName.empty() ? game->opponentName : "NPC";
                if (online.mode == TrainingMode) return "CPU";
                return "Player 2";
            }
            const auto token = online.seats[side];
            if (token && token == online.token) {
                if (auto* player = RE::PlayerCharacter::GetSingleton()) return player->GetName();
            }
            if (const auto member = online.members.find(token); member != online.members.end()) {
                if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(member->second.actor)) return actor->GetName();
            }
            return std::format("Player {}", side + 1);
        }

        void Host()
        {
            if (!table || table->remote || !Wire::Available()) {
                return;
            }
            const auto& origin = table->origin;
            if (std::max({std::abs(origin.x), std::abs(origin.y), std::abs(origin.z)}) >= 2097151.0f) {
                Notify("SkyBilliards: table outside online coordinate range.");
                return;
            }
            if (!online.id) {
                online.id = Token();
                online.owner = true;
                online.geometry = {Coordinate(origin.x) | SnapshotCapability | (std::uint64_t{table->style.Encode()} << 24), Coordinate(origin.y), Coordinate(origin.z) | (Heading(table->heading) << 24)};
                // Simulate and render the same transform on the owner and all receivers.
                table->origin = {Position(*online.geometry[0]), Position(*online.geometry[1]), Position(*online.geometry[2])};
                table->heading = static_cast<float>((*online.geometry[2] >> 24) * Circle / 2048);
                table->ref->SetPosition(table->origin);
                table->ref->SetAngle({0, 0, table->heading});
                table->ref->Update3DPosition(false);
                table->preparedVisual.reset();
                SKSE::log::warn("SkyBridge publishing table={} origin=({},{},{}) heading={}",
                    online.id, table->origin.x, table->origin.y, table->origin.z, table->heading);
            }
        }

        void FreeSeat()
        {
            SKSE::log::warn("SkyBridge vacancy closed table={} token={}", online.id, online.seats[0]);
            online.members.erase(online.seats[0]);
            online.seats = {};
            online.phase = 0;
            online.accepting = false;
            online.cycle = 3;
        }

        void Admit(unsigned token)
        {
            if (online.phase == 0) {
                online.seats[0] = token;
                online.phase = 1;
                SKSE::log::warn("SkyBridge vacancy opened table={} first={}", online.id, token);
            } else if (online.phase == 1 && online.accepting && online.seats[0] != token) {
                online.seats[1] = token;
                online.phase = 2;
                if (!background) CloseWaitingWindow();
                SKSE::log::warn("SkyBridge match accepted table={} first={} second={}", online.id, online.seats[0], token);
            }
            online.cycle = 3;
        }

        void SelectMode(unsigned mode)
        {
            if (!online.token) return;
            CloseWaitingWindow();
            if (online.owner) {
                if (online.phase != 1 || online.seats[0] != online.token) return;
                if (!mode) {
                    FreeSeat();
                    online.token = 0;
                } else {
                    online.mode = mode;
                    online.phase = 2;
                    online.cycle = 3;
                }
            } else if (mode) {
                online.requestedMode = mode;
                online.transmitAt = {};
            } else {
                leave = {Kind::Cancel, online.id, 0, online.token};
                leaveCopies = 4;
                leaveUntil = Clock::now() + 3s;
                online.token = 0;
            }
        }

        bool Interact(bool cancel)
        {
            if (!online.id) return false;
            if (cancel && online.phase == 0 && online.owner) return false;
            if (cancel && online.phase == 1 && online.token) {
                SelectMode(0);
                return true;
            }
            if (cancel && online.phase == 2 && (online.owner || Side() >= 0)) {
                if (online.owner) {
                    Clear(true);
                    if (!background) CancelInvitation();
                    ResetGame();
                    Notify("Game reset.");
                    return true;
                } else {
                    if (WagerMatch() && online.betStage == 2 && !online.settled) {
                        if (!online.quitRequested) {
                            online.quitRequested = true;
                            online.quitDeadline = Clock::now() + Lease;
                            ReleaseFocus();
                        }
                        Notify("SkyBilliards: waiting for the host to confirm your exit.");
                        return true;
                    }
                    RemoveTable(true);
                }
                Notify("SkyBilliards: online session left.");
                return true;
            }
            if (online.phase == 2) {
                if (online.quitRequested) return true;
                if (online.owner && game && game->match.Winner() >= 0) {
                    Clear(true);
                    ResetGame();
                    Host();
                    return Interact(false);
                }
                if (invitation && (!game || game->waiting) && online.mode == 2 && Side() == 0) return false;
                if (game && game->reportedModels) Focus();
                else Notify("SkyBilliards: table occupied.");
                return true;
            }
            if (cancel || online.token) return true;
            if (online.owner && online.phase == 1 && !online.accepting) {
                Notify("SkyBilliards: the first player is opening the waiting window.");
                return true;
            }
            if (game && game->match.Winner() >= 0) ResetGame(false);
            online.token = Token();
            online.requested = Clock::now();
            if (online.owner) {
                online.members[online.token] = {0x14, online.requested};
                Admit(online.token);
                if (online.phase == 1 && online.seats[0] == online.token) {
                    online.accepting = OpenWaitingWindow();
                    if (!online.accepting) SelectMode(0);
                }
            }
            SKSE::log::warn("SkyBridge requesting seat table={} token={}", online.id, online.token);
            return true;
        }

        std::uint64_t EncodeShot(unsigned number, float angle, float power)
        {
            auto a = static_cast<unsigned>(std::llround(angle * 1024 / Circle)) & 1023u;
            auto p = static_cast<unsigned>(std::clamp(std::lround(power * 511), 1L, 511L));
            return number | (std::uint64_t{a} << 16) | (std::uint64_t{p} << 26);
        }

        unsigned ShotNumber(std::uint64_t shot) { return shot & 65535; }

        bool StoreShot(std::uint64_t shot)
        {
            const auto number = ShotNumber(shot);
            if (number >= 4096 || !(shot >> 26) || !online.shots.try_emplace(number, shot).second) return false;
            online.latestRepeats = 3;
            SKSE::log::warn("SkyBridge shot committed table={} shot={} data={:X}", online.id, number, shot);
            return true;
        }

        billiards::Shot DecodeShot(std::uint64_t shot)
        {
            return {static_cast<float>(((shot >> 16) & 1023) * Circle / 1024),
                static_cast<float>(shot >> 26) / 511.0f};
        }

        bool Shoot(float angle, float power)
        {
            if (!game || Side() < 0 || online.quitRequested || online.intent || game->prediction || online.shots.contains(online.applied) || online.applied >= 4096) return false;
            const auto shot = EncodeShot(online.applied, angle, power);
            if (online.owner) return StoreShot(shot);
            const auto now = Clock::now();
            game->prediction = Game::Prediction{game->match, shot, now};
            game->onlineShot = DecodeShot(shot);
            game->angle = game->targetAngle = game->onlineShot->angle;
            game->swing = now;
            online.intent = shot;
            online.cycle = 0;
            if (Wire::Ready()) Wire::Transmit({Kind::Intent, online.id, 0, shot});
            SKSE::log::warn("SkyBridge shot intent table={} shot={} data={:X}", online.id, online.applied, shot);
            return true;
        }

        constexpr unsigned SnapshotMarker = 0x8000, SnapshotRequest = 1u << 17;

        void PrepareSnapshot()
        {
            if (!online.snapshotRequested || !game || game->waiting || game->swing ||
                game->match.Moving() || game->onlineShot || online.snapshotPart < online.snapshotOut.size()) return;
            if (online.applied >= 4096) return;
            const auto& match = game->match;
            for (unsigned i = 0; i < match.Balls().size(); ++i) {
                const auto& ball = match.Balls()[i];
                const auto x = static_cast<unsigned>(std::clamp(std::lround((ball.position.x + 64) * 8), 0L, 1023L));
                const auto y = static_cast<unsigned>(std::clamp(std::lround((ball.position.y + 32) * 4), 0L, 255L));
                online.snapshotOut[i] = x | (y << 10) | (static_cast<unsigned>(ball.pocketed) << 18);
            }
            online.snapshotOut[16] = (online.applied & 4095u) | (static_cast<unsigned>(match.Turn()) << 12) |
                (static_cast<unsigned>(match.Winner() + 1) << 13) | (static_cast<unsigned>(match.Group(0)) << 15) |
                (static_cast<unsigned>(match.Group(1)) << 17);
            online.snapshotPart = 0;
            online.snapshotRequested = false;
        }

        void ReadSnapshot(std::uint64_t data)
        {
            if (!game || Side() >= 0 || online.snapshotReady || !online.snapshotWaitUntil.time_since_epoch().count()) return;
            const unsigned index = static_cast<unsigned>(data) & 31u;
            const unsigned epoch = (static_cast<unsigned>(data) >> 5) & 1023u;
            if (index >= online.snapshot.parts.size()) return;
            if (online.snapshot.epoch != epoch) {
                online.snapshot = {};
                online.snapshot.epoch = epoch;
            }
            auto& parts = online.snapshot.parts;
            parts[index] = static_cast<unsigned>(data >> 16);
            if (!std::ranges::all_of(parts, [](const auto& part) { return part.has_value(); })) return;
            const auto state = *parts[16];
            const unsigned shot = state & 4095u;
            const int winner = static_cast<int>((state >> 13) & 3u) - 1;
            const int groupA = (state >> 15) & 3u, groupB = (state >> 17) & 3u;
            if ((shot & 1023u) != epoch || winner > 1 || groupA > 2 || groupB > 2 ||
                shot < online.applied || game->swing || game->match.Moving()) return;
            std::array<billiards::Ball, 16> balls{};
            for (unsigned i = 0; i < balls.size(); ++i) {
                const unsigned value = *parts[i];
                balls[i].position = {static_cast<float>(value & 1023u) / 8 - 64,
                    static_cast<float>((value >> 10) & 255u) / 4 - 32};
                balls[i].pocketed = (value & (1u << 18)) != 0;
                if (balls[i].pocketed) balls[i].sinkAge = billiards::Match::SinkSeconds;
            }
            game->match.RestoreRack(balls, (state >> 12) & 1u, winner, {groupA, groupB}, shot == 0);
            game->accumulator = 0.0f;
            online.applied = shot;
            online.shots.erase(online.shots.begin(), online.shots.lower_bound(shot));
            online.snapshotReady = true;
            SKSE::log::debug("SkyBridge spectator snapshot table={} next_shot={}", online.id, shot);
        }

        void ReceiveSelected(RE::FormID actor, Packet packet)
        {
            const auto now = Clock::now();
            const auto kind = packet.kind;
            const bool ownerMessage = kind == Kind::Lobby || kind == Kind::X || kind == Kind::Y || kind == Kind::Z || kind == Kind::Seats;
            if (!online.id && !table && ownerMessage) {
                online.id = packet.table;
                online.host = actor;
                online.seen = now;
                SKSE::log::warn("SkyBridge discovered table={} host={:08X}", online.id, actor);
            }
            if (packet.table != online.id) return;
            if (online.owner && kind == Kind::Join && packet.data == SnapshotRequest && online.phase == 2) {
                const auto* viewer = RE::TESForm::LookupByID<RE::Actor>(actor);
                if (table && viewer && viewer->GetPosition().GetDistance(table->origin) <= FollowDistance)
                    online.snapshotRequested = true;
                return;
            }
            if (!online.owner && actor == online.host) {
                if (kind == Kind::Commit && (ShotNumber(packet.data) & SnapshotMarker)) {
                    online.seen = now;
                    if (!background || followBackground) ReadSnapshot(packet.data);
                    return;
                }
                if (kind == Kind::Close) {
                    if (WagerMatch()) Settle(packet.data ? static_cast<unsigned>(packet.data & 3) : 1u);
                    Clear(false);
                    if (table && table->remote) RemoveTable(true);
                    else Clear(false);
                    return;
                }
                if (ownerMessage || kind == Kind::Commit) online.seen = now;
                if (kind >= Kind::X && kind <= Kind::Z) online.geometry[static_cast<unsigned>(kind) - 1] = packet.data;
                if (kind == Kind::Lobby && online.phase < 2) {
                    online.seats[0] = static_cast<unsigned>(packet.data & 65535);
                    online.phase = online.seats[0] ? 1 : 0;
                    if (online.seats[0] && (packet.data & (std::uint64_t{1} << 17)))
                        online.members[online.seats[0]] = {actor, now};
                    online.accepting = online.phase == 1 && (packet.data & (1u << 16));
                    if (online.token && online.seats[0] == online.token && !online.requestedMode) {
                        if (!OpenWaitingWindow()) SelectMode(0);
                        else online.accepting = !IsTrainingWindowOpen();
                    }
                }
                if (kind == Kind::Seats) {
                    const std::array<unsigned, 2> seats{static_cast<unsigned>(packet.data & 65535),
                        static_cast<unsigned>((packet.data >> 16) & 65535)};
                    const auto mode = static_cast<unsigned>((packet.data >> 33) & 3);
                    if (!seats[0] || (mode ? seats[1] != 0 : (!seats[1] || seats[0] == seats[1]))) return;
                    if (online.phase != 2 && !background) CloseWaitingWindow();
                    online.mode = mode;
                    online.requestedMode = 0;
                    if (online.phase != 2) SKSE::log::warn("SkyBridge seats table={} first={} second={}", online.id, seats[0], seats[1]);
                    online.seats = seats;
                    if (packet.data & (std::uint64_t{1} << 32)) online.members[seats[0]] = {actor, now};
                    online.phase = 2;
                    if (online.token && Side() < 0) online.token = 0;
                }
                if (WagerMatch() && kind == Kind::Bet) {
                    online.seen = now;
                    const unsigned stage = 1 + static_cast<unsigned>(packet.data >> 34);
                    const auto side = Side();
                    const std::array<unsigned, 2> stakes{static_cast<unsigned>(packet.data) & MaxBet,
                        static_cast<unsigned>(packet.data >> 17) & MaxBet};
                    if (stage >= online.betStage && (side < 0 ||
                        (online.confirmation && online.consent[side] == stakes[side] &&
                        online.consent[1 - side] == stakes[1 - side]))) {
                        online.consent = {stakes[0], stakes[1]};
                        if (side >= 0) {
                            online.stake = stakes[side];
                            Reserve();
                        }
                        online.betStage = side < 0 || online.reserved[side] ? stage : 1;
                    }
                }
                if (WagerMatch() && kind == Kind::Payout) {
                    online.seen = now;
                    Settle(static_cast<unsigned>(packet.data));
                }
                if (kind == Kind::Commit && StoreShot(packet.data)) {
                    if (online.intent && ShotNumber(*online.intent) == ShotNumber(packet.data)) online.intent.reset();
                }
            }
            if (kind == Kind::Join && (packet.data & 65535) && packet.data < (1u << 17)) {
                if (online.members.size() >= 32 && !online.members.contains(static_cast<unsigned>(packet.data))) return;
                const auto token = static_cast<unsigned>(packet.data & 65535);
                auto [entry, added] = online.members.try_emplace(token, Member{actor, now});
                if (entry->second.actor != actor) return;
                entry->second.seen = now;
                if (added) SKSE::log::warn("SkyBridge player table={} actor={:08X} token={}", online.id, actor, token);
                if (online.owner && online.phase < 2 && actor != 0x14) {
                    if (online.seats[0] == token) online.accepting = (packet.data & (1u << 16)) != 0;
                    if (!online.seats[0] || online.members.at(online.seats[0]).actor != actor) Admit(token);
                }
            }
            if (WagerMatch() && (kind == Kind::Funds || kind == Kind::Consent)) {
                const auto token = static_cast<unsigned>(packet.data & 65535);
                const auto seat = std::ranges::find(online.seats, token);
                const auto member = online.members.find(token);
                const bool sourceIsHost = !online.owner && actor == online.host && (kind == Kind::Funds || token != online.token);
                if (!token || seat == online.seats.end() ||
                    (!sourceIsHost && (member == online.members.end() || member->second.actor != actor))) return;
                const auto side = static_cast<unsigned>(seat - online.seats.begin());
                const auto gold = static_cast<unsigned>(packet.data >> 16);
                if (kind == Kind::Funds && gold <= MaxStake) {
                    if (!sourceIsHost) member->second.seen = now;
                    online.funds[side] = gold;
                } else if (kind == Kind::Consent) {
                    if (!sourceIsHost) member->second.seen = now;
                    const unsigned amount = gold & MaxBet;
                    if (online.owner && online.betStage == 1 && (gold & ReservedBit)) {
                        if (gold & FailedBit) online.reserveFailed = true;
                        else if (online.consent[side] == amount) online.reserved[side] = true;
                    } else if (!online.betStage && !(gold & ReservedBit) &&
                        (!online.consent[side] || online.consent[side] == amount)) {
                        online.consent[side] = amount;
                        if (gold & FailedBit) online.confirmed[side] = true;
                    }
                }
                return;
            }
            if (!online.owner) return;
            if (kind == Kind::Mode || kind == Kind::Cancel) {
                const auto token = static_cast<unsigned>(packet.data & 65535);
                const auto member = online.members.find(token);
                if (!token || member == online.members.end() || member->second.actor != actor) return;
                if (kind == Kind::Mode && online.phase == 1 && token == online.seats[0]) {
                    const auto mode = static_cast<unsigned>(packet.data >> 16);
                    if (mode >= 1 && mode <= TrainingMode) {
                        member->second.seen = now;
                        online.mode = mode;
                        online.phase = 2;
                        online.cycle = 3;
                    }
                } else if (kind == Kind::Cancel && std::ranges::find(online.seats, token) != online.seats.end()) {
                    if (online.phase == 1) FreeSeat();
                    else {
                        if (WagerMatch() && online.betStage == 2 && (packet.data & ForfeitBit)) {
                            const unsigned winner = token == online.seats[0] ? 3u : 2u;
                            Settle(winner);
                        }
                        Clear(true);
                        if (!background) CancelInvitation();
                        ResetGame();
                    }
                }
                return;
            }
            if (kind != Kind::Intent || !game || !game->onlineMatch || game->match.Moving() ||
                game->swing || game->match.Winner() >= 0 || ShotNumber(packet.data) != online.applied) return;
            const auto member = online.members.find(online.seats[online.mode ? 0 : game->match.Turn()]);
            if (member != online.members.end() && member->second.actor == actor && StoreShot(packet.data))
                member->second.seen = now;
        }

        void AttachGame()
        {
            if (!game) return;
            game->onlineMatch = true;
            game->onlineSide = Side();
            game->onlineControlsBoth = online.mode == 1 && Side() == 0;
            SKSE::log::warn("SkyBridge rack ready table={} local_side={} mode={}", online.id, game->onlineSide, online.mode);
        }

        void Receive(RE::FormID actor, Packet packet)
        {
            if (packet.table == online.id && (online.owner || actor == online.host ||
                    (packet.kind != Kind::X && packet.kind != Kind::Y && packet.kind != Kind::Z &&
                     packet.kind != Kind::Lobby && packet.kind != Kind::Seats))) {
                ReceiveSelected(actor, packet);
                return;
            }
            auto it = std::ranges::find_if(scenes, [&](const Scene& scene) {
                return scene.session.id == packet.table && (scene.session.owner || scene.session.host == actor);
            });
            if (it == scenes.end()) {
                if (packet.kind < Kind::X || packet.kind > Kind::Z || scenes.size() >= 32) return;
                scenes.emplace_back();
                it = std::prev(scenes.end());
                it->session.id = packet.table;
                it->session.host = actor;
                it->session.seen = Clock::now();
            }
            background = true;
            followBackground = it->game.has_value();
            SwapScene(*it);
            ReceiveSelected(actor, packet);
            SwapScene(*it);
            background = followBackground = false;
        }

        void TickSelected()
        {
            if ((!background || followBackground) && (online.phase == 2 || (online.phase == 1 && Side() == 0))) Wire::MarkActivity();
            const auto now = Clock::now();
            if (leave && now >= leaveUntil) { leave = {}; leaveCopies = 0; }
            if (leaveCopies && Wire::Ready()) {
                Wire::Transmit(leave);
                if (!--leaveCopies) leave = {};
                return;
            }
            if (!online.id && table && !table->remote && !placement && !leaveCopies && Wire::Available()) Host();
            if (!online.id) return;
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || !player->GetParentCell() || player->IsDead()) return;
            if (!online.owner && now - online.seen > Lease + ReconnectGrace) {
                SKSE::log::warn("SkyBridge table lease expired table={}", online.id);
                if (table && table->remote) RemoveTable(true);
                else Clear(false);
                return;
            }
            if (WagerMatch()) {
                const auto side = Side();
                if (online.betDeadline == Clock::time_point{}) online.betDeadline = now + 90s;
                if (side >= 0 && !online.betStage && now >= online.nextFunds) {
                    online.funds[side] = std::min(Gold(), MaxStake);
                    online.nextFunds = now + 1s;
                }
                if (side >= 0 && !online.betStage && !online.betWindow) {
                    online.betWindow = OpenOnlineWagerWindow();
                    if (!online.betWindow) {
                        Notify("SkyBilliards: online wager window unavailable.");
                        Interact(true);
                        return;
                    }
                }
                if (side >= 0 && online.betWindow && online.betStage < 2) {
                    const auto a = online.funds[side].value_or(0);
                    const auto b = online.funds[1 - side];
                    RefreshOnlineWagerWindow(static_cast<int>(a), b ? static_cast<int>(*b) : -1,
                        static_cast<int>(std::min(a, MaxBet)), online.betStage != 0,
                        online.selection.has_value(), online.confirmation,
                        online.consent[1 - side] ? static_cast<int>(*online.consent[1 - side]) : -1);
                }
                if (online.owner && !online.betStage && online.confirmed[0] && online.confirmed[1]) {
                    online.stake = side >= 0 ? online.consent[side].value_or(0) : 0;
                    online.betStage = 1;
                    online.betDeadline = now + 20s;
                }
                if (online.owner && online.betStage == 1) {
                    if (side >= 0) Reserve();
                    if (online.reserved[0] && online.reserved[1]) online.betStage = 2;
                }
                if (online.betStage < 2 && (now >= online.betDeadline || (online.owner && online.reserveFailed))) {
                    Clear(true);
                    ResetGame();
                    Notify("SkyBilliards: wager cancelled. Reserved gold refunded.");
                    return;
                }
                if (online.betStage == 2 && side >= 0 && !background) CloseWaitingWindow();
            }
            // Waiting clients use the regular rack and reuse it when play begins.
            if (table && (!background || followBackground) && online.phase == 1 && online.accepting && !game) {
                if (now >= online.rackRetry) {
                    online.rackRetry = now + 3s;
                    StartGame({}, 1.0f, {}, std::nullopt, false, true);
                }
            } else if (online.phase == 0 && game && game->waiting && !invitation) {
                ResetGame();
            }
            if (online.phase == 2 && table && (!background || followBackground) && !online.started && (!WagerMatch() || online.betStage == 2)) {
                online.started = true;
                if (!background) CloseWaitingWindow();
                if (online.mode == 2 && Side() == 0) {
                    invitation.emplace();
                    CallNpc();
                } else {
                    if (online.mode == TrainingMode) StartGame("CPU", online.trainingSkill);
                    else StartGame();
                    AttachGame();
                    if (!game) online.started = false;
                    else if (!online.owner && Side() < 0 && (online.geometry[0].value_or(0) & SnapshotCapability)) {
                        online.snapshotWaitUntil = now + 24s;
                        online.snapshotRequestAt = {};
                        online.snapshot = {};
                        online.snapshotReady = false;
                    }
                }
            }
            if (online.owner && online.phase == 1 && online.seats[0] &&
                online.seats[0] != online.token && now - online.members.at(online.seats[0]).seen > Lease) FreeSeat();
            if (online.owner && online.phase == 2 && (!game || game->match.Winner() < 0)) {
                for (auto seat : online.seats) {
                    if (seat && seat != online.token && now - online.members.at(seat).seen > Lease + ReconnectGrace) {
                        SKSE::log::warn("SkyBridge player lease expired table={} token={}", online.id, seat);
                        Clear(true);
                        if (!background) CancelInvitation();
                        ResetGame();
                        Notify("SkyBilliards: online opponent disconnected.");
                        return;
                    }
                }
            }
            if (online.owner && game && game->onlineMatch && game->match.Winner() >= 0) {
                if (online.finished == Clock::time_point{}) {
                    online.finished = now;
                    if (WagerMatch()) Settle(static_cast<unsigned>(game->match.Winner() + 2));
                }
                if (now - online.finished >= 20s) {
                    Clear(true);
                    ResetGame();
                    return;
                }
            }
            if (online.quitRequested) {
                if (now >= online.quitDeadline) {
                    Notify("SkyBilliards: departure unconfirmed. Wager refunded.");
                    RemoveTable(true);
                } else if (Wire::Ready()) {
                    Wire::Transmit({Kind::Cancel, online.id, 0, online.token | ForfeitBit});
                }
                return;
            }
            if (!Wire::Ready()) return;
            if (!online.owner && game && game->onlineMatch && Side() < 0 && !online.snapshotReady &&
                now < online.snapshotWaitUntil && now >= online.snapshotRequestAt) {
                Wire::Transmit({Kind::Join, online.id, 0, SnapshotRequest});
                online.snapshotRequestAt = now + 5s;
                return;
            }
            if (online.owner) {
                if (WagerMatch()) {
                    const auto slot = online.cycle % 8;
                    if (online.outcome && slot == 6) {
                        ++online.cycle;
                        Wire::Transmit({Kind::Payout, online.id, 0, online.outcome});
                        return;
                    }
                    if (online.betStage && (slot == 5 || (!online.outcome && online.shots.empty() && slot == 7))) {
                        ++online.cycle;
                        Wire::Transmit({Kind::Bet, online.id, 0, online.consent[0].value_or(0) |
                            (std::uint64_t{online.consent[1].value_or(0)} << 17) |
                            (std::uint64_t{online.betStage - 1} << 34)});
                        return;
                    }
                    if (!online.betStage && slot >= 4) {
                        const auto index = slot % 2;
                        const auto value = slot >= 6 ? online.consent[index] : online.funds[index];
                        if (value) {
                            ++online.cycle;
                            Wire::Transmit({slot >= 6 ? Kind::Consent : Kind::Funds, online.id, 0,
                                online.seats[index] | (std::uint64_t{*value} << 16)});
                            return;
                        }
                    }
                }
                if (online.phase == 2 && !online.shots.empty() && online.latestRepeats) {
                    --online.latestRepeats;
                    Wire::Transmit({Kind::Commit, online.id, 0, online.shots.rbegin()->second});
                    return;
                }
                PrepareSnapshot();
                const auto slot = online.cycle++ % 8;
                // Seats has a legacy flag for the host on seat zero only.
                // Announce the host's token through the existing Join packet for seat one.
                if (slot == 4 && online.phase == 2 && online.token && online.token == online.seats[1]) {
                    Wire::Transmit({Kind::Join, online.id, 0, online.token});
                    return;
                }
                if (slot >= 4 && online.snapshotPart < online.snapshotOut.size()) {
                    const unsigned part = online.snapshotPart++;
                    const unsigned epoch = online.snapshotOut[16] & 1023u;
                    Wire::Transmit({Kind::Commit, online.id, 0,
                        SnapshotMarker | (epoch << 5) | part | (std::uint64_t{online.snapshotOut[part]} << 16)});
                    return;
                }
                if (slot >= 5 && !online.shots.empty()) {
                    const auto it = online.shots.lower_bound(online.replay);
                    const auto shot = it == online.shots.end() ? online.shots.begin() : it;
                    online.replay = shot->first + 1;
                    Wire::Transmit({Kind::Commit, online.id, 0, shot->second});
                } else if (slot < 3) {
                    const auto options = slot == 1 && !allowAssist.load() ? AssistDisabled : 0;
                    Wire::Transmit({static_cast<Kind>(slot + 1), online.id, 0, *online.geometry[slot] | options});
                } else if (online.phase == 2) {
                    const auto seats = online.seats[0] | (std::uint64_t{online.seats[1]} << 16) |
                        (std::uint64_t{online.token == online.seats[0]} << 32) | (std::uint64_t{online.mode} << 33);
                    Wire::Transmit({Kind::Seats, online.id, 0, seats});
                } else {
                    Wire::Transmit({Kind::Lobby, online.id, 0, online.seats[0] | (std::uint64_t{online.accepting} << 16) |
                        (std::uint64_t{online.token && online.token == online.seats[0]} << 17)});
                }
            } else if (online.token && (online.phase == 2 || online.seats[0] == online.token || now - online.requested < Lease)) {
                if (WagerMatch() && Side() >= 0 && online.betStage < 2 && (++online.cycle % 4) != 0) {
                    if (online.betStage == 1 && (online.reserved[Side()] || online.reserveFailed)) {
                        const auto value = ReservedBit | (online.reserveFailed ? FailedBit : online.stake);
                        Wire::Transmit({Kind::Consent, online.id, 0, online.token | (std::uint64_t{value} << 16)});
                    } else if (online.selection && (online.cycle % 4) == 1) {
                        Wire::Transmit({Kind::Consent, online.id, 0, online.token | (std::uint64_t{*online.selection | (online.confirmation ? FailedBit : 0u)} << 16)});
                    } else if (online.funds[Side()]) {
                        Wire::Transmit({Kind::Funds, online.id, 0, online.token | (std::uint64_t{*online.funds[Side()]} << 16)});
                    }
                } else if (online.requestedMode && (++online.cycle % 4) != 0) {
                    Wire::Transmit({Kind::Mode, online.id, 0, online.token | (std::uint64_t{online.requestedMode} << 16)});
                } else if (online.intent && (++online.cycle % 4) != 0) {
                    Wire::Transmit({Kind::Intent, online.id, 0, *online.intent});
                } else if (now >= online.transmitAt) {
                    Wire::Transmit({Kind::Join, online.id, 0, online.token | (std::uint64_t{online.accepting && !online.requestedMode} << 16)});
                    online.transmitAt = now + (online.phase == 2 ? 1100ms : 350ms);
                }
            } else if (online.token) {
                online.token = 0;
                online.requestedMode = 0;
                CloseWaitingWindow();
                Notify("SkyBilliards: online join timed out.");
            }
        }

        void Tick()
        {
            Wire::Tick(Receive);
            TickSelected();
            UpdateScenes();
        }

        bool StartReceivedShot(Clock::time_point now)
        {
            if (game->prediction) {
                const auto confirmed = online.shots.find(online.applied);
                if (confirmed != online.shots.end() && confirmed->second == game->prediction->packet) {
                    SKSE::log::warn("SkyBridge predicted stroke confirmed table={} shot={} release_to_confirm_ms={}",
                        online.id, online.applied++, std::chrono::duration_cast<std::chrono::milliseconds>(
                            now - game->prediction->started).count());
                    game->prediction.reset();
                    game->onlineReleased.reset();
                    return true;
                }
                if (confirmed == online.shots.end() && now - game->prediction->started < 12s) return false;
                game->match = game->prediction->before;
                game->prediction.reset();
                game->swing.reset();
                game->onlineShot.reset();
                game->onlineReleased.reset();
                game->shotStart.reset();
                game->accumulator = 0;
                online.intent.reset();
                DrawBalls();
                SKSE::log::warn("SkyBridge predicted stroke rolled back table={} shot={} confirmed={}",
                    online.id, online.applied, confirmed != online.shots.end());
                if (confirmed == online.shots.end()) {
                    Notify("SkyBilliards: shot not confirmed. Try again.");
                    return false;
                }
            }
            if (!online.owner && Side() < 0 && !online.snapshotReady && now < online.snapshotWaitUntil) return false;
            if (!game->onlineMatch || game->match.Moving() || game->swing || game->match.Winner() >= 0) return false;
            const auto shot = online.shots.find(online.applied);
            if (shot == online.shots.end()) return false;
            const auto decoded = DecodeShot(shot->second);
            const auto power = decoded.power;
            game->angle = game->targetAngle = decoded.angle;
            game->onlineShot = decoded;
            const auto released = std::exchange(game->onlineReleased, std::nullopt);
            if (released) {
                game->swing = *released;
                SKSE::log::warn("SkyBridge local stroke table={} shot={} release_to_confirm_ms={}",
                    online.id, online.applied, std::chrono::duration_cast<std::chrono::milliseconds>(now - *released).count());
            } else {
                game->shotCharge = std::clamp((23.0f * power - 1.0f) / 22.0f, 0.0f, 1.0f);
                game->swing = now + 250ms;
                MoveCue(CueIdleGap);
            }
            game->charge.reset();
            ShowCue(true);
            SKSE::log::warn("SkyBridge replay table={} shot={} side={} angle={} power={}", online.id, online.applied++,
                game->match.Turn(), decoded.angle, power);
            return true;
        }
    }




