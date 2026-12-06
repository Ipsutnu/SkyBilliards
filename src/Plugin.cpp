#include "Bridge.h"
#include <map>
#include <unordered_map>
#include "PCH.h"
#include "Match.h"


#include <Windows.h>
#include <RE/B/BSWin32KeyboardDevice.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <cmath>
#include <optional>
#include <limits>
#include <numbers>
#include <mutex>
#include <random>
#include <spdlog/sinks/basic_file_sink.h>
#include <thread>

namespace
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    using Ref = RE::NiPointer<RE::TESObjectREFR>;
    using Flags = RE::ControlMap::UEFlag;
    std::filesystem::path Ini{L"Data/SKSE/Plugins/SkyBilliards.ini"};
    constexpr float Scale = 2.0f;
    constexpr float CueChargeSeconds = 22.0f / 35;
    constexpr float CueStrikeSeconds = 2.0f / 35;
    constexpr float CuePull = 101.0f / 7;
    constexpr float CueIdleGap = 15.0f / 7;
    constexpr float CueLength = 4822.0f / 140 * 1.68f;
    constexpr auto Controls = static_cast<Flags>(
        std::to_underlying(Flags::kMovement) | std::to_underlying(Flags::kLooking) |
        std::to_underlying(Flags::kFighting) | std::to_underlying(Flags::kActivate) |
        std::to_underlying(Flags::kJumping) | std::to_underlying(Flags::kPOVSwitch) |
        std::to_underlying(Flags::kSneaking) | std::to_underlying(Flags::kVATS) |
        std::to_underlying(Flags::kWheelZoom));

    struct TableStyle
    {
        unsigned felt{}, wood{1}, balls{};
        constexpr unsigned Material() const { return felt * 4 + wood; }
        constexpr unsigned Encode() const
        {
            return felt < 3 && balls < 3 ? 1 + Material() * 3 + balls : 37 + Material() * 4 + balls;
        }
        static constexpr TableStyle Decode(unsigned code)
        {
            if (code == 0 || code > 100) return {};
            if (code <= 36) {
                const unsigned index = code - 1;
                return {index / 12, (index / 3) % 4, index % 3};
            }
            const unsigned index = code - 37;
            return {index / 16, (index / 4) % 4, index % 4};
        }
    };

    struct Table
    {
        RE::NiPoint3 origin{};
        RE::FormID cell{};
        RE::FormID owner{};
        RE::TESWorldSpace* world{};
        Ref ref;
        float height{};
        std::array<RE::TESObjectSTAT*, 6> forms{};
        Clock::time_point placed{Clock::now()};
        bool reported3D{};
        std::optional<RE::NiPoint3> previousFeet;
        Clock::time_point lastContactUpdate{Clock::now()};
        RE::TESPackage* travelPackage{};
        float heading{};
        bool remote{};
        Ref visual;
        std::optional<Clock::time_point> navCutReady;
        bool navCutReplanned{};
        RE::NiPointer<RE::NiAVObject> preparedVisual;
        Clock::time_point nextNpcContactCheck{};
        TableStyle style;
        std::array<RE::TESObjectSTAT*, 16> ballForms{};
    };

    enum class View { Aerial, Orbit, Cue, Walk };
    constexpr auto WalkControls = std::to_underlying(Flags::kMovement) |
        std::to_underlying(Flags::kJumping) | std::to_underlying(Flags::kSneaking) | std::to_underlying(Flags::kLooking) |
        std::to_underlying(Flags::kPOVSwitch);

    struct Stake
    {
        RE::FormID id{};
        int count{};
        int value{};
        std::string label;
    };

    struct Wager
    {
        std::vector<Stake> player;
        Stake npc;
    };

    struct Game
    {
        billiards::Match match;
        std::array<Ref, 16> balls;
        Ref aim;
        bool localTwoPlayer{};
        bool waiting{};
        bool blockedOpponent{};
        int auraTurn{-1};
        int auraGroup{};
        RE::FormID auraActor{};
        Clock::time_point auraRetry{};
        std::size_t pocketedBeforeShot{};

        bool onlineMatch{};
        int onlineSide{-1};
        bool onlineControlsBoth{};
        std::optional<billiards::Shot> onlineShot;
        struct Prediction
        {
            billiards::Match before;
            std::uint64_t packet;
            Clock::time_point started;
        };
        std::optional<Prediction> prediction;
        std::optional<Clock::time_point> onlineReleased;
        bool IsHumanTurn() const { return onlineMatch ? onlineControlsBoth || onlineSide == match.Turn() : localTwoPlayer || match.Turn() == 0; }
        RE::FormID owner{};
        RE::NiPointer<RE::NiNode> renderRoot;
        std::array<RE::NiPointer<RE::NiNode>, 16> ballModels;
        RE::NiPointer<RE::NiNode> cueModel;
        RE::NiPointer<RE::NiNode> cursorModel;
        RE::NiPointer<RE::NiNode> directionModel;
        billiards::Vec screenCursor{0.58f, 0.5f};
        billiards::Vec lastFelt{8, 0};
        std::array<std::optional<billiards::Vec>, 16> lastBallPosition{};
        std::array<RE::NiMatrix3, 16> roll{};
        float cueOrbit{};
        float cueSlope{0.13f};
        float cueGap{CueIdleGap};
        std::string opponentName;
        float npcSkill{1.0f};
        RE::ActorHandle opponent;
        bool pausedOpponentAI{};
        RE::NiPoint3 opponentStand{};
        std::optional<Wager> wager;
        std::optional<RE::NiPoint3> viewPosition;
        RE::NiPoint2 viewRotation{};
        Clock::time_point viewUpdated{};
        bool viewReported{};
        Clock::time_point focusAt;
        float angle{};
        float targetAngle{};
        float accumulator{};
        View view{View::Aerial};
        bool walkFirstPerson{true};
        std::optional<unsigned> walkExitFrame;
        float zoom{}, targetZoom{};
        float orbit{}, targetOrbit{};
        bool overheadFlipped{};
        float overheadRollFrom{};
        Clock::time_point overheadRollStarted{};

        float OverheadRoll(Clock::time_point now) const
        {
            const float t = std::clamp(std::chrono::duration<float>(now - overheadRollStarted).count() / 0.55f, 0.0f, 1.0f);
            return std::lerp(overheadRollFrom, overheadFlipped ? std::numbers::pi_v<float> : 0.0f,
                t * t * (3.0f - 2.0f * t));
        }
        std::optional<billiards::Shot> computerShot;
        Clock::time_point computerChargeAt{};
        bool aiming{};
        bool reportedModels{};
        Clock::time_point created{Clock::now()};
        std::optional<Clock::time_point> ballFadeIn;
        std::optional<billiards::Vec> shotStart;
        std::optional<Clock::time_point> charge;
        std::optional<Clock::time_point> swing;
        float shotCharge{};
        Clock::time_point updated{Clock::now()};
        Clock::time_point computerAt{Clock::now()};
        RE::BSTSmartPointer<RE::TESCameraState> previousCamera;
        Flags changedControls{};
    };

    enum class InvitePhase { Waiting, Approaching, Offer };

    struct Invitation
    {
        InvitePhase phase{InvitePhase::Waiting};
        RE::ActorHandle npc;
        RE::FormID lastDeclined{};
        std::string name;
        float skill{};
        std::optional<Stake> offer;
        bool overrideSent{};
        bool holdAI{};
        bool holdMovement{};
        RE::NiPoint3 holdAt{};
        Clock::time_point called;
        std::vector<Stake> stakes;

    };

    std::optional<Invitation> invitation;
    void CancelInvitation(bool keepRack = false);
    void CloseWagerWindow();

    std::optional<Table> table;
    std::optional<Game> game;
    RE::FormID savedOpponent{};
    std::uint8_t savedOpponentFlags{};
    RE::FormID legacyTableCell{};
    std::vector<RE::FormID> savedReferences;
    constexpr auto BallTransition = 650ms;
    struct DepartingBall
    {
        Ref ref;
        Clock::time_point start;
        float opacity;
    };
    std::vector<DepartingBall> departingBalls;
    struct Placement
    {
        TableStyle style;
        RE::TESWorldSpace* world{};
        std::array<Ref, 3> preview;
        Clock::time_point previewRetry{};
        RE::FormID requestedCell{};
        int lastStatus{-1};
        RE::FormID cell{};
        float heading{};
        bool valid{};
        RE::NiPoint3 origin{};
    };

    std::optional<Placement> placement;
    bool debugLogs{};
    std::atomic<bool> allowAssist{true};
    namespace NetworkPool { bool AssistAllowed(); }
    void Remove(const Ref& ref);

    RE::NiPoint3 RotateHorizontal(RE::NiPoint3 point, float heading)
    {
        const float c = std::cos(heading);
        const float s = std::sin(heading);
        return {c * point.x + s * point.y, -s * point.x + c * point.y, point.z};
    }

    RE::NiPoint3 TablePoint(RE::NiPoint3 local)
    {
        return table->origin + RotateHorizontal(local, table->heading);
    }

    void CancelPlacement()
    {
        if (!placement) {
            return;
        }
        for (auto& model : placement->preview) {
            if (model) Remove(model);
        }
        placement.reset();
    }

    std::atomic_bool active{false};
    std::atomic_bool queued{false};

    void Notify(const char* message)
    {
        RE::SendHUDMessage::ShowHUDMessage(message);
    }

    RE::NiCamera* SceneCamera()
    {
        const auto* camera = RE::PlayerCamera::GetSingleton();
        if (camera && camera->cameraRoot) {
            for (const auto& child : camera->cameraRoot->GetChildren()) {
                if (auto* lens = child ? netimmerse_cast<RE::NiCamera*>(child.get()) : nullptr) {
                    return lens;
                }
            }
        }
        return RE::Main::WorldRootCamera();
    }

    bool CameraRay(billiards::Vec cursor, RE::NiPoint3& origin, RE::NiPoint3& ray, RE::NiCamera* camera = nullptr)
    {
        if (!camera) camera = SceneCamera();
        constexpr int viewport = 2000;
        return camera && camera->WindowPointToRay(
            static_cast<int>(cursor.x * viewport), static_cast<int>((1 - cursor.y) * viewport),
            origin, ray, viewport, viewport);
    }

    void Show(const Ref& ref, bool visible)
    {
        if (ref && visible == ref->IsDisabled()) {
            if (visible) {
                ref->Enable(false);
            } else {
                ref->Disable();
            }
        }
    }

    void ShowModel(const Ref& ref, bool visible)
    {
        if (auto* model = ref->Get3D(); model && model->GetAppCulled() == visible) {
            model->SetAppCulled(!visible);
        }
    }

    void SetMeshOpacity(RE::NiAVObject& object, float opacity)
    {
        if (auto* node = object.AsNode()) {
            for (const auto& child : node->GetChildren()) {
                if (child) SetMeshOpacity(*child, opacity);
            }
        }
        auto* geometry = object.AsGeometry();
        auto* shader = geometry ? geometry->lightingShaderProp_cast() : nullptr;
        if (!shader || !geometry->GetGeometryRuntimeData().alphaProperty) {
            return;
        }
        auto& alpha = geometry->GetGeometryRuntimeData().alphaProperty;
        const bool preview = opacity < 1.0f;
        const bool changedBlend = alpha->GetAlphaBlending() != preview;
        if (changedBlend) alpha->SetAlphaBlending(preview);
        if (shader->QMaterialAlpha() != opacity) shader->SetMaterialAlpha(opacity);
        if (changedBlend) {
            shader->DoClearRenderPasses();
            shader->SetupGeometry(geometry);
        }
    }

    void ApplyModelRotation(RE::NiAVObject& model, const RE::NiMatrix3& rotation)
    {
        model.local.rotate = model.parent ? model.parent->world.rotate.Transpose() * rotation : rotation;
        RE::NiUpdateData update{};
        update.flags = RE::NiUpdateData::Flag::kDirty;
        model.Update(update);
    }

    void PrepareOpaqueVisual(RE::NiAVObject& object)
    {
        if (auto* node = object.AsNode()) {
            for (const auto& child : node->GetChildren()) {
                if (child) PrepareOpaqueVisual(*child);
            }
        }
        auto* geometry = object.AsGeometry();
        auto* shader = geometry ? geometry->lightingShaderProp_cast() : nullptr;
        if (!shader) return;
        geometry->GetGeometryRuntimeData().alphaProperty.reset();
        shader->SetMaterialAlpha(1.0f);
        shader->DoClearRenderPasses();
        shader->SetupGeometry(geometry);
    }

    RE::NiPointer<RE::NiNode> CloneVisual(const Ref& reference)
    {
        auto* source = reference->Get3D();
        auto* sourceNode = source ? source->AsNode() : nullptr;
        if (!sourceNode) {
            return {};
        }
        RE::NiPointer<RE::NiNode> visual{RE::NiNode::Create()};
        if (!visual) {
            return {};
        }
        for (const auto& child : sourceNode->GetChildren()) {
            if (!child) {
                continue;
            }
            RE::NiPointer<RE::NiObject> clone{child->Clone()};
            auto* object = clone ? netimmerse_cast<RE::NiAVObject*>(clone.get()) : nullptr;
            if (!object || object == child.get()) {
                return {};
            }
            object->SetAppCulled(false);
            visual->AttachChild(object);
        }
        return visual->GetChildren().size() ? visual : RE::NiPointer<RE::NiNode>{};
    }

    void DetachVisuals()
    {
        if (game && game->renderRoot) {
            if (auto* parent = game->renderRoot->parent) {
                parent->DetachChild(game->renderRoot.get());
            }
            game->renderRoot.reset();
            game->ballModels = {};
            game->cueModel.reset();
            game->cursorModel.reset();
            game->directionModel.reset();
        }
    }

    void SelectTurnMesh(RE::NiAVObject& root, const std::array<const char*, 3>& names, int group)
    {
        for (int i = 0; i < 3; ++i) {
            if (auto* mesh = root.GetObjectByName(RE::BSFixedString(names[i]))) mesh->SetAppCulled(i != group);
        }
    }

    struct WinnerBanner
    {
        std::string name;
        RE::NiPointer<RE::NiNode> model;
        Clock::time_point shown;
        std::optional<Clock::time_point> dismissed;
        bool loadFailed{};
    };
    WinnerBanner winnerBanner;

    void ClearWinnerBanner()
    {
        if (winnerBanner.model && winnerBanner.model->parent) {
            winnerBanner.model->parent->DetachChild(winnerBanner.model.get());
        }
        winnerBanner = {};
    }

    void UpdateWinnerBanner()
    {
        auto& banner = winnerBanner;
        if (!table || banner.name.empty() || banner.loadFailed) return;
        const auto now = Clock::now();
        if (banner.dismissed && now - *banner.dismissed >= 450ms) {
            ClearWinnerBanner();
            return;
        }
        auto* visual = table->visual->Get3D();
        auto* parent = visual ? visual->AsNode() : nullptr;
        if (!parent) return;
        if (!banner.model) {
            RE::NiPointer<RE::NiNode> glyphs;
            RE::BSModelDB::Demand("Billiards\\WinnerGlyphs.nif", glyphs, {});
            if (!glyphs) {
                banner.loadFailed = true;
                SKSE::log::warn("WinnerGlyphs.nif unavailable");
                return;
            }

            const auto convert = [&](unsigned codePage) {
                const auto count = MultiByteToWideChar(codePage, codePage == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0,
                    banner.name.c_str(), -1, nullptr, 0);
                std::wstring result(count, L'\0');
                if (count) MultiByteToWideChar(codePage, codePage == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0,
                    banner.name.c_str(), -1, result.data(), count);
                if (!result.empty()) result.pop_back();
                return result;
            };
            auto name = convert(CP_UTF8);
            if (name.empty()) name = convert(CP_ACP);
            if (name.empty()) return;
            name.resize(std::min<std::size_t>(name.size(), 36));
            const auto advance = [](wchar_t glyph) {
                if (std::wstring_view{L" ilI.,:;!'|"}.find(glyph) != std::wstring_view::npos) return 3.7f;
                if (std::wstring_view{L"frt()[]"}.find(glyph) != std::wstring_view::npos) return 4.6f;
                if (std::wstring_view{L"MWmw@"}.find(glyph) != std::wstring_view::npos) return 9.2f;
                return 6.6f;
            };
            float width = 0.0f;
            for (const auto glyph : name) width += advance(glyph);
            const float scale = std::min(1.0f, 92.0f / width);
            float pen = -width * 0.5f;
            banner.model.reset(RE::NiNode::Create(static_cast<std::uint16_t>(name.size())));
            if (!banner.model) return;
            for (std::size_t i = 0; i < name.size(); ++i) {
                const float step = advance(name[i]);
                const float center = pen + step * 0.5f;
                pen += step;
                if (name[i] == L' ') continue;
                const unsigned code = name[i] >= 33 && name[i] <= 255 ? name[i] : L'?';
                const auto key = std::format("WinnerGlyph{}", code);
                auto* source = glyphs->GetObjectByName(RE::BSFixedString(key.c_str()));
                if (!source) continue;
                RE::NiPointer<RE::NiObject> clone{source->Clone()};
                auto* glyph = clone ? netimmerse_cast<RE::NiAVObject*>(clone.get()) : nullptr;
                if (!glyph || glyph == source) continue;
                glyph->local.translate.x = center * scale;
                glyph->local.scale = scale;
                banner.model->AttachChild(glyph);
            }
            banner.model->local.translate = {0.0f, 0.0f, table->height + 0.15f};
        }
        if (banner.model->parent != parent) {
            if (auto* previous = banner.model->parent) previous->DetachChild(banner.model.get());
            parent->AttachChild(banner.model.get(), true);
        }
        const float elapsed = std::chrono::duration<float>(now - banner.shown).count();
        const float dismissed = banner.dismissed ? std::chrono::duration<float>(now - *banner.dismissed).count() : 0.0f;
        const float t = std::clamp(std::min(elapsed / 0.45f, 1.0f - dismissed / 0.45f), 0.0f, 1.0f);
        SetMeshOpacity(*banner.model, t * t * (3.0f - 2.0f * t));
        RE::NiUpdateData update{};
        update.flags = RE::NiUpdateData::Flag::kDirty;
        banner.model->Update(update);
    }

    bool VacancyVisible();

    void SelectRailMeshes(RE::NiAVObject& root, int group, bool waiting)
    {
        const auto select = [&](const std::array<const char*, 3>& variants, const char* glowingWhite) {
            auto* glow = root.GetObjectByName(RE::BSFixedString(glowingWhite));
            SelectTurnMesh(root, variants, group);
            if (!glow) return;
            glow->SetAppCulled(!waiting);
            if (waiting) {
                if (auto* white = root.GetObjectByName(RE::BSFixedString(variants[0]))) white->SetAppCulled(true);
            }
        };
        select({"RailLeft_white", "RailLeft_solid", "RailLeft_stripe"}, "RailLeft_white_glow");
        select({"RailRight_white", "RailRight_solid", "RailRight_stripe"}, "RailRight_white_glow");
    }

    void RefreshTurnColors()
    {
        const int group = game && !game->waiting ?
            game->match.Group(game->match.Winner() >= 0 ? game->match.Winner() : game->match.Turn()) : 0;
        if (auto* root = table->visual->Get3D()) {
            SelectRailMeshes(*root, group, VacancyVisible());
        }
        if (game) {
            auto* cue = game->cueModel ? static_cast<RE::NiAVObject*>(game->cueModel.get()) : game->aim->Get3D();
            if (cue) {
                SelectTurnMesh(*cue, {"TipWhite", "TipRed", "TipBlue"}, group);
                SelectTurnMesh(*cue, {"CueDiamondWhite", "CueDiamondRed", "CueDiamondBlue"}, group);
                if (auto* line = cue->GetObjectByName(RE::BSFixedString("ContactLine"))) line->SetAppCulled(true);
            }
        }
    }

    bool AttachVisuals()
    {
        auto* model = table->visual->Get3D();
        auto* tableNode = model ? model->AsNode() : nullptr;
        if (game->renderRoot && game->renderRoot->parent == tableNode) {
            return true;
        }
        DetachVisuals();
        if (!tableNode) {
            return false;
        }
        RE::NiPointer<RE::NiNode> root{RE::NiNode::Create(19)};
        if (!root) {
            return false;
        }
        std::array<RE::NiPointer<RE::NiNode>, 16> balls;
        for (std::size_t i = 0; i < balls.size(); ++i) {
            balls[i] = CloneVisual(game->balls[i]);
            if (!balls[i]) {
                return false;
            }
            root->AttachChild(balls[i].get());
        }
        auto cue = CloneVisual(game->aim);
        auto cursor = CloneVisual(game->balls[0]);
        auto direction = CloneVisual(game->aim);
        if (!cue || !cursor || !direction) {
            return false;
        }
        cue->SetAppCulled(true);
        cursor->SetAppCulled(true);
        for (auto& child : direction->GetChildren()) {
            if (child && child->name != RE::BSFixedString("ContactLine")) child->SetAppCulled(true);
        }
        direction->SetAppCulled(true);
        root->AttachChild(cue.get());
        root->AttachChild(cursor.get());
        root->AttachChild(direction.get());
        tableNode->AttachChild(root.get(), true);
        PrepareOpaqueVisual(*root);
        game->renderRoot = std::move(root);
        game->ballModels = std::move(balls);
        game->cueModel = std::move(cue);
        game->cursorModel = std::move(cursor);
        game->directionModel = std::move(direction);
        RefreshTurnColors();
        SKSE::log::debug("Attached 16 balls, cue and pointer to table scene node");
        return true;
    }

    float TransitionProgress(Clock::time_point start)
    {
        const float t = std::clamp(std::chrono::duration<float>(Clock::now() - start) /
            std::chrono::duration<float>(BallTransition), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    void DrawBalls()
    {
        if (!game->ballFadeIn && table->visual->Get3D() &&
            std::ranges::all_of(game->balls, [](const Ref& ref) { return ref && ref->Get3D(); })) {
            game->ballFadeIn = Clock::now();
        }
        const float appearing = game->ballFadeIn ? TransitionProgress(*game->ballFadeIn) : 0.0f;
        if (appearing >= 1.0f && !game->renderRoot) {
            for (const auto& ref : game->balls) {
                if (ref) {
                    if (auto* model = ref->Get3D()) SetMeshOpacity(*model, 1.0f);
                }
            }
        }
        const bool attached = appearing >= 1.0f && AttachVisuals();
        for (unsigned i = 0; i < game->balls.size(); ++i) {
            const auto& ball = game->match.Balls()[i];
            const auto& ref = game->balls[i];
            const float fall = ball.pocketed ? std::clamp(ball.sinkAge / billiards::Match::SinkSeconds, 0.0f, 1.0f) : 0.0f;
            const bool visible = !ball.pocketed || fall < 1.0f;
            const auto point = ball.pocketed ? ball.position + (ball.pocketCenter - ball.position) * fall : ball.position;
            if (game->lastBallPosition[i] && !ball.pocketed) {
                const auto delta = point - *game->lastBallPosition[i];
                const float distance = delta.Length();
                if (distance > 0.0001f && distance < 8.0f) {
                    RE::NiMatrix3 rotation;
                    rotation.MakeRotation(-distance / billiards::Match::Radius,
                        RE::NiPoint3{-delta.y / distance, delta.x / distance, 0});
                    game->roll[i] = rotation * game->roll[i];
                }
            }
            const RE::NiPoint3 pos{Scale * point.x, Scale * point.y,
                table->height + Scale * billiards::Match::Radius - 14.0f * fall * fall};
            if (attached) {
                auto& model = *game->ballModels[i];
                model.local.translate = pos;
                model.local.rotate = game->roll[i];
                model.local.scale = Scale;
                model.SetAppCulled(!visible);
            } else if (ref && visible) {
                ref->SetPosition(TablePoint(pos));
                if (auto* model = ref->Get3D()) {
                    ref->Update3DPosition(false);
                    SetMeshOpacity(*model, appearing);
                    const auto x = RotateHorizontal({1, 0, 0}, table->heading);
                    const auto y = RotateHorizontal({0, 1, 0}, table->heading);
                    ApplyModelRotation(*model, RE::NiMatrix3{x, y, {0, 0, 1}}.Transpose() * game->roll[i]);
                }
            }
            game->lastBallPosition[i] = ball.pocketed ? std::nullopt : std::optional{point};
            ShowModel(ref, visible && !attached && appearing > 0.0f);
        }
        if (attached) {
            RE::NiUpdateData update{};
            update.flags = RE::NiUpdateData::Flag::kDirty;
            game->renderRoot->Update(update);
        }
    }

    void ShowCue(bool visible)
    {
        visible = visible && !game->match.Moving();
        if (game->cueModel) {
            game->cueModel->SetAppCulled(!visible);
        }
        ShowModel(game->aim, visible && !game->cueModel);
    }

    std::optional<billiards::Vec> PointerOnFelt()
    {
        RE::NiPoint3 origin, direction;
        if (!CameraRay(game->screenCursor, origin, direction) || std::abs(direction.z) < 0.001f) {
            return {};
        }
        const float travel = (table->origin.z + table->height - origin.z) / direction.z;
        if (travel <= 0.0f) {
            return {};
        }
        const auto point = RotateHorizontal(origin + direction * travel - table->origin, -table->heading);
        return billiards::Vec{
            std::clamp(point.x / Scale, -billiards::Match::HalfLength + 1, billiards::Match::HalfLength - 1),
            std::clamp(point.y / Scale, -billiards::Match::HalfWidth + 1, billiards::Match::HalfWidth - 1)};
    }

    void HidePointer()
    {
        if (game->cursorModel) {
            game->cursorModel->SetAppCulled(true);
        }
    }

    float ChargeAt(Clock::time_point now)
    {
        return game->charge ? std::clamp(
            std::chrono::duration<float>(now - *game->charge).count() / CueChargeSeconds, 0.0f, 1.0f) : 0.0f;
    }

    float RequiredCueSlope()
    {
        const auto& balls = game->match.Balls();
        const billiards::Vec backwards{-std::cos(game->angle), -std::sin(game->angle)};
        constexpr float radius = billiards::Match::Radius + 0.50f;
        constexpr float rest = 0.13f;
        constexpr float reach = CueLength + CueIdleGap + CuePull;
        float slope = rest;
        for (unsigned i = 1; i < balls.size(); ++i) {
            if (balls[i].pocketed) {
                continue;
            }
            const auto offset = balls[i].position - balls[0].position;
            const float along = offset.Dot(backwards);
            if (along <= 0 || along > reach + radius) {
                continue;
            }
            const auto side = offset - backwards * along;
            const float crossSection = radius * radius - side.Dot(side);
            if (crossSection <= 0) {
                continue;
            }
            const float rise = std::sqrt(crossSection);
            // Tangent from the cue ball center to this ball's inflated cross section.
            const float angle = std::asin(std::clamp(rise / along, 0.0f, 0.98f));
            slope = std::max(slope, std::tan(angle));
        }
        return std::min(slope, 1.6f);
    }

    void MoveCue(float gap)
    {
        if (game->match.Moving()) return;
        game->cueGap = gap;
        const auto ball = game->match.Balls()[0].position;
        const float x = std::cos(game->angle);
        const float y = std::sin(game->angle);
        const float slope = game->cueSlope;
        const float normal = std::sqrt(1 + slope * slope);
        const RE::NiPoint3 forward{x / normal, y / normal, -slope / normal};
        const RE::NiPoint3 side{-y, x, 0};
        const RE::NiPoint3 up{slope * x / normal, slope * y / normal, 1 / normal};
        const RE::NiPoint3 center{Scale * ball.x, Scale * ball.y,
            table->height + Scale * billiards::Match::Radius};
        const auto tip = center - forward * (Scale * gap);
        if (game->cueModel) {
            auto& model = *game->cueModel;
            model.local.translate = tip;
            model.local.scale = Scale;
            const RE::NiMatrix3 orientation{forward, side, up};
            model.local.rotate = orientation.Transpose();
            RE::NiUpdateData update{};
            update.flags = RE::NiUpdateData::Flag::kDirty;
            model.Update(update);
            return;
        }
        game->aim->SetPosition(TablePoint(tip));
        if (auto* model = game->aim->Get3D()) {
            game->aim->Update3DPosition(false);
            const RE::NiMatrix3 orientation{RotateHorizontal(forward, table->heading),
                RotateHorizontal(side, table->heading), RotateHorizontal(up, table->heading)};
            ApplyModelRotation(*model, orientation.Transpose());
        }
    }

    void DrawContactDirection()
    {
        auto* marker = game->directionModel.get();
        if (!marker) return;
        marker->SetAppCulled(true);
        if (!game->aiming || !NetworkPool::AssistAllowed()) return;

        const auto& balls = game->match.Balls();
        const auto start = balls[0].position;
        const billiards::Vec aim{std::cos(game->angle), std::sin(game->angle)};
        constexpr float diameter = 2.0f * billiards::Match::Radius;
        constexpr float xLimit = billiards::Match::HalfLength - billiards::Match::Radius;
        constexpr float yLimit = billiards::Match::HalfWidth - billiards::Match::Radius;
        float first = std::numeric_limits<float>::infinity();
        if (std::abs(aim.x) > 0.0001f) first = (std::copysign(xLimit, aim.x) - start.x) / aim.x;
        if (std::abs(aim.y) > 0.0001f) first = std::min(first, (std::copysign(yLimit, aim.y) - start.y) / aim.y);
        const billiards::Ball* target = nullptr;
        for (std::size_t i = 1; i < balls.size(); ++i) {
            const auto& ball = balls[i];
            if (ball.pocketed) continue;
            const auto delta = ball.position - start;
            const float along = delta.Dot(aim);
            if (along <= 0.0f) continue;
            const float lateralSquared = delta.Dot(delta) - along * along;
            if (lateralSquared >= diameter * diameter) continue;
            const float distance = std::max(0.0f, along - std::sqrt(diameter * diameter - lateralSquared));
            if (distance < first) {
                first = distance;
                target = &ball;
            }
        }
        if (!target) return;
        const auto normal = target->position - (start + aim * first);
        if (normal.Length() < 0.001f) return;
        const auto direction = normal * (1.0f / normal.Length());
        const auto end = target->position + direction * (billiards::Match::Radius + 10.0f / Scale);
        marker->local.translate = {Scale * end.x, Scale * end.y, table->height + Scale * billiards::Match::Radius};
        const RE::NiMatrix3 orientation{{direction.x, direction.y, 0}, {-direction.y, direction.x, 0}, {0, 0, 1}};
        marker->local.rotate = orientation.Transpose();
        marker->local.scale = 1.0f;
        marker->SetAppCulled(false);
        RE::NiUpdateData update{};
        update.flags = RE::NiUpdateData::Flag::kDirty;
        marker->Update(update);
    }

    void DrawAim()
    {
        const bool focused = static_cast<bool>(game->previousCamera);
        game->aiming = focused && !game->prediction && !game->onlineReleased && !game->swing && !game->match.Moving() &&
            game->match.Winner() < 0 && game->IsHumanTurn();
        HidePointer();
        if (focused && (game->view == View::Walk || (game->aiming && game->view != View::Cue))) {
            if (const auto hit = PointerOnFelt()) {
                game->lastFelt = *hit;
            }
            const auto point = game->lastFelt;
            if (game->aiming) {
                const auto aim = point - game->match.Balls()[0].position;
                if (aim.Length() > 0.035f) {
                    game->targetAngle = std::atan2(aim.y, aim.x);
                }
            }
            if (game->cursorModel) {
                auto& marker = *game->cursorModel;
                marker.local.translate = {Scale * point.x, Scale * point.y, table->height + 0.45f};
                marker.local.scale = 0.38f;
                marker.SetAppCulled(false);
                RE::NiUpdateData update{};
                update.flags = RE::NiUpdateData::Flag::kDirty;
                marker.Update(update);
            }
        }
        DrawContactDirection();
        if (game->match.Moving()) {
            ShowCue(false);
            return;
        }
        if (game->swing) {
            return;
        }
        if (game->onlineReleased) {
            const float elapsed = std::chrono::duration<float>(Clock::now() - *game->onlineReleased).count();
            const float progress = std::clamp(elapsed / CueStrikeSeconds, 0.0f, 1.0f);
            MoveCue(std::lerp(CueIdleGap + CuePull * game->shotCharge, billiards::Match::Radius, progress));
            ShowCue(progress < 1.0f);
            return;
        }
        if (game->aiming) {
            MoveCue(CueIdleGap + CuePull * ChargeAt(Clock::now()));
        }
        ShowCue(game->aiming);
    }

    void Remove(const Ref& ref)
    {
        if (ref) {
            Show(ref, false);
            ref->SetDelete(true);
        }
    }

    Clock::time_point cameraTraceUntil{};
    Clock::time_point nextSceneTrace{};

    bool CameraTraceActive()
    {
        return debugLogs && Clock::now() < cameraTraceUntil;
    }

    void TraceSceneCamera()
    {
        if (!debugLogs) return;
        if (CameraTraceActive() || (game && game->previousCamera)) {
            static std::array<bool, 2> wasDown{};
            const std::array down{GetAsyncKeyState('Q') < 0, GetAsyncKeyState('E') < 0};
            if (down != wasDown) {
                SKSE::log::debug("Camera trace physical keys: Q={} E={}", down[0], down[1]);
                wasDown = down;
                cameraTraceUntil = Clock::now() + 650ms;
            }
        }
        if (!CameraTraceActive() || Clock::now() < nextSceneTrace) return;
        nextSceneTrace = Clock::now() + 50ms;
        const auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->currentState) return;
        const auto trace = [&](const char* node, const RE::NiAVObject* object) {
            if (!object) return;
            const auto& pos = object->world.translate;
            const auto& rot = object->world.rotate.entry;
            SKSE::log::debug("Camera trace scene: state={} view={} node={} pos=({:.3f},{:.3f},{:.3f}) basis=({:.4f},{:.4f},{:.4f};{:.4f},{:.4f},{:.4f};{:.4f},{:.4f},{:.4f})",
                static_cast<int>(camera->currentState->id), game && game->previousCamera ? static_cast<int>(game->view) : -1,
                node, pos.x, pos.y, pos.z, rot[0][0], rot[0][1], rot[0][2],
                rot[1][0], rot[1][1], rot[1][2], rot[2][0], rot[2][1], rot[2][2]);
        };
        trace("root", camera->cameraRoot.get());
        trace("lens", SceneCamera());
    }

    void SetView()
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !table || game->view == View::Walk || !camera->IsInFreeCameraMode()) {
            return;
        }
        auto* state = static_cast<RE::FreeCameraState*>(camera->currentState.get());
        const auto center = table->origin + RE::NiPoint3{0, 0, table->height};
        RE::NiPoint3 target = center;
        RE::NiPoint3 position;
        if (game->view == View::Aerial) {
            float fit = 200.0f;
            if (auto* lens = SceneCamera()) {
                float left{}, right{}, bottom{}, top{}, depth{};
                if (lens->WorldPtToScreenPt3(center + RotateHorizontal({-114, -64, 0}, table->heading), left, bottom, depth, 0.001f) &&
                    lens->WorldPtToScreenPt3(center + RotateHorizontal({114, 64, 0}, table->heading), right, top, depth, 0.001f)) {
                    const auto& f = lens->GetRuntimeData2().viewFrustum;
                    const float width = f.fRight - f.fLeft;
                    const float height = f.fTop - f.fBottom;
                    if (width > 0 && height > 0) {
                        fit = std::clamp(std::max(228.0f / width, 128.0f / height) / 0.97f, 80.0f, 295.0f);
                    }
                }
            }
            position = center + RE::NiPoint3{0, 0, std::lerp(295.0f, fit, game->zoom)};
        } else if (game->view == View::Orbit) {
            position = center + RotateHorizontal({-145 * std::sin(game->orbit), -145 * std::cos(game->orbit), 180}, table->heading);
        } else {
            const auto white = game->match.Balls()[0].position;
            const auto viewAngle = game->angle + game->cueOrbit;
            const auto direction = RotateHorizontal({std::cos(viewAngle), std::sin(viewAngle), 0}, table->heading);
            target = center + RotateHorizontal({Scale * white.x, Scale * white.y, Scale * billiards::Match::Radius}, table->heading);
            const float rear = Scale * (CueLength + game->cueGap);
            const float horizontal = rear / std::sqrt(1.0f + game->cueSlope * game->cueSlope);
            position = target - direction * (horizontal + 15.0f) +
                RE::NiPoint3{0, 0, horizontal * game->cueSlope + 18.0f};
        }
        const auto direction = target - position;
        const RE::NiPoint2 rotation{std::atan2(-direction.z, std::hypot(direction.x, direction.y)),
            game->view == View::Aerial ? table->heading : std::atan2(direction.x, direction.y)};
        const auto now = Clock::now();
        if (!game->viewPosition) {
            game->viewPosition = state->translation;
            game->viewRotation = {state->rotation.x, state->rotation.y};
            game->viewUpdated = now - 16ms;
        }
        const float dt = std::clamp(std::chrono::duration<float>(now - game->viewUpdated).count(), 0.0f, 0.05f);
        game->viewUpdated = now;
        const float blend = 1.0f - std::exp(-14.0f * dt);
        *game->viewPosition += (position - *game->viewPosition) * blend;
        game->viewRotation.x = std::lerp(game->viewRotation.x, rotation.x, blend);
        game->viewRotation.y += std::remainder(rotation.y - game->viewRotation.y,
            2.0f * std::numbers::pi_v<float>) * blend;
        state->translation = *game->viewPosition;
        state->rotation = {game->viewRotation.x, game->viewRotation.y};
        state->verticalDirection = 0;
        state->zUpDown = {};
        camera->rotationInput = {};
        camera->translationInput = {};
        camera->zoomInput = 0.0f;
    }

    void RestoreTableLens();

    std::atomic_uint thirdPersonFrames{};

    bool SetPlayerPerspective(RE::PlayerCamera& camera, bool firstPerson)
    {
        const auto matches = [&] { return firstPerson ? camera.IsInFirstPerson() : camera.IsInThirdPerson(); };
        if (matches()) return true;
        if (firstPerson) camera.ForceFirstPerson();
        else camera.ForceThirdPerson();
        if (!matches()) {
            const auto id = firstPerson ? RE::CameraState::kFirstPerson : RE::CameraState::kThirdPerson;
            if (const auto& state = camera.GetRuntimeData().cameraStates[id]) camera.SetState(state.get());
        }
        return matches();
    }

    bool EnterTableCamera(RE::PlayerCamera& camera)
    {
        // The three table views share an already established free-camera state.
        if (camera.IsInFreeCameraMode()) return true;
        if (!SetPlayerPerspective(camera, false)) return false;
        camera.ToggleFreeCameraMode(false);
        return camera.IsInFreeCameraMode();
    }

    void NextView(bool finishWalkExit = false)
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* map = RE::ControlMap::GetSingleton();
        if (!camera || !map || !game || !game->previousCamera) {
            return;
        }
        if (game->walkExitFrame && !finishWalkExit) return;
        const auto next = static_cast<View>((static_cast<int>(game->view) + 1) % 4);
        const auto movement = static_cast<Flags>(std::to_underlying(game->changedControls) & WalkControls);
        if (next == View::Walk) {
            RestoreTableLens();
            camera->SetState(game->previousCamera.get());
            SetPlayerPerspective(*camera, game->walkFirstPerson);
            map->ToggleControls(movement, true, false);
        } else if (game->view == View::Walk) {
            if (!finishWalkExit) {
                game->walkFirstPerson = camera->IsInFirstPerson();
                if (game->walkFirstPerson) {
                    const auto frame = thirdPersonFrames.load();
                    if (SetPlayerPerspective(*camera, false)) game->walkExitFrame = frame;
                    return;
                }
            }
            game->walkExitFrame.reset();
            if (!EnterTableCamera(*camera)) {
                SetPlayerPerspective(*camera, game->walkFirstPerson);
                return;
            }
            map->ToggleControls(movement, false, false);
        } else if (!EnterTableCamera(*camera)) {
            return;
        }
        if (next == View::Walk || game->view == View::Walk) {
            game->viewPosition.reset();
            camera->rotationInput = {};
            camera->translationInput = {};
            camera->zoomInput = 0.0f;
        }
        game->overheadFlipped = false;
        game->overheadRollFrom = 0.0f;
        game->view = next;
        game->charge.reset();
        SetView();
        constexpr std::array names{"Overhead view", "Orbit view", "Cue view", "Walk view"};
        std::uint32_t enabled, stored;
        map->GetControlsState(enabled, stored);
        SKSE::log::debug("Camera changed to {}: state={}, enabled={:08X}, walk mask={:08X}",
            names[static_cast<int>(next)], static_cast<int>(camera->currentState->id), enabled,
            std::to_underlying(movement));
        Notify(names[static_cast<int>(next)]);
    }

    void ReleaseFocus()
    {
        if (!game || !game->previousCamera) {
            return;
        }
        RestoreTableLens();
        auto* camera = RE::PlayerCamera::GetSingleton();
        if (camera && game->view == View::Walk) {
            if (game->walkExitFrame) SetPlayerPerspective(*camera, game->walkFirstPerson);
            else game->walkFirstPerson = camera->IsInFirstPerson();
        } else if (camera && camera->IsInFreeCameraMode()) {
            camera->SetState(game->previousCamera.get());
        }
        game->walkExitFrame.reset();
        if (auto* map = RE::ControlMap::GetSingleton(); map && std::to_underlying(game->changedControls)) {
            map->ToggleControls(game->changedControls, true, false);
        }
        game->viewPosition.reset();
        game->previousCamera.reset();
        game->changedControls = {};
        if (!game->onlineMatch || !game->onlineShot) game->swing.reset();
        game->computerShot.reset();
        game->charge.reset();
        ShowCue(false);
        HidePointer();
        if (game->directionModel) game->directionModel->SetAppCulled(true);
        SKSE::log::debug("Returned table focus to Skyrim");
    }

    void Focus()
    {
        auto* camera = RE::PlayerCamera::GetSingleton();
        auto* map = RE::ControlMap::GetSingleton();
        if (!camera || !map || !camera->currentState || game->previousCamera ||
            camera->IsInFreeCameraMode()) {
            SKSE::log::warn("Cannot enter table camera from current camera state");
            Notify("SkyBilliards: camera unavailable. Exit free camera and activate the table again.");
            return;
        }
        auto previous = camera->currentState;
        std::uint32_t enabled, stored;
        map->GetControlsState(enabled, stored);
        if (game->view == View::Walk) {
            SetPlayerPerspective(*camera, game->walkFirstPerson);
        } else if (!EnterTableCamera(*camera)) {
            camera->SetState(previous.get());
            SKSE::log::warn("Skyrim rejected free camera");
            return;
        }
        game->previousCamera = previous;
        game->changedControls = static_cast<Flags>(enabled & std::to_underlying(Controls));
        const auto mask = std::to_underlying(game->changedControls);
        map->ToggleControls(static_cast<Flags>(game->view == View::Walk ? mask & ~WalkControls : mask), false, false);
        game->updated = Clock::now();
        game->charge.reset();
        SetView();
        DrawBalls();
        DrawAim();
        game->focusAt = Clock::now();
        game->viewReported = false;
        SKSE::log::debug("Entered table camera");
        Notify(game->localTwoPlayer ?
            "Local 8-ball. Both players use this mouse. F: camera. Activate: leave." :
            "Hold left mouse to charge, release to shoot. F: camera. Activate: leave.");
    }

    void ResetGame(bool animate = true);

    namespace NetworkPool { RE::NiPointer<RE::Actor> ActorForSide(int side); }

    RE::NiPointer<RE::Actor> AuraActor(int side)
    {
        if (game->onlineMatch) return NetworkPool::ActorForSide(side);
        if (side == 0 || game->localTwoPlayer) {
            return RE::NiPointer<RE::Actor>{RE::PlayerCharacter::GetSingleton()};
        }
        return game->opponent.get();
    }

    struct MatchAura
    {
        RE::FormID effect;
        RE::FormID shader;
        std::uint32_t duration;
        RE::SpellItem* spell{};
    };

    // Vanilla resistance and healing visuals can be cast with zero magnitude.
    MatchAura fireAura{0x03EAEA, 0x02ACD8, 3};
    MatchAura frostAura{0x03EAEB, 0x01F03A, 3};
    MatchAura winnerAura{0x1058A2, 0x012FD9, 4};

    RE::SpellItem* AuraSpell(MatchAura& aura)
    {
        if (aura.spell) return aura.spell;
        auto* data = RE::TESDataHandler::GetSingleton();
        if (!data) return nullptr;
        auto* effect = data->LookupForm<RE::EffectSetting>(aura.effect, "Skyrim.esm");
        auto* source = data->LookupForm<RE::SpellItem>(0x043324, "Skyrim.esm"); // Candlelight
        auto* factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::SpellItem>();
        using CastingType = RE::MagicSystem::CastingType;
        if (!effect || !source || !factory || effect->IsHostile() || effect->IsDetrimental() ||
            effect->GetArchetype() != RE::EffectSetting::Archetype::kPeakValueModifier ||
            effect->data.castingType != CastingType::kFireAndForget || !effect->data.effectShader) return nullptr;
        auto* spell = factory->Create();
        if (!spell) return nullptr;
        if (!spell->GetFormID()) spell->SetFormID(data->GetNextID(), false);
        if (!spell->GetFormID()) return nullptr;
        spell->Copy(source);
        if (spell->effects.size() != 1 || !spell->effects.front()) return nullptr;
        auto& entry = *spell->effects.front();
        entry.baseEffect = effect;
        entry.effectItem.magnitude = 0.0f;
        entry.effectItem.area = 0;
        entry.effectItem.duration = aura.duration;
        entry.cost = 0.0f;
        spell->data.spellType = RE::MagicSystem::SpellType::kSpell;
        spell->data.castingType = CastingType::kFireAndForget;
        spell->data.delivery = RE::MagicSystem::Delivery::kSelf;
        spell->data.chargeTime = 0.0f;
        spell->avEffectSetting = nullptr;
        return aura.spell = spell;
    }

    bool PlayAura(RE::Actor& actor, MatchAura& aura)
    {
        if (!actor.Is3DLoaded()) return false;
        if (&actor == RE::PlayerCharacter::GetSingleton()) {
            auto* spell = AuraSpell(aura);
            auto* caster = actor.GetMagicCaster(RE::MagicSystem::CastingSource::kInstant);
            if (spell && caster) {
                caster->CastSpellImmediate(spell, false, &actor, 1.0f, false, 0.0f, &actor);
                SKSE::log::warn("Billiards aura cast actor={:08X} spell={:08X} mgef={:08X} duration={}s",
                    actor.GetFormID(), spell->GetFormID(), aura.effect, aura.duration);
                return true;
            }
            SKSE::log::warn("Billiards aura runtime cast unavailable mgef={:08X}", aura.effect);
        }
        auto* shader = RE::TESForm::LookupByID<RE::TESEffectShader>(aura.shader);
        return shader && actor.ApplyEffectShader(shader, static_cast<float>(aura.duration));
    }

    void UpdateTurnAura(bool replay = false)
    {
        if (game->waiting || game->match.Moving() || game->match.Winner() >= 0) return;
        const int side = game->match.Turn();
        const int group = game->match.Group(side);
        const auto now = Clock::now();
        if (!group || (!replay && now < game->auraRetry)) return;
        game->auraRetry = now + 500ms;

        if (replay) game->auraTurn = -1;
        const auto actor = AuraActor(side);
        if (!actor || !actor->Is3DLoaded()) return;
        const auto id = actor->GetFormID();
        if (!replay && side == game->auraTurn && group == game->auraGroup && id == game->auraActor) return;

        if (PlayAura(*actor, group == 1 ? fireAura : frostAura)) {
            game->auraTurn = side;
            game->auraGroup = group;
            game->auraActor = id;
        } else if (replay) {
            game->auraTurn = -1;
        }
    }

    void ReleaseOpponent()
    {
        if (!game || !game->opponent) {
            return;
        }
        if (auto npc = game->opponent.get()) {
            if (game->blockedOpponent) {
                npc->GetActorRuntimeData().boolFlags.reset(RE::Actor::BOOL_FLAGS::kMovementBlocked);
            }
            if (game->pausedOpponentAI) {
                npc->EnableAI(true);
            }
            npc->EvaluatePackage(true, false);
        }
        game->opponent = {};
        game->pausedOpponentAI = false;
    }

    void InterruptOpponentMatch()
    {
        if (!game || !game->opponent || game->match.Winner() >= 0) {
            return;
        }
        const auto message = std::format("Match ended. {} left the table.", game->opponentName);
        ResetGame();
        Notify(message.c_str());
    }

    void ResetGame(bool animate)
    {
        if (game) {
            ReleaseOpponent();
            ReleaseFocus();
            const float opacity = game->ballFadeIn ? TransitionProgress(*game->ballFadeIn) : 0.0f;
            DetachVisuals();
            const auto fadeStart = Clock::now();
            for (std::size_t i = 0; i < game->balls.size(); ++i) {
                const auto& ref = game->balls[i];
                const auto& ball = game->match.Balls()[i];
                if (animate && opacity > 0.0f && table && ref && ref->Is3DLoaded() && !ball.pocketed) {
                    ref->SetPosition(TablePoint({Scale * ball.position.x, Scale * ball.position.y,
                        table->height + Scale * billiards::Match::Radius}));
                    ref->Update3DPosition(false);
                    ShowModel(ref, true);
                    if (auto* model = ref->Get3D()) SetMeshOpacity(*model, opacity);
                    departingBalls.push_back({ref, fadeStart, opacity});
                } else {
                    Remove(ref);
                }
            }
            Remove(game->aim);
            game.reset();
        }
    }

    void CloseWaitingWindow();
    bool OpenWaitingWindow();
    bool IsWaitingWindowOpen();
    bool OpenTrainingWindow();
    bool IsTrainingWindowOpen();
    bool HandleWaitingInput(RE::InputEvent& event);
    bool OpenOnlineWagerWindow();
    void RefreshOnlineWagerWindow(int local, int other, int cap, bool reserving, bool submitted, bool confirmed, int offer);
    namespace NetworkPool { void Clear(bool announce); bool Background(); bool ParkSelectedForPlacement(); }

    void RestoreHiddenNpcs();

    void RemoveTable(bool fadeBalls = false)
    {
        if (NetworkPool::Background()) {
            NetworkPool::Clear(true);
            ResetGame(false);
            if (table) {
                if (table->visual != table->ref) Remove(table->visual);
                Remove(table->ref);
                table.reset();
            }
            return;
        }
        RestoreHiddenNpcs();
        NetworkPool::Clear(true);
        ClearWinnerBanner();
        CancelPlacement();
        ResetGame(fadeBalls);
        CancelInvitation();
        if (!fadeBalls) {
            for (const auto& ball : departingBalls) Remove(ball.ref);
            departingBalls.clear();
        }
        if (table) {
            SKSE::log::debug("Removing table {:08X}", table->ref->GetFormID());
            if (table->visual != table->ref) Remove(table->visual);
            Remove(table->ref);
            table.reset();
        }
        active = !departingBalls.empty();
    }

    Ref Spawn(RE::PlayerCharacter& player, RE::TESBoundObject& form, RE::NiPoint3 position,
        RE::TESObjectCELL* cell, float modelScale = Scale, float heading = 0)
    {
        auto handle = RE::TESDataHandler::GetSingleton()->CreateReferenceAtLocation(
            &form, position, {0, 0, heading}, cell, player.GetWorldspace(),
            nullptr, nullptr, {}, false, true);
        if (auto ref = handle.get()) {
            if (modelScale != 1.0f) {
                ref->SetScale(modelScale);
            }
            SKSE::log::debug("Spawned form {:08X} as {:08X}", form.GetFormID(), ref->GetFormID());
            return ref;
        }
        SKSE::log::error("Spawn failed for form {:08X}", form.GetFormID());
        return {};
    }

    std::optional<RE::NiPoint3> CastPlacementRay(RE::PlayerCharacter& player, RE::NiPoint3 from,
        RE::NiPoint3 to, bool floorOnly)
    {
        auto* world = player.GetParentCell()->GetbhkWorld();
        if (!world) {
            return {};
        }
        const float scale = RE::bhkWorld::GetWorldScale();
        RE::CFilter filter{};
        player.GetCollisionFilterInfo(filter);
        const RE::BSReadLockGuard lock{world->worldLock};

        const auto span = to - from;
        const float length = span.Length();
        if (length < 0.01f) {
            return {};
        }
        for (int attempt = 0; attempt < 8 && (to - from).Dot(span) > 0; ++attempt) {
            RE::bhkPickData pick{};
            pick.rayInput.from = RE::hkVector4(from * scale);
            pick.rayInput.to = RE::hkVector4(to * scale);
            pick.rayInput.filterInfo.filter = (filter.filter & 0xFFFF0000) |
                static_cast<unsigned>(RE::COL_LAYER::kProjectile);
            world->PickObject(pick);
            if (!pick.rayOutput.HasHit()) {
                break;
            }
            const auto hit = from + (to - from) * pick.rayOutput.hitFraction;
            const auto layer = pick.rayOutput.rootCollidable->GetCollisionLayer();
            const bool firm = layer == RE::COL_LAYER::kStatic || layer == RE::COL_LAYER::kTerrain ||
                layer == RE::COL_LAYER::kGround || layer == RE::COL_LAYER::kAnimStatic;
            if (firm || !floorOnly) {
                return hit;
            }
            from = hit + span * (2.0f / length);
        }
        return {};
    }

    bool CreatePlacementPreview(RE::PlayerCharacter& player, Placement& preview, RE::TESObjectCELL& cell)
    {
        // Give new references time to load their 3D before attempting recovery.
        preview.previewRetry = Clock::now() + 1s;
        preview.requestedCell = cell.GetFormID();
        std::array<Ref, 3> models;
        char plugin[256]{};
        GetPrivateProfileStringA("World", "Plugin", "BilliardsAssets.esp", plugin, std::size(plugin),
            Ini.string().c_str());
        auto* data = RE::TESDataHandler::GetSingleton();
        for (std::size_t i = 0; i < models.size(); ++i) {
            auto* form = i == 1 ?
                data->LookupForm<RE::TESObjectSTAT>(0x821 + 2 * preview.style.Material(), plugin) : nullptr;
            if (!form) form = data->LookupForm<RE::TESObjectSTAT>(0x807 + static_cast<RE::FormID>(i), plugin);
            if (form) {
                models[i] = Spawn(player, *form, player.GetPosition() - RE::NiPoint3{0, 0, 120}, &cell, 1.0f);
            }
            if (!models[i]) {
                SKSE::log::warn("Placement preview static {:X} failed to load from {}", 0x807 + i, plugin);
                for (const auto& ref : models) Remove(ref);
                return false;
            }
            ShowModel(models[i], false);
        }
        for (const auto& ref : preview.preview) {
            if (ref) Remove(ref);
        }
        preview.preview = std::move(models);
        preview.cell = cell.GetFormID();
        preview.lastStatus = -1;
        preview.valid = false;
        SKSE::log::debug("Placement preview references created in cell {:08X}", preview.cell);
        return true;
    }

    void UpdatePlacement(RE::PlayerCharacter& player)
    {
        auto& preview = *placement;
        preview.valid = false;
        auto& cell = *player.GetParentCell();
        const bool changedCell = preview.cell != cell.GetFormID();
        if ((changedCell && preview.requestedCell != cell.GetFormID()) || (Clock::now() >= preview.previewRetry &&
                (changedCell || std::ranges::any_of(preview.preview, [](const Ref& ref) { return !ref->Is3DLoaded(); })))) {
            if (!CreatePlacementPreview(player, preview, cell)) {
                for (const auto& ref : preview.preview) ShowModel(ref, false);
                return;
            }
        }
        if (preview.cell != cell.GetFormID()) return;
        RE::NiPoint3 eye, ray;
        if (!CameraRay({0.5f, 0.5f}, eye, ray, RE::Main::WorldRootCamera()) || ray.Length() < 0.01f) {
            eye = player.GetPosition() + RE::NiPoint3{0, 0, 110};
            const auto yaw = player.GetAngleZ();
            const float pitch = player.GetAngleX();
            ray = {std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), -std::sin(pitch)};
        }
        ray.Unitize();

        const auto surface = CastPlacementRay(player, eye, eye + ray * 680.0f, true);
        auto point = surface.value_or(eye + ray * 220.0f);
        const auto playerFeet = player.GetPosition();
        constexpr std::array feet{
            billiards::Vec{-84, -40}, billiards::Vec{84, -40},
            billiards::Vec{-84, 40}, billiards::Vec{84, 40}};
        constexpr float maxFootGap = 12.0f;
        float highest = -std::numeric_limits<float>::infinity();
        float lowest = std::numeric_limits<float>::infinity();
        unsigned supports = 0;
        const auto playerLocal = RotateHorizontal(player.GetPosition() - point, -preview.heading);
        if (surface && point.z <= playerFeet.z + 35.0f && playerFeet.GetDistance(point) <= 480.0f &&
            (std::abs(playerLocal.x) > 128.0f || std::abs(playerLocal.y) > 77.0f)) {
            for (const auto foot : feet) {
                const auto footPoint = point + RotateHorizontal({foot.x, foot.y, 0}, preview.heading);
                const auto contact = CastPlacementRay(player, footPoint + RE::NiPoint3{0, 0, 24},
                    footPoint - RE::NiPoint3{0, 0, 28}, true);
                if (contact) {
                    highest = std::max(highest, contact->z);
                    lowest = std::min(lowest, contact->z);
                    ++supports;
                }
            }
            if (supports == feet.size() && highest - lowest <= maxFootGap) {
                point.z = lowest + 0.5f;
                constexpr std::array probes{
                    billiards::Vec{0, 0}, billiards::Vec{-108, 0}, billiards::Vec{108, 0},
                    billiards::Vec{0, -60}, billiards::Vec{0, 60},
                    billiards::Vec{-108, -60}, billiards::Vec{108, -60},
                    billiards::Vec{-108, 60}, billiards::Vec{108, 60}};
                preview.valid = std::ranges::none_of(probes, [&](const auto offset) {
                    const auto at = point + RotateHorizontal({offset.x, offset.y, 0}, preview.heading);
                    return CastPlacementRay(player, at + RE::NiPoint3{0, 0, 77},
                        at + RE::NiPoint3{0, 0, maxFootGap}, false).has_value();
                });
            }
        }
        if (player.GetWorldspace()) {
            const auto* cell = RE::TES::GetSingleton()->GetCell(point);
            if (!cell || !cell->IsAttached()) preview.valid = false;
        }
        if (!preview.preview[1]->Get3D() || !preview.preview[2]->Get3D()) preview.valid = false;
        preview.origin = point;
        const auto& visible = preview.preview[preview.valid ? 1 : 0];
        const auto& hidden = preview.preview[preview.valid ? 0 : 1];
        const float sine = std::sin(preview.heading);
        const float cosine = std::cos(preview.heading);
        const RE::NiMatrix3 rotation{{cosine, sine, 0}, {-sine, cosine, 0}, {0, 0, 1}};
        const auto positionPreview = [&](const Ref& ref) {
            auto* model = ref->Get3D();
            if (!model) return;
            // Keep the reference in its loaded cell. Only the ghost follows the ray.
            model->local.translate = model->parent ? model->parent->world.Invert() * point : point;
            ApplyModelRotation(*model, rotation);
            SetMeshOpacity(*model, 0.55f);
            ShowModel(ref, true);
        };
        positionPreview(visible);
        if (visible->Is3DLoaded()) ShowModel(hidden, false);
        else if (hidden->Is3DLoaded()) positionPreview(hidden);
        if (auto* model = visible->Get3D()) {
            if (preview.valid) {
                SelectRailMeshes(*model, 0, false);
            }
        }
        if (preview.valid) {
            positionPreview(preview.preview[2]);
        } else {
            ShowModel(preview.preview[2], false);
        }

        const int status = (surface ? 1 : 0) + static_cast<int>(supports) * 2 +
            (preview.valid ? 16 : 0) + (visible->Is3DLoaded() ? 32 : 0);
        if (preview.lastStatus != status) {
            preview.lastStatus = status;
            SKSE::log::debug("Placement preview: ray hit={}, supports={}/4, valid={}, 3D loaded={}, position=({}, {}, {})",
                surface.has_value(), supports, preview.valid, visible->Is3DLoaded(), point.x, point.y, point.z);
        }
    }

    void BeginPlacement(TableStyle style)
    {
        if (placement) {
            Notify("SkyBilliards: placement is already active.");
            return;
        }
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* ui = RE::UI::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        if (!ui || ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || !player || player->IsDead() ||
            !cell || !player->Is3DLoaded()) {
            SKSE::log::debug("Placement request ignored: player or cell is not ready");
            return;
        }

        if (!NetworkPool::ParkSelectedForPlacement()) {
            Notify("SkyBilliards: finish your current session or remove your table first.");
            return;
        }
        Placement next;
        next.style = style;
        next.cell = cell->GetFormID();
        next.world = player->GetWorldspace();
        if (!CreatePlacementPreview(*player, next, *cell)) {
            Notify("SkyBilliards: install the updated BilliardsAssets.esp.");
            return;
        }
        placement.emplace(std::move(next));
        active = true;
        Notify("SkyBilliards: aim at the floor. Scroll to rotate, Activate to place, right-click to cancel.");
    }

    void PlaceTable(RE::PlayerCharacter* player, RE::NiPoint3 origin, float heading, bool remote, TableStyle style)
    {
        char plugin[256]{};
        GetPrivateProfileStringA("World", "Plugin", "BilliardsAssets.esp", plugin, std::size(plugin),
            Ini.string().c_str());
        auto* data = RE::TESDataHandler::GetSingleton();
        const auto lookup = [&](const wchar_t* key, const wchar_t* fallback) {
            wchar_t value[32]{};
            GetPrivateProfileStringW(L"World", key, fallback, value, std::size(value), Ini.c_str());
            wchar_t* end{};
            const auto id = std::wcstoul(value, &end, 16);
            auto* result = end != value && *end == 0 ? data->LookupForm<RE::TESObjectSTAT>(id, plugin) : nullptr;
            if (!result) {
                SKSE::log::error("Unavailable static form {:03X} in {}", id, plugin);
            }
            return result;
        };
        std::array forms{lookup(L"Table", L"800"), lookup(L"CueBall", L"801"),
            lookup(L"SolidBall", L"802"), lookup(L"EightBall", L"803"),
            lookup(L"StripedBall", L"804"), lookup(L"AimMarker", L"805")};
        if (std::ranges::any_of(forms, [](auto* form) { return !form; })) {
            Notify("SkyBilliards: missing static forms. Check BilliardsAssets.esp.");
            return;
        }

        if (auto* styled = data->LookupForm<RE::TESObjectSTAT>(0x820 + 2 * style.Material(), plugin)) forms[0] = styled;
        if (style.balls >= 2) {
            if (auto* cue = data->LookupForm<RE::TESObjectSTAT>(0x860, plugin)) forms[5] = cue;
        }

        auto* cell = player->GetParentCell();
        if (!cell) return;
        if (player->GetWorldspace()) {
            auto* exterior = RE::TES::GetSingleton()->GetCell(origin);
            if (exterior && exterior->IsAttached()) cell = exterior;
            else if (remote) return;
        }
        if (placement && !placement->preview[1]->Is3DLoaded()) {
            Notify("SkyBilliards: wait for the table preview to load.");
            return;
        }
        const auto handle = Spawn(*player, *forms[0], origin, cell, 1.0f, heading);
        if (!handle) {
            Notify("SkyBilliards: table placement failed. See SkyBilliards.log.");
            return;
        }
        auto visual = !remote && placement ? std::move(placement->preview[1]) : Ref{};
        const float height = Scale * GetPrivateProfileIntW(L"World", L"SurfaceHeight", 35, Ini.c_str());
        table.emplace(Table{origin, cell->GetFormID(), player->GetFormID(), player->GetWorldspace(), handle, height, forms});
        table->heading = heading;
        table->remote = remote;
        table->style = style;
        for (unsigned i = 0; i < table->ballForms.size(); ++i) {
            const unsigned classic = i == 0 ? 1 : i < 8 ? 2 : i == 8 ? 3 : 4;
            auto* form = forms[classic];
            RE::FormID id{};
            if (i == 0 || i == 8) {
                if (style.balls >= 2) id = i == 0 ? 0x85E : 0x85F;
            } else if (style.balls == 1 || style.balls == 3) {
                const auto first = style.balls == 1 ? 0x840u : 0x850u;
                id = first + (i < 8 ? i - 1 : i - 2);
            } else if (style.balls == 2) {
                id = i < 8 ? 0x84E : 0x84F;
            }
            if (id) {
                if (auto* variant = data->LookupForm<RE::TESObjectSTAT>(id, plugin)) form = variant;
            }
            table->ballForms[i] = form;
        }
        table->visual = visual ? std::move(visual) : handle;
        SKSE::log::debug("Table placed: collision {:08X}, visual {:08X}",
            handle->GetFormID(), table->visual->GetFormID());
        if (!remote) CancelPlacement();
        table->travelPackage = data->LookupForm<RE::TESPackage>(0x806, plugin);
        active = true;
        if (!remote) {
            if (!billiards::bridge::Available()) billiards::bridge::RequestEnableForSend();
            billiards::bridge::MarkActivity();
        }
        if (remote) SKSE::log::warn("SkyBridge placed remote table at ({},{},{}) heading={}", origin.x, origin.y, origin.z, heading);
        if (!remote) Notify("SkyBilliards: look at the table and use Activate.");
    }

    void ConfirmPlacement()
    {
        if (!placement || table) {
            return;
        }
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !player->GetParentCell() || !player->Is3DLoaded() || player->IsDead()) {
            SKSE::log::warn("Table placement aborted, player/cell/3D unavailable");
            Notify("SkyBilliards: player not ready.");
            return;
        }
        if (player->GetWorldspace() != placement->world) {
            CancelPlacement();
            active = false;
            return;
        }
        if (player->GetParentCell()->GetFormID() != placement->cell) return;
        if (!placement->valid) {
            Notify("SkyBilliards: all four feet need a level, clear spot.");
            return;
        }
        PlaceTable(player, placement->origin, placement->heading, false, placement->style);
    }


    bool InTableArea(const RE::PlayerCharacter& player)
    {
        const auto* cell = player.GetParentCell();
        if (!cell || !table || player.GetWorldspace() != table->world) {
            return false;
        }
        if (!table->world && cell->GetFormID() != table->cell) return false;
        return player.GetPosition().GetDistance(table->origin) <= (table->remote || NetworkPool::Background() ? 4096.0f : 1400.0f);
    }

    void StartGame(std::string opponentName = {}, float npcSkill = 1.0f, RE::ActorHandle opponent = {},
        std::optional<Wager> wager = std::nullopt, bool localTwoPlayer = false, bool wait = false)
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!table || !table->ref || !player || !InTableArea(*player) || player->IsDead()) {
            SKSE::log::warn("Start discarded: table or player cell unavailable");
            return;
        }
        if (!winnerBanner.name.empty() && !winnerBanner.dismissed) winnerBanner.dismissed = Clock::now();
        const bool reuseRack = game && game->waiting && !wait;
        if (!reuseRack) {
            ResetGame(false);
            game.emplace();
            game->waiting = wait;
            game->owner = player->GetFormID();
        }
        game->localTwoPlayer = localTwoPlayer;
        game->opponentName = std::move(opponentName);
        game->npcSkill = npcSkill;
        if (!reuseRack) {
            const auto surface = table->origin + RE::NiPoint3{0, 0, table->height};
            for (unsigned i = 0; i < game->balls.size(); ++i) {
                const auto pos = game->match.Balls()[i].position;
                game->balls[i] = Spawn(*player, *table->ballForms[i], TablePoint({
                    Scale * pos.x, Scale * pos.y, table->height + Scale * billiards::Match::Radius}), table->ref->GetParentCell());
                if (!game->balls[i]) {
                    ResetGame(false);
                    Notify("SkyBilliards: ball creation failed. See SkyBilliards.log.");
                    return;
                }

            }
            game->aim = Spawn(*player, *table->forms[5], surface, table->ref->GetParentCell());
            if (!game->aim) {
                ResetGame(false);
                Notify("SkyBilliards: cue creation failed. See SkyBilliards.log.");
                return;
            }
            ShowCue(false);
        }
        game->waiting = wait;
        if (reuseRack) game->reportedModels = false;
        game->opponent = opponent;
        game->wager = std::move(wager);
        if (auto npc = opponent.get()) {
            game->opponentStand = npc->GetPosition();
            game->pausedOpponentAI = false;
            auto& flags = npc->GetActorRuntimeData().boolFlags;
            game->blockedOpponent = !flags.any(RE::Actor::BOOL_FLAGS::kMovementBlocked);
            flags.set(RE::Actor::BOOL_FLAGS::kMovementBlocked);
        }
    }

    RE::PackageLocation* TravelLocation()
    {
        auto* package = table ? table->travelPackage : nullptr;
        auto* custom = package ? skyrim_cast<RE::TESCustomPackageData*>(package->data) : nullptr;
        if (!custom || !custom->data.data) {
            return nullptr;
        }
        for (std::uint16_t i = 0; i < custom->data.dataSize; ++i) {
            auto* entry = custom->data.data[i];
            if (auto* location = entry ? skyrim_cast<RE::BGSPackageDataLocation*>(entry) : nullptr) {
                return location->pointer;
            }
        }
        return nullptr;
    }

    bool SetTravelOverride(RE::Actor& npc, bool add)
    {
        auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
        const RE::BSFixedString actorUtil("ActorUtil");
        if (!table || !table->travelPackage || !vm || !vm->TypeIsValid(actorUtil)) {
            return false;
        }
        RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback;
        auto* args = add ? RE::MakeFunctionArguments(&npc, static_cast<RE::TESPackage*>(table->travelPackage), std::int32_t{100}, std::int32_t{1})
                         : RE::MakeFunctionArguments(&npc, static_cast<RE::TESPackage*>(table->travelPackage));
        return vm->DispatchStaticCall(actorUtil, RE::BSFixedString(add ? "AddPackageOverride" : "RemovePackageOverride"),
            args, callback);
    }

    void StopNpcTravel()
    {
        if (!invitation) {
            return;
        }
        if (auto npc = invitation->npc.get()) {
            if (invitation->overrideSent) {
                SetTravelOverride(*npc, false);
            }
            if (auto* location = TravelLocation()) {
                location->locType = RE::PackageLocation::Type::kNearSelf;
                location->data.refHandle = {};
            }
            npc->EvaluatePackage(true, false);
        }
        invitation->overrideSent = false;
    }

    void ReleaseInvitationHold()
    {
        if (auto npc = invitation->npc.get()) {
            if (invitation->holdMovement) npc->GetActorRuntimeData().boolFlags.reset(RE::Actor::BOOL_FLAGS::kMovementBlocked);
            if (invitation->holdAI) npc->EnableAI(true);
        }
    }

    void CancelInvitation(bool keepRack)
    {
        CloseWagerWindow();
        CloseWaitingWindow();
        if (invitation && invitation->npc) {
            if (!keepRack) ReleaseInvitationHold();
            StopNpcTravel();
        }
        invitation.reset();
        if (!keepRack && game && game->waiting) ResetGame();
    }

    void ShowWaiting();
    void ShowStakePicker();

    void RetryInvitation()
    {
        if (invitation) {
            ReleaseInvitationHold();
            StopNpcTravel();
            if (auto npc = invitation->npc.get()) {
                invitation->lastDeclined = npc->GetFormID();
            }
            invitation->npc = {};
            invitation->phase = InvitePhase::Waiting;
            invitation->stakes.clear();
            invitation->holdAI = false;
            invitation->holdMovement = false;
        }
    }

    void CallNpc()
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* location = TravelLocation();
        if (!location || !player || !table || !invitation) {
            Notify("SkyBilliards: Travel package unavailable.");
            return;
        }

        RE::Actor* candidate = nullptr;
        float nearest = 2000.0f;
        RE::TES::GetSingleton()->ForEachReferenceInRange(table->ref.get(), 2000.0f, [&](RE::TESObjectREFR* ref) {
            auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
            if (!actor || actor == player || actor->GetFormID() == invitation->lastDeclined ||
                actor->IsDead() || actor->IsDisabled() || actor->IsChild() || !actor->Is3DLoaded() ||
                actor->IsDynamicForm() || actor->IsInCombat() || actor->IsHostileToActor(player) || !actor->HasKeywordString("ActorTypeNPC")) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            const float distance = actor->GetPosition().GetDistance(table->origin);
            if (distance < nearest) {
                nearest = distance;
                candidate = actor;
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });
        if (!candidate) {
            invitation->lastDeclined = 0;
            Notify("No players nearby. Activate the table to try again.");
            return;
        }

        invitation->npc = candidate->GetHandle();
        const auto* name = candidate->GetDisplayFullName();
        invitation->name = name && *name ? name : "NPC";
        const float speech = candidate->AsActorValueOwner()->GetActorValue(RE::ActorValue::kSpeech);
        bool ruler = false;
        candidate->VisitFactions([&](RE::TESFaction* faction, std::int8_t rank) {
            const auto* editorId = faction ? faction->GetFormEditorID() : nullptr;
            const std::string_view id = editorId ? editorId : "";
            ruler |= rank >= 0 && (id.find("Jarl") != id.npos || id.find("Ruling") != id.npos);
            return false;
        });
        invitation->skill = ruler ? 1.0f : std::clamp(
            0.15f + candidate->GetLevel() * 0.010f + speech * 0.004f, 0.15f, 0.97f);
        invitation->phase = InvitePhase::Approaching;
        invitation->called = Clock::now();
        location->locType = RE::PackageLocation::Type::kNearReference;
        location->data.refHandle = table->ref->GetHandle();
        location->rad = 165;
        invitation->overrideSent = SetTravelOverride(*candidate, true);
        if (!invitation->overrideSent) {
            candidate->PutCreatedPackage(table->travelPackage, true, false, true);
        }
        candidate->EvaluatePackage(true, false);
        Notify(std::format("{} is coming to the table.", invitation->name).c_str());
        SKSE::log::debug("Called NPC {}: distance {}, skill {}, ActorUtil={}",
            invitation->name, nearest, invitation->skill, invitation->overrideSent);
    }

#include "OnlinePool.inc"

    bool VacancyVisible()
    {
        const auto& online = NetworkPool::online;
        if (online.id) return online.phase == 1 && online.accepting;
        return invitation && invitation->phase == InvitePhase::Waiting && IsWaitingWindowOpen() && !IsTrainingWindowOpen();
    }

    void LeaveOnlineNpc()
    {
        if (NetworkPool::online.phase != 2 || NetworkPool::online.mode != 2 || NetworkPool::Side() != 0 || (game && !game->waiting)) return;
        if (!NetworkPool::Interact(true)) CancelInvitation();
    }

    void WaitingChoice(std::uint8_t button)
    {
        if (!table) return;
        if (button == 7) {
            if (!OpenTrainingWindow() && !NetworkPool::online.id) {
                RE::MessageBoxMenu::Create("Difficulty", [](std::uint8_t choice) {
                    SKSE::GetTaskInterface()->AddTask([choice] {
                        WaitingChoice(choice < 4 ? static_cast<std::uint8_t>(8 + choice) : 2);
                    });
                }, 0, 0, 10, "Easy", "Medium", "Hard", "Extreme", "Cancel");
            }
            return;
        }
        if (button >= 8 && button <= 11) {
            constexpr std::array skills{0.10f, 0.50f, 0.80f, 1.0f};
            const float skill = skills[button - 8];
            auto& online = NetworkPool::online;
            if (online.id) {
                if (online.phase != 1 || NetworkPool::Side() != 0) return;
                online.trainingSkill = skill;
                NetworkPool::SelectMode(NetworkPool::TrainingMode);
            } else if (invitation && invitation->phase == InvitePhase::Waiting) {
                CancelInvitation(true);
                StartGame("CPU", skill);
            }
            return;
        }
        if (NetworkPool::online.phase == 1 && NetworkPool::online.token) {
            NetworkPool::SelectMode(button == 0 ? 2u : button == 1 ? 1u : 0u);
            return;
        }
        if (!invitation || invitation->phase != InvitePhase::Waiting) return;
        if (NetworkPool::online.phase == 2 && NetworkPool::online.mode == 2) {
            if (button == 0) CallNpc();
            else LeaveOnlineNpc();
            return;
        }
        if (button == 0) CallNpc();
        else if (button == 1) {
            CancelInvitation(true);
            StartGame({}, 1.0f, {}, std::nullopt, true);
        } else CancelInvitation();
    }

    void ShowWaiting()
    {
        if (!NetworkPool::online.id && !game && invitation) StartGame({}, 1.0f, {}, std::nullopt, false, true);
        if (!OpenWaitingWindow() && !NetworkPool::online.id) {
            RE::MessageBoxMenu::Create("Waiting for a player", [](std::uint8_t choice) {
                SKSE::GetTaskInterface()->AddTask([choice] { WaitingChoice(choice == 0 ? 7 : choice - 1); });
            }, 0, 0, 10, "Training", "Call Someone", "Local", "Cancel");
        }
    }

    std::vector<Stake> AvailableStakes(RE::Actor& actor, int goldLimit)
    {
        const auto inventory = actor.GetInventory([](RE::TESBoundObject& form) { return form.GetFormID() == 0xF; });
        for (const auto& [item, entry] : inventory) {
            const int count = std::min(entry.first, goldLimit);
            if (count > 0) return {{item->GetFormID(), count, count, std::format("{} gold", count)}};
        }
        return {};
    }

    bool HasStake(RE::Actor& actor, const Stake& stake)
    {
        const auto stakes = AvailableStakes(actor, stake.count);
        return std::ranges::any_of(stakes, [&](const Stake& item) {
            return item.id == stake.id && item.count >= stake.count;
        });
    }

    void PayWager(int winner)
    {
        auto wager = std::exchange(game->wager, std::nullopt);
        auto npc = game->opponent.get();
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!wager || !npc || !player) {
            return;
        }
        auto* loser = winner == 0 ? npc.get() : player;
        auto* recipient = winner == 0 ? player : npc.get();
        const auto stakes = winner == 0 ? std::vector<Stake>{wager->npc} : std::move(wager->player);
        if (!std::ranges::all_of(stakes, [&](const Stake& stake) { return HasStake(*loser, stake); })) {
            Notify("The wager is no longer available.");
            return;
        }
        for (const auto& stake : stakes) {
            if (auto* item = RE::TESForm::LookupByID<RE::TESBoundObject>(stake.id)) {
                loser->RemoveItem(item, stake.count, RE::ITEM_REMOVE_REASON::kStoreInContainer, nullptr, recipient);
            }
        }
    }

    void ConfirmStake(std::vector<Stake> chosen)
    {
            if (!invitation || invitation->phase != InvitePhase::Offer || chosen.size() > 3) {
                return;
            }
            auto npc = invitation->npc.get();
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!npc || !player || !table || npc->IsDead() || npc->IsInCombat()) {
                RetryInvitation();
                Notify("The opponent is no longer available.");
                ShowWaiting();
                return;
            }
            std::optional<Wager> wager;
            if (!chosen.empty()) {
                const auto& offer = invitation->offer;
                int totalValue = 0;
                const bool present = std::ranges::all_of(chosen, [&](const Stake& stake) {
                    totalValue += stake.value;
                    return HasStake(*player, stake);
                });
                if (!offer || !present || !HasStake(*npc, *offer) || totalValue < offer->value) {
                    Notify(std::format("{} declined the offer.", invitation->name).c_str());
                    RetryInvitation();
                    ShowWaiting();
                    return;
                }
                wager = Wager{std::move(chosen), *offer};
            }
            auto name = invitation->name;
            const auto opponent = invitation->npc;
            const float skill = invitation->skill;
            const bool restoreAI = invitation->holdAI;
            const bool restoreMovement = invitation->holdMovement;
            CancelInvitation(true);
            Notify(std::format("{} accepted the match.", name).c_str());
            StartGame(std::move(name), skill, opponent, std::move(wager));
            if (game && game->opponent == opponent) {
                if (NetworkPool::online.phase == 2 && NetworkPool::online.mode == 2)
                    NetworkPool::AttachGame();
                game->pausedOpponentAI |= restoreAI;
                game->blockedOpponent |= restoreMovement;
            } else {
                if (restoreMovement) npc->GetActorRuntimeData().boolFlags.reset(RE::Actor::BOOL_FLAGS::kMovementBlocked);
                if (restoreAI) npc->EnableAI(true);
                npc->EvaluatePackage(true, false);
            }
    }

    bool OpenWagerWindow(const Invitation& offer);

    void ShowStakePicker()
    {
        if (invitation && invitation->phase == InvitePhase::Offer && !OpenWagerWindow(*invitation)) {
            RE::MessageBoxMenu::Create("Inventory window unavailable. Play without a wager?",
                [](std::uint8_t button) {
                    SKSE::GetTaskInterface()->AddTask([button] {
                        if (button == 0) ConfirmStake({});
                        else {
                            LeaveOnlineNpc();
                            CancelInvitation();
                        }
                    });
                }, 0, 0, 10, "Play", "Cancel");
        }
    }

    void UpdateInvitation(RE::PlayerCharacter& player)
    {
        if (invitation && invitation->phase == InvitePhase::Offer) {
            if (auto npc = invitation->npc.get(); npc && !npc->IsDead() && !npc->IsInCombat()) {
                npc->GetActorRuntimeData().boolFlags.set(RE::Actor::BOOL_FLAGS::kMovementBlocked);
                if (npc->GetPosition().GetDistance(invitation->holdAt) > 10.0f) npc->SetPosition(invitation->holdAt, true);
            }
            return;
        }
        if (!invitation || invitation->phase != InvitePhase::Approaching ||
            RE::UI::GetSingleton()->GameIsPaused()) {
            return;
        }
        auto npc = invitation->npc.get();
        const auto elapsed = Clock::now() - invitation->called;
        if (!npc || npc->IsDead() || npc->IsInCombat() || elapsed > 60s) {
            StopNpcTravel();
            RetryInvitation();
            Notify("The opponent could not reach the table.");
            ShowWaiting();
            return;
        }
        if (npc->GetPosition().GetDistance(table->origin) > 175.0f ||
            player.GetPosition().GetDistance(table->origin) > 240.0f) {
            return;
        }

        invitation->holdAt = npc->GetPosition();
        invitation->holdAI = false;
        auto& flags = npc->GetActorRuntimeData().boolFlags;
        invitation->holdMovement = !flags.any(RE::Actor::BOOL_FLAGS::kMovementBlocked);
        flags.set(RE::Actor::BOOL_FLAGS::kMovementBlocked);
        npc->NotifyAnimationGraph(RE::BSFixedString("IdleForceDefaultState"));
        invitation->phase = InvitePhase::Offer;
        const int budget = 8 + static_cast<int>(invitation->skill * 42);
        auto offers = AvailableStakes(*npc, budget);
        invitation->offer.reset();
        if (!offers.empty()) {
            const auto selected = std::ranges::min_element(offers, {}, [budget](const Stake& stake) {
                return std::abs(stake.value - budget);
            });
            invitation->offer = *selected;
            invitation->stakes = AvailableStakes(player, std::numeric_limits<int>::max());
        }
        std::ranges::sort(invitation->stakes, {}, &Stake::label);
        ShowStakePicker();
    }



    bool AimingAtTable(const Table& aimedTable)
    {
        RE::NiPoint3 origin, ray;
        if (!CameraRay({0.5f, 0.5f}, origin, ray)) {
            return false;
        }

        const auto relative = RotateHorizontal(origin - aimedTable.origin, -aimedTable.heading);
        ray = RotateHorizontal(ray, -aimedTable.heading);
        const std::array axes{relative.x, relative.y, relative.z};
        const std::array direction{ray.x, ray.y, ray.z};
        const std::array low{-56.0f * Scale, -31.0f * Scale, 0.65f * aimedTable.height};
        const std::array high{56.0f * Scale, 31.0f * Scale, aimedTable.height + 5.0f * Scale};

        float enter = 0.0f;
        float exit = 480.0f;
        for (unsigned i = 0; i < axes.size(); ++i) {
            if (std::abs(direction[i]) < 0.00001f) {
                if (axes[i] < low[i] || axes[i] > high[i]) {
                    return false;
                }
                continue;
            }
            const float a = (low[i] - axes[i]) / direction[i];
            const float b = (high[i] - axes[i]) / direction[i];
            enter = std::max(enter, std::min(a, b));
            exit = std::min(exit, std::max(a, b));
            if (enter > exit) {
                return false;
            }
        }
        return true;
    }

    bool NearTable(const RE::PlayerCharacter& player, const Table& candidate)
    {
        const auto offset = candidate.origin - player.GetPosition();
        const auto local = RotateHorizontal(offset, -candidate.heading);
        const float edgeX = std::max(0.0f, std::abs(local.x) - 56.0f * Scale);
        const float edgeY = std::max(0.0f, std::abs(local.y) - 31.0f * Scale);
        const float heading = player.GetAngleZ();
        const float facing = offset.x * std::sin(heading) + offset.y * std::cos(heading);
        return std::abs(offset.z) < 55.0f && std::hypot(edgeX, edgeY) <= 45.0f &&
            (facing > 0.0f || (edgeX == 0.0f && edgeY == 0.0f));
    }

    bool CanActivateTable(const RE::PlayerCharacter& player, const Table& candidate, RE::ObjectRefHandle target)
    {
        return player.GetPosition().GetDistance(candidate.origin) <= 240.0f &&
            (target == candidate.ref->GetHandle() || target == candidate.visual->GetHandle() ||
                AimingAtTable(candidate) || (!target && NearTable(player, candidate)));
    }

    RE::ObjectRefHandle TableCrosshairTarget()
    {
        const auto* pick = RE::CrosshairPickData::GetSingleton();
        return pick ? pick->GetActiveTarget() : RE::ObjectRefHandle{};
    }

    bool MatchInProgress(const NetworkPool::Session& session, const std::optional<Game>& match)
    {
        if (match && !match->waiting) return match->match.Winner() < 0;
        return !session.owner && session.phase == 2 && !session.outcome &&
            (session.mode != 0 || session.betStage == 2);
    }

    void Activate(RE::ObjectRefHandle selected, bool sneaking, bool focused)
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || player->IsDead() || placement || focused != (game && game->previousCamera)) return;
        if (!table || table->ref->GetHandle() != selected) {
            if (focused || !NetworkPool::SelectAimedScene(*player, true, nullptr, selected)) return;
            active = true;
        }
        if (!table || (!focused && player->GetPosition().GetDistance(table->origin) > 240.0f)) return;
        const auto reset = [&] {
            const auto& online = NetworkPool::online;
            if (table->remote) {
                if (online.phase == 1 && online.token) NetworkPool::Interact(true);
                else Notify("Only the table host can reset this game.");
                return;
            }
            if (online.phase == 2 && online.owner) {
                if (NetworkPool::Interact(true)) ClearWinnerBanner();
                return;
            }
            if (online.owner && online.phase == 1) {
                if (online.token) NetworkPool::Interact(true);
                else NetworkPool::FreeSeat();
            }
            CancelInvitation();
            ResetGame();
            ClearWinnerBanner();
            Notify("Game reset.");
        };
        const bool running = MatchInProgress(NetworkPool::online, game);
        if (sneaking) {
            if (running) reset();
            return;
        }
        if (focused) {
            ReleaseFocus();
            return;
        }
        if (NetworkPool::Interact(false)) return;
        if (invitation) {
            if (invitation->phase == InvitePhase::Waiting) {
                ShowWaiting();
            } else if (invitation->phase == InvitePhase::Offer) {
                ShowStakePicker();
            } else {
                Notify(std::format("{} is coming to the table.", invitation->name).c_str());
            }
            return;
        }
        if (game && game->match.Winner() < 0) {
            if (game->reportedModels) Focus();
            return;
        }
        SKSE::log::debug("Activate: opening mode menu");
        invitation.emplace();
        ShowWaiting();
    }

    void KeepPlayerOutsideTable(RE::PlayerCharacter& player)
    {
        constexpr float halfX = 118.0f;
        constexpr float halfY = 67.0f;
        const auto now = Clock::now();
        const float dt = std::clamp(std::chrono::duration<float>(now - table->lastContactUpdate).count(), 0.0f, 0.05f);
        table->lastContactUpdate = now;
        const auto feet = player.GetPosition();
        const auto previous = table->previousFeet;
        table->previousFeet = feet;
        const auto offset = RotateHorizontal(feet - table->origin, -table->heading);
        if (!table->visual->Get3D() || (game && game->previousCamera && game->view != View::Walk) || offset.z < -100 ||
            std::abs(offset.x) >= halfX || std::abs(offset.y) >= halfY) {
            return;
        }

        const float surface = table->origin.z + table->height;
        const bool liveMatch = game && game->match.Winner() < 0;
        const bool onTop = feet.z >= surface - 2.0f && feet.z <= surface + 5.0f;
        const bool xFace = std::abs(offset.x) / halfX >= std::abs(offset.y) / halfY;
        auto corrected = offset;
        if (onTop && liveMatch && (!previous || feet.z <= previous->z + 0.25f)) {
            // Slide toward the nearest slope of a virtual pyramid above the tabletop.
            const float drift = 150.0f * dt;
            if (xFace) {
                corrected.x += std::copysign(drift, offset.x);
            } else {
                corrected.y += std::copysign(drift, offset.y);
            }
        } else if (feet.z < surface - 2.0f) {
            const auto last = previous ? RotateHorizontal(*previous - table->origin, -table->heading) : offset;
            const bool crossedTop = previous && previous->z >= surface + 0.5f &&
                std::abs(last.x) < halfX && std::abs(last.y) < halfY;
            if (crossedTop) {
                corrected.z = table->height + 0.6f;
            } else if (xFace) {
                corrected.x = std::copysign(halfX + 0.5f, offset.x);
            } else {
                corrected.y = std::copysign(halfY + 0.5f, offset.y);
            }
        }
        corrected = TablePoint(corrected);
        if (corrected.GetDistance(feet) > 0.001f) {
            player.SetPosition(corrected, true);
            table->previousFeet = corrected;
        }
    }

    struct HiddenNpc
    {
        RE::ActorHandle actor;
        RE::NiPointer<RE::NiAVObject> model;
    };
    std::vector<HiddenNpc> hiddenNpcs;

    void RestoreHiddenNpcs()
    {
        for (const auto& npc : hiddenNpcs) npc.model->SetAppCulled(false);
        hiddenNpcs.clear();
    }

    void HideNpcsInsideTable()
    {
        if (!table->visual->Get3D()) {
            RestoreHiddenNpcs();
            return;
        }
        const auto inside = [](RE::Actor& actor, float margin) {
            if (actor.IsPlayerRef() || actor.IsDead() || actor.IsDisabled()) return false;
            const auto point = RotateHorizontal(actor.GetPosition() - table->origin, -table->heading);
            return point.z >= -25.0f && point.z < table->height - 2.0f &&
                std::abs(point.x) < 119.0f + margin && std::abs(point.y) < 68.0f + margin;
        };
        std::erase_if(hiddenNpcs, [&](const HiddenNpc& npc) {
            const auto actor = npc.actor.get();
            if (actor && actor->Get3D() == npc.model.get() && inside(*actor, 3.0f)) {
                npc.model->SetAppCulled(true);
                return false;
            }
            npc.model->SetAppCulled(false);
            return true;
        });
        RE::TES::GetSingleton()->ForEachReferenceInRange(table->ref.get(), 175.0f, [&](RE::TESObjectREFR* ref) {
            auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
            auto* model = actor && inside(*actor, 0.0f) ? actor->Get3D() : nullptr;
            // Preserve culling set by the engine or another mod.
            if (model && !model->GetAppCulled()) {
                model->SetAppCulled(true);
                hiddenNpcs.push_back({actor->GetHandle(), RE::NiPointer<RE::NiAVObject>{model}});
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });
    }

    void Update()
    {
        TraceSceneCamera();
        std::erase_if(departingBalls, [](const DepartingBall& ball) {
            const auto progress = TransitionProgress(ball.start);
            if (progress >= 1.0f) {
                Remove(ball.ref);
                return true;
            }
            if (auto* model = ball.ref->Get3D()) SetMeshOpacity(*model, ball.opacity * (1.0f - progress));
            return false;
        });
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (placement) {
            const auto* cell = player ? player->GetParentCell() : nullptr;
            if (player && (player->IsDead() || (cell && player->GetWorldspace() != placement->world))) {
                SKSE::log::debug("Placement cancelled: player left the placement area or died");
                CancelPlacement();
                active = false;
            } else if (auto* ui = RE::UI::GetSingleton(); cell && ui && !ui->GameIsPaused()) {
                UpdatePlacement(*player);
            }
            return;
        }
        if (!table) {
            active = !departingBalls.empty();
            return;
        }
        if (!player || !player->GetParentCell()) return;
        if (player->IsDead() || !table->ref) {
            RemoveTable();
            return;
        }
        if (!InTableArea(*player)) {
            auto& session = NetworkPool::online;
            if (session.phase == 2 && game && game->onlineMatch) {
                if (session.outOfArea == Clock::time_point{}) {
                    session.outOfArea = Clock::now();
                    ReleaseFocus();
                }
                if (Clock::now() - session.outOfArea < NetworkPool::ReconnectGrace) return;
            }
            RemoveTable();
            return;
        }
        NetworkPool::online.outOfArea = {};
        auto* visualRoot = table->visual->Get3D();
        if (visualRoot && table->preparedVisual.get() != visualRoot) {
            if (table->visual != table->ref) {
                table->visual->SetAngle({0, 0, table->heading});
                table->visual->SetPosition(table->origin);
                table->visual->Update3DPosition(false);
                visualRoot = table->visual->Get3D();
                if (!visualRoot) return;
                SetMeshOpacity(*visualRoot, 1.0f);
            }
            table->preparedVisual.reset(visualRoot);
            SKSE::log::debug("Table visual ready: {:08X}", table->visual->GetFormID());
        }
        ShowModel(table->visual, true);
        if (table->ref != table->visual) ShowModel(table->ref, !visualRoot);
        RefreshTurnColors();
        UpdateWinnerBanner();
        KeepPlayerOutsideTable(*player);
        const auto contactTime = Clock::now();
        // Give the engine time to insert the new obstacle before asking nearby actors to repath.
        if (!table->navCutReplanned && table->ref->Is3DLoaded()) {
            if (!table->navCutReady) table->navCutReady = contactTime + 350ms;
            if (contactTime >= *table->navCutReady && !RE::UI::GetSingleton()->GameIsPaused()) {
                table->navCutReplanned = true;
                RE::TES::GetSingleton()->ForEachReferenceInRange(table->ref.get(), 450.0f, [](RE::TESObjectREFR* ref) {
                    auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
                    if (actor && !actor->IsPlayerRef() && actor->Is3DLoaded() && !actor->IsDead() &&
                        !actor->IsInCombat() && (!invitation || invitation->npc.get().get() != actor) &&
                        (!game || game->opponent.get().get() != actor)) {
                        actor->EvaluatePackage(true, false);
                    }
                    return RE::BSContainer::ForEachResult::kContinue;
                });
                SKSE::log::debug("Requested nearby NPC repath after NavCut loaded");
            }
        }
        if (contactTime >= table->nextNpcContactCheck && !RE::UI::GetSingleton()->GameIsPaused()) {
            table->nextNpcContactCheck = contactTime + 40ms;
            HideNpcsInsideTable();
        }
        UpdateInvitation(*player);
        if (game && game->opponent) {
            const auto npc = game->opponent.get();
            if (!npc || npc->IsDead() || npc->IsInCombat() || npc->IsHostileToActor(player)) {
                InterruptOpponentMatch();
            } else if (!RE::UI::GetSingleton()->GameIsPaused()) {
                npc->GetActorRuntimeData().boolFlags.set(RE::Actor::BOOL_FLAGS::kMovementBlocked);
                if (npc->GetPosition().GetDistance(game->opponentStand) > 18.0f) {
                    npc->SetPosition(game->opponentStand, true);
                }
            }
        }
        if (!table->reported3D && Clock::now() - table->placed >= 500ms) {
            table->reported3D = true;
            const auto pos = table->visual->GetPosition();
            SKSE::log::debug("Table {:08X}: 3D loaded={}, disabled={}, position=({}, {}, {})",
                table->visual->GetFormID(), table->visual->Is3DLoaded(), table->visual->IsDisabled(), pos.x, pos.y, pos.z);
            if (auto* model = table->visual->Get3D()) {
                const auto& bound = model->worldBound;
                SKSE::log::debug("Table root: culled={}, bound radius={}, origin Z={}",
                    model->GetAppCulled(), bound.radius, model->world.translate.z);
            }
        }
        if (!game) {
            return;
        }
        if (game->reportedModels && (!game->renderRoot ||
            game->renderRoot->parent != table->visual->Get3D())) {
            DrawBalls();
        }
        const auto now = Clock::now();
        if (!game->reportedModels) {
            DrawBalls();
            if (game->ballFadeIn && TransitionProgress(*game->ballFadeIn) < 1.0f) return;
            const auto loaded = std::ranges::count_if(game->balls, [](const Ref& ball) {
                return ball->Get3D() != nullptr;
            });
            const bool cueLoaded = game->aim->Get3D() != nullptr;
            const bool ready = loaded == std::ssize(game->balls) && cueLoaded && game->renderRoot;
            ShowCue(false);
            if (RE::UI::GetSingleton()->GameIsPaused()) {
                return;
            }
            if (ready || now - game->created >= 3s) {
                game->reportedModels = true;
                SKSE::log::debug("Match 3D: {}/{} balls, cue={}, surface Z={}",
                    loaded, game->balls.size(), cueLoaded, table->origin.z + table->height);
                for (unsigned i = 0; i < game->balls.size(); ++i) {
                    const auto& ref = game->balls[i];
                    const auto pos = ref->GetPosition();
                    const auto* node = ref->Get3D();
                    SKSE::log::debug("Ball {}: form={:08X}, loaded={}, ref=({}, {}, {}), model Z={}, bound radius={}",
                        i, ref->GetFormID(), node != nullptr, pos.x, pos.y, pos.z,
                        node ? node->world.translate.z : 0.0f, node ? node->worldBound.radius : 0.0f);
                }
                if (!ready) {
                    CancelInvitation();
                    ResetGame(false);
                    Notify("SkyBilliards: models did not load. Activate to retry.");
                    return;
                }
                if (!game->waiting && (!game->onlineMatch || game->onlineSide >= 0)) Focus();
            }
            return;
        }
        if (!game->prediction && !RE::UI::GetSingleton()->GameIsPaused()) UpdateTurnAura();
        if (game->waiting || (!game->previousCamera && !game->onlineMatch)) {
            return;
        }
        const float elapsed = std::chrono::duration<float>(now - game->updated).count();
        game->updated = now;
        if (game->walkExitFrame && *game->walkExitFrame != thirdPersonFrames.load() &&
            !RE::UI::GetSingleton()->GameIsPaused()) NextView(true);
        if (game->previousCamera && game->view != View::Walk &&
            !RE::PlayerCamera::GetSingleton()->IsInFreeCameraMode()) {
            ReleaseFocus();
            return;
        }
        if (RE::UI::GetSingleton()->GameIsPaused()) {
            game->charge.reset();
            return;
        }
        if (game->onlineMatch) NetworkPool::StartReceivedShot(now);
        const float smoothing = 1 - std::exp(-14.0f * std::min(elapsed, 0.075f));
        game->zoom = std::lerp(game->zoom, game->targetZoom, smoothing);
        game->orbit = std::lerp(game->orbit, game->targetOrbit, smoothing);
        if (game->aiming && !game->swing && !game->match.Moving()) {
            const float turn = std::remainder(game->targetAngle - game->angle, 2 * std::numbers::pi_v<float>);
            game->angle = std::remainder(game->angle + turn * smoothing, 2 * std::numbers::pi_v<float>);
        }
        if (!game->onlineReleased && !game->swing && !game->match.Moving()) {
            game->cueSlope = std::lerp(game->cueSlope, RequiredCueSlope(), smoothing);
        }
        if (game->previousCamera && !game->viewReported && now - game->focusAt > 120ms) {
            game->viewReported = true;
            if (auto* lens = SceneCamera()) {
                const auto pos = lens->world.translate;
                const auto* ball = game->ballModels[0] ? game->ballModels[0].get() : game->balls[0]->Get3D();
                float x{}, y{}, z{};
                const bool projected = ball && lens->WorldPtToScreenPt3(ball->world.translate, x, y, z, 0.0001f);
                const auto* cue = game->cueModel ? game->cueModel.get() : game->aim->Get3D();
                SKSE::log::debug("Table view: camera=({}, {}, {}), cue ball projected={} ({}, {}), cue hidden={}",
                    pos.x, pos.y, pos.z, projected, x, y, !cue || cue->GetAppCulled());
            }
        }
        if (game->swing) {
            const float elapsedSwing = std::chrono::duration<float>(now - *game->swing).count();
            if (game->onlineShot && elapsedSwing < 0.0f) {
                const float pull = std::clamp(1.0f + elapsedSwing / 0.25f, 0.0f, 1.0f);
                MoveCue(CueIdleGap + CuePull * game->shotCharge * pull);
                return;
            }
            const float progress = std::clamp(elapsedSwing / CueStrikeSeconds, 0.0f, 1.0f);
            MoveCue(std::lerp(CueIdleGap + CuePull * game->shotCharge, billiards::Match::Radius, progress));
            if (progress < 1.0f) {
                return;
            }
            game->swing.reset();
            const float power = game->computerShot ? game->computerShot->power : (1.0f + 22.0f * game->shotCharge) / 23.0f;
            game->shotStart = game->match.Balls()[0].position;
            const float slope = std::max(0.0f, game->cueSlope - 0.13f);
            float horizontalPower = power / std::sqrt(1.0f + slope * slope);
            if (game->onlineShot) {
                horizontalPower = game->onlineShot->power;
                game->angle = game->onlineShot->angle;
                game->onlineShot.reset();
            }
            game->pocketedBeforeShot = std::ranges::count_if(game->match.Balls(), &billiards::Ball::pocketed);
            game->match.Shoot(game->angle, horizontalPower);
            ShowCue(false);
            SKSE::log::debug("{} shot: angle={}, power={}, slope={}", game->computerShot ? "Computer" : "Player", game->angle, horizontalPower, game->cueSlope);
            game->computerShot.reset();
        }
        auto& match = game->match;
        const bool runComputer = !game->onlineMatch ||
            ((NetworkPool::online.mode == 2 || NetworkPool::online.mode == NetworkPool::TrainingMode) && game->onlineSide == 0 &&
                !NetworkPool::online.intent && !NetworkPool::online.shots.contains(NetworkPool::online.applied));
        if (runComputer && !match.Moving() && match.Winner() < 0 && !game->IsHumanTurn() && now >= game->computerAt) {
            if (!game->computerShot) {
                game->computerShot = match.PlanComputerShot();
                if (game->computerShot && game->npcSkill < 1.0f) {
                    const float error = (1.0f - game->npcSkill) * 0.16f;
                    auto& shot = *game->computerShot;
                    static std::mt19937 rng{std::random_device{}()};
                    shot.angle += std::uniform_real_distribution<float>{-error, error}(rng);
                    shot.power *= 0.80f + 0.20f * game->npcSkill;
                }
                game->computerChargeAt = now;
            }
            if (game->computerShot) {
                game->angle = game->targetAngle = game->computerShot->angle;
                const float target = std::clamp((23.0f * game->computerShot->power - 1.0f) / 22.0f, 0.0f, 1.0f);
                const float charge = std::min(target, std::chrono::duration<float>(now - game->computerChargeAt).count() / CueChargeSeconds);
                MoveCue(CueIdleGap + CuePull * charge);
                ShowCue(true);
                if (charge >= target) {
                    game->shotCharge = target;
                    if (game->onlineMatch) {
                        const float slope = std::max(0.0f, game->cueSlope - 0.13f);
                        if (NetworkPool::Shoot(game->angle, game->computerShot->power / std::sqrt(1.0f + slope * slope))) {
                            game->onlineReleased = now;
                            game->computerShot.reset();
                        }
                    } else {
                        game->swing = now;
                    }
                }
                return;
            }
        }
        if (match.Moving()) {
            game->accumulator += std::min(elapsed, 0.075f);
            while (game->accumulator >= billiards::Match::Tick && match.Moving()) {
                match.Step();
                game->accumulator -= billiards::Match::Tick;
            }
            DrawBalls();
        }
        if (!match.Moving() && game->shotStart && !game->prediction) {
            const auto end = match.Balls()[0].position;
            SKSE::log::debug("Shot settled: cue ({}, {}) -> ({}, {})",
                game->shotStart->x, game->shotStart->y, end.x, end.y);
            game->shotStart.reset();
            if (game->onlineMatch) {
                std::uint64_t checksum = 14695981039346656037ull;
                const auto add = [&](std::uint32_t value) { checksum = (checksum ^ value) * 1099511628211ull; };
                for (const auto& ball : match.Balls()) {
                    add(static_cast<std::uint32_t>(std::lround(ball.position.x * 256)));
                    add(static_cast<std::uint32_t>(std::lround(ball.position.y * 256)));
                    add(ball.pocketed);
                }
                add(match.Turn());
                add(match.Winner() + 1);
                add(match.Group(0));
                add(match.Group(1));
                SKSE::log::warn("SkyBridge settled table={} shot={} turn={} winner={} state={:016X}",
                    NetworkPool::online.id, NetworkPool::online.applied - 1, match.Turn(), match.Winner(), checksum);
            }
            game->accumulator = 0;
            game->computerAt = now + 800ms;
            if (match.Winner() >= 0) {
                const int winner = match.Winner();
                auto* player = RE::PlayerCharacter::GetSingleton();
                const auto* playerName = player ? player->GetDisplayFullName() : nullptr;
                const auto name = game->onlineMatch ? NetworkPool::Name(winner) : game->localTwoPlayer ? std::format("Player {}", winner + 1) :
                    winner == 0 ? std::string(playerName && *playerName ? playerName : "Player") :
                    game->opponentName.empty() ? "Computer" : game->opponentName;
                ClearWinnerBanner();
                winnerBanner.name = name;
                winnerBanner.shown = now;
                RefreshTurnColors();
                ReleaseFocus();
                PayWager(match.Winner());
                if (const auto actor = AuraActor(match.Winner())) PlayAura(*actor, winnerAura);
                ReleaseOpponent();
                if (game->onlineMatch) {
                    SKSE::log::warn("SkyBridge match finished table={} winner={} shots={}", NetworkPool::online.id, name, NetworkPool::online.applied);
                    Notify(std::format("{} won the match.", name).c_str());
                    return;
                }
                if (game->localTwoPlayer) {
                    Notify(std::format("Player {} won the match.", match.Winner() + 1).c_str());
                    return;
                }
                if (match.Winner() == 0 || game->opponentName.empty()) {
                    Notify(match.Winner() == 0 ? "8-ball: you won." : "8-ball: computer won.");
                } else {
                    Notify(std::format("{} won the match.", game->opponentName).c_str());
                }
                return;
            } else if (game->onlineMatch) {
                Notify(std::format("{}: {}.", NetworkPool::Name(match.Turn()),
                    game->IsHumanTurn() ? "your turn" : "turn to shoot").c_str());
            } else if (!game->IsHumanTurn()) {
                Notify(game->opponentName.empty() ? "8-ball: computer's turn." : std::format("{} is shooting.", game->opponentName).c_str());
            } else {
                const int group = match.Group(match.Turn());
                const auto* balls = group == 1 ? "red balls" : group == 2 ? "blue balls" : "open table";
                if (game->localTwoPlayer) {
                    Notify(std::format("Player {}: {}.", match.Turn() + 1, balls).c_str());
                } else {
                    Notify(std::format("Your turn: {}.", balls).c_str());
                }
            }
            RefreshTurnColors();
            const auto pocketed = std::ranges::count_if(match.Balls(), &billiards::Ball::pocketed);
            UpdateTurnAura(static_cast<std::size_t>(pocketed) > game->pocketedBeforeShot);
        }
        DrawAim();
    }

    namespace NetworkPool
    {
        bool Background() { return background; }

        void ParkSelected()
        {
            RestoreHiddenNpcs();
            ClearWinnerBanner();
            scenes.emplace_back();
            SwapScene(scenes.back());
        }

        bool ParkSelectedForPlacement()
        {
            if (std::ranges::any_of(scenes, [](const Scene& scene) { return scene.table && !scene.table->remote; })) return false;
            if (!table) return true;
            if (!table->remote || online.token || invitation || (game && game->previousCamera)) return false;
            ParkSelected();
            return true;
        }

        bool SelectAimedScene(RE::PlayerCharacter& player, bool select, const Scene** aimedScene,
            RE::ObjectRefHandle selected)
        {
            if (placement || invitation || Side() >= 0 || online.token ||
                (game && (game->previousCamera || !game->onlineMatch))) return false;
            const auto target = TableCrosshairTarget();
            if (!selected && table && target &&
                (target == table->ref->GetHandle() || target == table->visual->GetHandle())) return false;
            auto found = scenes.end();
            float nearest = 240.0f;
            for (auto it = scenes.begin(); it != scenes.end(); ++it) {
                if (!it->table) continue;
                const auto& candidate = *it->table;
                const float distance = candidate.origin.GetDistance(player.GetPosition());
                if (distance > 240.0f) continue;
                if (selected) {
                    if (selected != candidate.ref->GetHandle()) continue;
                    found = it;
                    break;
                }
                if (target && (target == candidate.ref->GetHandle() || target == candidate.visual->GetHandle())) {
                    found = it;
                    break;
                }
                if (distance <= nearest && CanActivateTable(player, candidate, target)) {
                    nearest = distance;
                    found = it;
                }
            }
            if (found == scenes.end()) return false;
            if (aimedScene) *aimedScene = &*found;
            if (select) {
                RestoreHiddenNpcs();
                ClearWinnerBanner();
                SwapScene(*found);
                if (game && game->renderRoot) game->renderRoot->SetAppCulled(false);
                if (!found->session.id && !found->table) scenes.erase(found);
            }
            return true;
        }

        void RemoveOwnedScene()
        {
            if (table && !table->remote) {
                if (game && game->match.Winner() < 0) Notify("SkyBilliards: end the match before removing the table.");
                else RemoveTable(true);
                return;
            }
            const auto owned = std::ranges::find_if(scenes, [](const Scene& scene) {
                return scene.table && !scene.table->remote;
            });
            if (owned == scenes.end()) return;
            if (owned->game && owned->game->match.Winner() < 0) {
                Notify("SkyBilliards: end the match before removing the table.");
                return;
            }
            background = true;
            SwapScene(*owned);
            RemoveTable(false);
            SwapScene(*owned);
            background = false;
            scenes.erase(owned);
        }

        void RemoveScenes()
        {
            background = true;
            for (auto& scene : scenes) {
                SwapScene(scene);
                Clear(false);
                if (table) RemoveTable(false);
                SwapScene(scene);
            }
            background = false;
            scenes.clear();
        }

        void DrawBackgroundMatch(Clock::time_point now, bool visible)
        {
            if (!game) return;
            const auto draw = [&] {
                if (visible || !game->reportedModels) DrawBalls();
                if (game->renderRoot) game->renderRoot->SetAppCulled(!visible);
                if (!visible) {
                    for (const auto& ball : game->balls) ShowModel(ball, false);
                    if (!game->renderRoot) ShowModel(game->aim, false);
                }
            };
            if (game->waiting) {
                draw();
                return;
            }
            const float elapsed = std::chrono::duration<float>(now - game->updated).count();
            game->updated = now;
            auto& match = game->match;
            if (!game->reportedModels) {
                draw();
                game->reportedModels = game->aim->Is3DLoaded() && game->renderRoot &&
                    std::ranges::all_of(game->balls, [](const Ref& ball) { return ball->Is3DLoaded(); });
                return;
            }
            if (RE::UI::GetSingleton()->GameIsPaused()) return;
            if (game->swing) {
                if (now - *game->swing >= 150ms && game->onlineShot) {
                    const auto shot = *game->onlineShot;
                    match.Shoot(shot.angle, shot.power);
                    game->onlineShot.reset();
                    game->swing.reset();
                    ShowCue(false);
                }
            } else if (!match.Moving()) {
                StartReceivedShot(now);
            }
            if (match.Moving()) {
                game->accumulator += std::min(elapsed, 0.075f);
                while (game->accumulator >= billiards::Match::Tick && match.Moving()) {
                    match.Step();
                    game->accumulator -= billiards::Match::Tick;
                }
                if (!match.Moving()) game->accumulator = 0.0f;
            }
            draw();
        }

        void UpdateScenes()
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || !player->GetParentCell()) return;
            if (player->IsDead()) {
                RemoveScenes();
                return;
            }
            const auto now = Clock::now();
            if (table && online.id && !online.token && !invitation &&
                (!game || (game->onlineMatch && !game->previousCamera)) &&
                player->GetPosition().GetDistance(table->origin) > FollowDistance) ParkSelected();
            const auto compatible = [&](const Table& candidate) {
                return candidate.world == player->GetWorldspace() && (candidate.world ||
                    candidate.cell == player->GetParentCell()->GetFormID());
            };
            const auto origin = [](const Scene& scene) -> std::optional<RE::NiPoint3> {
                const auto& geometry = scene.session.geometry;
                if (!geometry[0] || !geometry[1] || !geometry[2]) return {};
                return RE::NiPoint3{Position(*geometry[0]), Position(*geometry[1]), Position(*geometry[2])};
            };
            const auto distance = [&](const Scene& scene) {
                if (scene.table && !compatible(*scene.table)) return std::numeric_limits<float>::infinity();
                if (scene.table) return scene.table->origin.GetDistance(player->GetPosition());
                const auto point = origin(scene);
                return point ? point->GetDistance(player->GetPosition()) : std::numeric_limits<float>::infinity();
            };
            std::ranges::stable_sort(scenes, [&](const Scene& a, const Scene& b) {
                if (a.session.owner != b.session.owner) return a.session.owner;
                return distance(a) < distance(b);
            });
            std::size_t visible = table ? 1 : 0;
            std::size_t following = (game || online.phase == 2) ? 1 : 0;
            for (auto& scene : scenes) {
                const float range = distance(scene);
                const bool isVisible = visible < VisibleLimit && range <= VisibleDistance;
                const bool running = scene.session.phase == 2 || (scene.session.phase == 1 && scene.session.accepting);
                const bool follow = isVisible && following < FollowLimit && running &&
                    (scene.session.owner || range <= FollowDistance);
                if (isVisible) ++visible;
                if (follow) ++following;
                background = true;
                followBackground = follow;
                SwapScene(scene);
                if (online.owner && !isVisible) {
                    RemoveTable(false);
                } else if (!online.owner && (!online.id || now - online.seen > Lease + ReconnectGrace)) {
                    Clear(false);
                    if (table) RemoveTable(false);
                } else {
                    if (!isVisible && table) {
                        ResetGame(false);
                        online.started = false;
                        online.applied = 0;
                        Remove(table->ref);
                        table.reset();
                    }
                    if (isVisible && !table && now >= online.placeRetry) {
                        online.placeRetry = now + 1s;
                        const auto& g = online.geometry;
                        PlaceTable(player, {Position(*g[0]), Position(*g[1]), Position(*g[2])},
                            static_cast<float>((*g[2] >> 24) * Circle / 2048), true,
                            TableStyle::Decode(static_cast<unsigned>((*g[0] >> 24) & 1023u)));
                    }
                    if (!follow && game && !online.owner) {
                        if (game->renderRoot) game->renderRoot->SetAppCulled(true);
                        for (const auto& ball : game->balls) ShowModel(ball, false);
                        ShowModel(game->aim, false);
                    }
                    if (table && (online.owner || follow)) TickSelected();
                    if (table) {
                        RefreshTurnColors();
                        if (follow || online.owner) DrawBackgroundMatch(now, range <= FollowDistance);
                    }
                }
                SwapScene(scene);
                background = followBackground = false;
            }
            std::erase_if(scenes, [](const Scene& scene) { return !scene.session.id && !scene.table; });
        }
    }

    constexpr std::uint32_t CameraQ = 0x10;
    constexpr std::uint32_t CameraE = 0x12;

    struct ScopedCameraKeys
    {
        RE::BSWin32KeyboardDevice::RUNTIME_DATA* keys{};
        std::array<std::uint8_t, 4> saved{};
        std::array<RE::BSInputDevice::InputButton*, 2> mapped{};
        std::array<float, 2> savedHeld{};
        ScopedCameraKeys()
        {
            auto* input = RE::BSInputDeviceManager::GetSingleton();
            auto* keyboard = input ? input->GetKeyboard() : nullptr;
            if (!keyboard) return;
            keys = &keyboard->GetRuntimeData();
            saved = {keys->curState[CameraQ], keys->curState[CameraE],
                keys->prevState[CameraQ], keys->prevState[CameraE]};
            keys->curState[CameraQ] = keys->curState[CameraE] = 0;
            keys->prevState[CameraQ] = keys->prevState[CameraE] = 0;
            auto& buttons = keyboard->RE::BSInputDevice::GetRuntimeData().deviceButtons;
            const std::array codes{CameraQ, CameraE};
            for (std::size_t i = 0; i < codes.size(); ++i) {
                if (auto found = buttons.find(codes[i]); found != buttons.end() && found->second) {
                    mapped[i] = found->second;
                    savedHeld[i] = mapped[i]->heldDownSecs;
                    mapped[i]->heldDownSecs = 0.0f;
                }
            }
        }
        ~ScopedCameraKeys()
        {
            if (!keys) return;
            keys->curState[CameraQ] = saved[0];
            keys->curState[CameraE] = saved[1];
            keys->prevState[CameraQ] = saved[2];
            keys->prevState[CameraE] = saved[3];
            for (std::size_t i = 0; i < mapped.size(); ++i) {
                if (mapped[i]) mapped[i]->heldDownSecs = savedHeld[i];
            }
        }
    };

    struct TableCameraUpdate
    {
        static void Update(RE::FreeCameraState* state, RE::BSTSmartPointer<RE::TESCameraState>& next)
        {
            if (!game || !game->previousCamera || game->view == View::Walk) {
                original(state, next);
                return;
            }
            SetView();
            const auto translation = state->translation;
            const auto rotation = state->rotation;
            const bool trace = CameraTraceActive() && Clock::now() >= nextNativeTrace;
            if (trace) nextNativeTrace = Clock::now() + 50ms;
            savedState = state;
            readRotation(state, savedRotation);
            readTranslation(state, savedTranslation);
            {
                const ScopedCameraKeys mask;
                original(state, next);
            }
            savedState = nullptr;
            if (trace) {
                SKSE::log::debug("Camera trace native: view={} desired pos=({:.3f},{:.3f},{:.3f}) rot=({:.4f},{:.4f}) native pos=({:.3f},{:.3f},{:.3f}) rot=({:.4f},{:.4f}) vertical={} next={}",
                    static_cast<int>(game->view), translation.x, translation.y, translation.z, rotation.x, rotation.y,
                    state->translation.x, state->translation.y, state->translation.z, state->rotation.x, state->rotation.y,
                    state->verticalDirection, next ? static_cast<int>(next->id) : -1);
            }
            auto* camera = RE::PlayerCamera::GetSingleton();
            if (!camera || camera->currentState.get() != state) return;
            state->translation = translation;
            state->rotation = rotation;
            state->verticalDirection = 0;
            state->zUpDown = {};
            camera->rotationInput = {};
            camera->translationInput = {};
            camera->zoomInput = 0.0f;
            if (auto& root = camera->cameraRoot; root) {
                RE::NiQuaternion orientation;
                RE::NiPoint3 position;
                state->GetRotation(orientation);
                state->GetTranslation(position);
                root->local.translate = root->parent ? root->parent->world.Invert() * position : position;
                ApplyModelRotation(*root, orientation.ToRotation());
            }
        }

        static void Rotation(RE::FreeCameraState* state, RE::NiQuaternion& rotation)
        {
            if (state == savedState) rotation = savedRotation;
            else readRotation(state, rotation);
        }

        static void Translation(RE::FreeCameraState* state, RE::NiPoint3& position)
        {
            if (state == savedState) position = savedTranslation;
            else readTranslation(state, position);
        }

        static void Install()
        {
            REL::Relocation<std::uintptr_t> vtable{RE::VTABLE_FreeCameraState[0]};
            original = vtable.write_vfunc(3, Update);
            readRotation = vtable.write_vfunc(4, Rotation);
            readTranslation = vtable.write_vfunc(5, Translation);
        }

        static inline Clock::time_point nextNativeTrace{};
        static inline thread_local RE::FreeCameraState* savedState{};
        static inline thread_local RE::NiQuaternion savedRotation{};
        static inline thread_local RE::NiPoint3 savedTranslation{};
        static inline REL::Relocation<decltype(Update)> original;
        static inline REL::Relocation<decltype(Rotation)> readRotation;
        static inline REL::Relocation<decltype(Translation)> readTranslation;
    };

    struct TableLensRoll
    {
        static void Update(RE::NiCamera* lens, RE::NiUpdateData* data)
        {
            const auto* camera = RE::PlayerCamera::GetSingleton();
            if (game && game->previousCamera && game->view != View::Walk && game->viewPosition &&
                camera && camera->IsInFreeCameraMode() && lens == SceneCamera()) {
                if (lastLens.get() != lens) {
                    Restore();
                    lastLens.reset(lens);
                    originalLocal = lens->local.rotate;
                }
                const float pitch = game->viewRotation.x;
                const float yaw = game->viewRotation.y;
                const float sinYaw = std::sin(yaw);
                const float cosYaw = std::cos(yaw);
                const float sinPitch = std::sin(pitch);
                const float cosPitch = std::cos(pitch);
                const RE::NiPoint3 forward{sinYaw * cosPitch, cosYaw * cosPitch, -sinPitch};
                const RE::NiPoint3 up{sinYaw * sinPitch, cosYaw * sinPitch, cosPitch};
                const RE::NiPoint3 right{cosYaw, -sinYaw, 0.0f};
                // The lens uses forward, up and right as its world-space columns.
                const float roll = game->view == View::Aerial ? game->OverheadRoll(Clock::now()) : 0.0f;
                const float c = std::cos(roll);
                const float s = std::sin(roll);
                const auto world = RE::NiMatrix3{forward, up * c + right * s, right * c - up * s}.Transpose();
                lens->local.rotate = lens->parent ? lens->parent->world.rotate.Transpose() * world : world;
            } else if (lastLens.get() == lens) {
                Restore();
            }
            const auto* player = RE::PlayerCharacter::GetSingleton();
            const bool walkFirstPerson = player && game && game->previousCamera &&
                game->view == View::Walk && camera && camera->IsInFirstPerson() &&
                !REL::Module::IsVR() && lens == SceneCamera();
            const auto local = lens->local.rotate;
            const auto localPosition = lens->local.translate;
            RE::NiPoint3 rawForward{}, rawEyeOffset{};
            float inputRoll = 0.0f;
            float pitch = 0.0f, yaw = 0.0f;
            bool transition = false;
            if (walkFirstPerson) {
                const auto parentWorld = lens->parent ? lens->parent->world : RE::NiTransform{};
                const auto world = parentWorld.rotate * local;
                const auto& basis = world.entry;
                inputRoll = std::atan2(basis[2][2], basis[2][1]);
                rawForward = {basis[0][0], basis[1][0], basis[2][0]};
                rawEyeOffset = parentWorld * localPosition - player->GetPosition();

                // Actor look angles include mouse movement without the camera animation.
                pitch = player->GetAngleX();
                yaw = player->GetAngleZ();
                const float sinYaw = std::sin(yaw), cosYaw = std::cos(yaw);
                const float sinPitch = std::sin(pitch), cosPitch = std::cos(pitch);
                const RE::NiPoint3 right{cosYaw, -sinYaw, 0.0f};
                const RE::NiPoint3 levelForward{sinYaw, cosYaw, 0.0f};
                const RE::NiPoint3 forward{sinYaw * cosPitch, cosYaw * cosPitch, -sinPitch};
                const auto leveled = RE::NiMatrix3{forward, right.Cross(forward), right}.Transpose();
                lens->local.rotate = parentWorld.rotate.Transpose() * leveled;

                // Keep the eye offset fixed in the actor's frame between stance changes.
                const RE::NiPoint3 eyeSample{rawEyeOffset.Dot(right),
                    rawEyeOffset.Dot(levelForward), rawEyeOffset.z};
                const auto now = Clock::now();
                const bool sneaking = player->IsSneaking();
                if (walkLens != lens || now - walkUpdated > 250ms) {
                    walkEyeOffset = eyeSample;
                    walkStanceUntil = {};
                } else if (sneaking != walkSneaking) {
                    walkStanceUntil = now + 500ms;
                }
                transition = now < walkStanceUntil;
                if (transition) {
                    const float dt = std::chrono::duration<float>(now - walkUpdated).count();
                    walkEyeOffset += (eyeSample - walkEyeOffset) * (1.0f - std::exp(-18.0f * dt));
                }
                walkLens = lens;
                walkSneaking = sneaking;
                walkUpdated = now;
                const auto eye = player->GetPosition() + right * walkEyeOffset.x +
                    levelForward * walkEyeOffset.y + RE::NiPoint3{0.0f, 0.0f, walkEyeOffset.z};
                lens->local.translate = parentWorld.Invert() * eye;
            } else if (walkLens == lens) {
                walkLens = nullptr;
            }
            original(lens, data);
            // Let the native third-person camera finish a scene update before switching to free camera.
            if (game && game->walkExitFrame && camera && camera->IsInThirdPerson() && lens == SceneCamera())
                ++thirdPersonFrames;
            if (walkFirstPerson) {
                lens->local.rotate = local;
                lens->local.translate = localPosition;
            }
            if (debugLogs && walkFirstPerson) {
                const auto now = Clock::now();
                if (now >= nextFirstPersonTrace) {
                    nextFirstPersonTrace = now + 40ms;
                    const auto& basis = lens->world.rotate.entry;
                    const auto& pos = lens->world.translate;
                    const float rollDegrees = std::atan2(basis[2][2], basis[2][1]) *
                        (180.0f / std::numbers::pi_v<float>);
                    const auto eyeOffset = pos - player->GetPosition();
                    constexpr float degrees = 180.0f / std::numbers::pi_v<float>;
                    const RE::NiPoint3 outputForward{basis[0][0], basis[1][0], basis[2][0]};
                    const float aimCorrection = std::atan2(rawForward.Cross(outputForward).Length(),
                        rawForward.Dot(outputForward)) * degrees;
                    SKSE::log::debug("WalkView first person: actor pitch={:.4f} yaw={:.4f} roll input={:.4f} output={:.4f} aim correction={:.4f} eye raw=({:.3f},{:.3f},{:.3f}) anchored=({:.3f},{:.3f},{:.3f}) sneaking={} transition={}",
                        pitch * degrees, yaw * degrees, inputRoll * degrees, rollDegrees, aimCorrection,
                        rawEyeOffset.x, rawEyeOffset.y, rawEyeOffset.z, eyeOffset.x, eyeOffset.y, eyeOffset.z,
                        walkSneaking, transition);
                }
            }
        }

        static void Restore()
        {
            walkLens = nullptr;
            if (!lastLens) return;
            lastLens->local.rotate = originalLocal;
            lastLens.reset();
        }

        static void Install()
        {
            REL::Relocation<std::uintptr_t> vtable{RE::VTABLE_NiCamera[0]};
            original = vtable.write_vfunc(0x30, Update);
        }

        static inline REL::Relocation<decltype(Update)> original;
        static inline Clock::time_point nextFirstPersonTrace{};
        static inline Clock::time_point walkUpdated{};
        static inline RE::NiCamera* walkLens{};
        static inline Clock::time_point walkStanceUntil{};
        static inline RE::NiPoint3 walkEyeOffset{};
        static inline bool walkSneaking{};
        static inline RE::NiPointer<RE::NiCamera> lastLens;
        static inline RE::NiMatrix3 originalLocal;
    };

    void RestoreTableLens()
    {
        TableLensRoll::Restore();
    }

    template <class CameraState>
    struct TableCameraButton
    {
        static void Process(RE::PlayerInputHandler* handler, RE::ButtonEvent* event, RE::PlayerControlsData* data)
        {
            if (game && game->previousCamera) {
                if constexpr (std::is_same_v<CameraState, RE::FreeCameraState>) return;
                if (event && event->GetDevice() == RE::INPUT_DEVICE::kKeyboard &&
                    (event->GetIDCode() == 0x10 || event->GetIDCode() == 0x12)) return;
            }
            original(handler, event, data);
        }

        static void Install()
        {
            REL::Relocation<std::uintptr_t> vtable{CameraState::VTABLE[1]};
            const auto slot = REL::Module::IsAtLeast(SKSE::RUNTIME_SSE_1_7_99) ? 6 : 4;
            original = vtable.write_vfunc(slot, Process);
        }

        static inline REL::Relocation<decltype(Process)> original;
    };

    template <class Handler>
    struct TableInputBlock
    {
        static bool CanProcess(RE::PlayerInputHandler* handler, RE::InputEvent* event)
        {
            const auto* key = event ? event->AsButtonEvent() : nullptr;
            if (game && game->previousCamera && key && key->GetDevice() == RE::INPUT_DEVICE::kKeyboard &&
                key->GetIDCode() == 0x10) return false;
            if constexpr (std::is_same_v<Handler, RE::FirstPersonState> ||
                          std::is_same_v<Handler, RE::ThirdPersonState>) {
                const auto* button = event ? event->AsButtonEvent() : nullptr;
                return !(placement && button && button->GetDevice() == RE::INPUT_DEVICE::kMouse &&
                    (button->GetIDCode() == 8 || button->GetIDCode() == 9)) && original(handler, event);
            }
            if (game && game->previousCamera) {
                if constexpr (std::is_same_v<Handler, RE::LookHandler>) {
                    if (game->view == View::Walk) return original(handler, event);
                }
                return false;
            }
            if constexpr (std::is_same_v<Handler, RE::ActivateHandler> ||
                          std::is_same_v<Handler, RE::AttackBlockHandler>) {
                if (placement) {
                    return false;
                }
            }
            return original(handler, event);
        }

        template <class ID>
        static void Install(ID id)
        {
            REL::Relocation<std::uintptr_t> vtable{id};
            original = vtable.write_vfunc(1, CanProcess);
        }

        static inline REL::Relocation<decltype(CanProcess)> original;
    };

    class OpponentHits final : public RE::BSTEventSink<RE::TESHitEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* event,
            RE::BSTEventSource<RE::TESHitEvent>*) override
        {
            if (event && game && game->opponent) {
                const auto npc = game->opponent.get();
                if (npc && (event->target.get() == npc.get() || event->cause.get() == npc.get())) {
                    const auto opponent = game->opponent;
                    SKSE::GetTaskInterface()->AddTask([opponent] {
                        if (game && game->opponent == opponent) {
                if (NetworkPool::online.phase == 2 && NetworkPool::online.mode == 2)
                    NetworkPool::AttachGame();
                            InterruptOpponentMatch();
                        }
                    });
                }
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    };

    class Input final : public RE::BSTEventSink<RE::InputEvent*>
    {
        static constexpr unsigned PadLeftTrigger = 0x0009, PadRightTrigger = 0x000A;
        static constexpr unsigned PadLeftShoulder = 0x0100, PadRightShoulder = 0x0200;
        static constexpr unsigned PadDpadLeft = 0x0004, PadDpadRight = 0x0008, PadB = 0x2000;

    public:
        RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* events, RE::BSTEventSource<RE::InputEvent*>*) override
        {
            auto* ui = RE::UI::GetSingleton();
            if (!events || !ui) {
                return RE::BSEventNotifyControl::kContinue;
            }
            const bool canInteract = !ui->GameIsPaused() && !ui->IsMenuOpen(RE::Console::MENU_NAME);
            for (auto* event = *events; event; event = event->next) {
                auto* button = event->AsButtonEvent();
                if (button && waitingClick && button->GetDevice() == RE::INPUT_DEVICE::kMouse &&
                    button->GetIDCode() == 0) {
                    if (!button->IsPressed()) waitingClick = false;
                    ConsumeCameraKey(*button);
                    continue;
                }
                if (canInteract && HandleWaitingInput(*event)) {
                    if (button) {
                        waitingClick = button->GetDevice() == RE::INPUT_DEVICE::kMouse &&
                            button->GetIDCode() == 0 && button->IsDown();
                        ConsumeCameraKey(*button);
                    }
                    continue;
                }
                const bool cameraKey = button && button->GetDevice() == RE::INPUT_DEVICE::kKeyboard &&
                    (button->GetIDCode() == CameraQ || button->GetIDCode() == CameraE);
                const bool traceKey = debugLogs && cameraKey && (CameraTraceActive() || (game && game->previousCamera)) &&
                    (button->IsDown() || !button->IsPressed());
                if (traceKey) {
                    cameraTraceUntil = Clock::now() + 650ms;
                    SKSE::log::debug("Camera trace input: key={} phase={} event='{}' interactive={} view={}",
                        button->GetIDCode() == CameraQ ? "Q" : "E", button->IsDown() ? "down" : "up",
                        button->QUserEvent().c_str(), canInteract,
                        game && game->previousCamera ? static_cast<int>(game->view) : -1);
                }
                if (button && HandleActivate(*button, canInteract)) {
                    if (traceKey) SKSE::log::debug("Camera trace input: Activate handled, consumed={}", consumeActivate);
                    continue;
                }
                if (button && canInteract && game && game->previousCamera &&
                    button->GetDevice() == RE::INPUT_DEVICE::kKeyboard &&
                    (button->GetIDCode() == CameraQ || button->GetIDCode() == CameraE)) {
                    if (button->GetIDCode() == CameraQ && button->IsDown() && game->view == View::Aerial) {
                        FlipOverhead();
                    }
                    ConsumeCameraKey(*button);
                    if (traceKey) SKSE::log::debug("Camera trace input: camera key consumed");
                    continue;
                }
                if (!canInteract) {
                    continue;
                }
                if (event->GetDevice() == RE::INPUT_DEVICE::kGamepad) {
                    if (button && GamepadButton(*button)) continue;
                    if (event->eventType == RE::INPUT_EVENT_TYPE::kThumbstick) {
                        GamepadStick(*static_cast<RE::ThumbstickEvent*>(event));
                    }
                }
                if (game && game->previousCamera && event->eventType == RE::INPUT_EVENT_TYPE::kMouseMove) {
                    const auto* move = static_cast<RE::MouseMoveEvent*>(event);
                    const float delta = move->mouseInputX * 0.0025f;
                    const bool aiming = !game->swing && !game->match.Moving() &&
                        game->IsHumanTurn() && game->match.Winner() < 0;
                    if (game->view == View::Walk || (game->view != View::Cue && aiming)) {
                        game->screenCursor.x = std::clamp(game->screenCursor.x + move->mouseInputX * 0.0012f, 0.0f, 1.0f);
                        game->screenCursor.y = std::clamp(game->screenCursor.y - move->mouseInputY * 0.0018f, 0.0f, 1.0f);
                    } else if (game->view == View::Cue && aiming) {
                        game->targetAngle = std::remainder(game->targetAngle - delta, 2 * std::numbers::pi_v<float>);
                        game->cueOrbit = 0.0f;
                    } else if (game->view == View::Cue) {
                        game->cueOrbit = std::remainder(game->cueOrbit - delta, 2 * std::numbers::pi_v<float>);
                    }
                }
                if (button) {
                    Button(*button);
                }
            }
            return RE::BSEventNotifyControl::kContinue;
        }

    private:
        static void ConsumeCameraKey(RE::ButtonEvent& event)
        {
            event.SetIDCode(std::numeric_limits<std::uint32_t>::max());
            event.SetUserEvent(RE::BSFixedString{});
            event.GetRuntimeData().value = 0.0f;
        }

        bool HandleActivate(RE::ButtonEvent& button, bool canInteract)
        {
            const auto device = button.GetDevice();
            const auto key = button.GetIDCode();
            if (activatePress && activatePress->first == device && activatePress->second == key) {
                if (!button.IsPressed()) activatePress.reset();
                if (consumeActivate) ConsumeCameraKey(button);
                return true;
            }
            const auto* map = RE::ControlMap::GetSingleton();
            if (canInteract && (table || placement || !NetworkPool::scenes.empty()) && button.IsDown() && map && key == map->GetMappedKey("Activate", device) &&
                (device != RE::INPUT_DEVICE::kMouse || !game || !game->previousCamera)) {
                if (placement) {
                    consumeActivate = true;
                    activatePress = std::pair{device, key};
                    ConsumeCameraKey(button);
                    SKSE::GetTaskInterface()->AddTask(ConfirmPlacement);
                    return true;
                }
                auto* player = RE::PlayerCharacter::GetSingleton();
                if (!player || player->IsDead()) return false;
                const bool focused = game && game->previousCamera;
                const NetworkPool::Scene* other{};
                RE::ObjectRefHandle selected;
                if (!focused && NetworkPool::SelectAimedScene(*player, false, &other)) {
                    selected = other->table->ref->GetHandle();
                } else if (table && (focused || CanActivateTable(*player, *table, TableCrosshairTarget()))) {
                    selected = table->ref->GetHandle();
                }
                if (!selected) return false;
                const bool sneaking = player->IsSneaking();
                consumeActivate = true;
                activatePress = std::pair{device, key};
                ConsumeCameraKey(button);
                SKSE::GetTaskInterface()->AddTask([selected, sneaking, focused] { Activate(selected, sneaking, focused); });
                return true;
            }
            return false;
        }

        std::optional<std::pair<RE::INPUT_DEVICE, std::uint32_t>> activatePress;
        bool consumeActivate{}, waitingClick{};

        void ShotButton(const RE::ButtonEvent& button)
        {
            const auto input = std::pair{button.GetDevice(), button.GetIDCode()};
            if (button.IsDown() && !game->swing && !game->charge) {
                DrawAim();
                if (game->aiming && (!game->onlineMatch || (!NetworkPool::online.quitRequested && !NetworkPool::online.intent &&
                    !NetworkPool::online.shots.contains(NetworkPool::online.applied)))) {
                    shotInput = input;
                    game->charge = Clock::now();
                }
            } else if (!button.IsPressed() && game->charge && shotInput == input) {
                DrawAim();
                const auto now = Clock::now();
                game->shotCharge = ChargeAt(now);
                game->charge.reset();
                shotInput.reset();
                if (game->aiming && game->onlineMatch) {
                    const float power = (1.0f + 22.0f * game->shotCharge) / 23.0f;
                    const float slope = std::max(0.0f, game->cueSlope - 0.13f);
                    if (NetworkPool::Shoot(game->angle, power / std::sqrt(1.0f + slope * slope))) {
                        game->onlineReleased = now;
                        game->aiming = false;
                        DrawAim();
                        SKSE::log::warn("SkyBridge released table={} shot={} charge={:.3f} angle={:.4f}",
                            NetworkPool::online.id, NetworkPool::online.applied, game->shotCharge, game->angle);
                    }
                } else if (game->aiming) {
                    game->swing = now;
                }
            }
        }

        bool GamepadButton(RE::ButtonEvent& button)
        {
            const auto key = button.GetIDCode();
            if (placement) {
                if (key == PadLeftShoulder || key == PadRightShoulder) {
                    if (button.IsDown()) RotatePlacement(key == PadRightShoulder);
                } else if (key == PadB) {
                    if (button.IsDown()) CancelPlacementFromInput();
                } else {
                    return false;
                }
            } else if (game && game->previousCamera) {
                switch (key) {
                case PadLeftTrigger:
                case PadRightTrigger:
                    ShotButton(button);
                    break;
                case PadLeftShoulder:
                case PadRightShoulder:
                    break;
                case PadDpadRight:
                    if (button.IsDown()) NextView();
                    break;
                case PadDpadLeft:
                    if (button.IsDown() && game->view == View::Aerial) FlipOverhead();
                    break;
                default:
                    return false;
                }
            } else {
                return false;
            }
            ConsumeCameraKey(button);
            return true;
        }

        void GamepadStick(RE::ThumbstickEvent& stick)
        {
            if (!game || !game->previousCamera) return;
            if (game->view == View::Walk) {
                if (stick.IsRight() && std::hypot(stick.xValue, stick.yValue) > 0.15f) {
                    game->screenCursor = {0.5f, 0.5f};
                }
                return;
            }
            const auto now = Clock::now();
            auto& previous = stickUpdates[stick.IsLeft() ? 0 : 1];
            const float dt = std::min(std::chrono::duration<float>(now - previous).count(), 0.035f);
            previous = now;
            const auto axis = [](float value) {
                return std::copysign(std::max(0.0f, std::abs(value) - 0.15f) / 0.85f, value);
            };
            const float x = axis(stick.xValue) * dt;
            const float y = axis(stick.yValue) * dt;
            if (stick.IsLeft()) {
                if (game->view == View::Cue) {
                    if (!game->swing && !game->match.Moving() && game->IsHumanTurn()) {
                        game->targetAngle = std::remainder(game->targetAngle - x * 2.4f, 2 * std::numbers::pi_v<float>);
                        game->cueOrbit = 0.0f;
                    }
                } else {
                    game->screenCursor.x = std::clamp(game->screenCursor.x + x * 0.9f, 0.0f, 1.0f);
                    game->screenCursor.y = std::clamp(game->screenCursor.y + y * 0.9f, 0.0f, 1.0f);
                }
            } else if (game->view == View::Orbit) {
                game->targetOrbit += x * 2.4f;
            } else if (game->view == View::Aerial) {
                game->targetZoom = std::clamp(game->targetZoom + y, 0.0f, 1.0f);
            } else if (game->view == View::Cue && (game->swing || game->match.Moving() || !game->IsHumanTurn())) {
                game->cueOrbit = std::remainder(game->cueOrbit - x * 2.4f, 2 * std::numbers::pi_v<float>);
            }
            stick.xValue = stick.yValue = 0.0f;
        }

        static void FlipOverhead()
        {
            const auto now = Clock::now();
            game->overheadRollFrom = game->OverheadRoll(now);
            game->overheadRollStarted = now;
            game->overheadFlipped = !game->overheadFlipped;
        }

        static void RotatePlacement(bool clockwise)
        {
            constexpr float step = std::numbers::pi_v<float> / 12.0f;
            placement->valid = false;
            placement->heading = std::remainder(placement->heading + (clockwise ? step : -step),
                2.0f * std::numbers::pi_v<float>);
        }

        static void CancelPlacementFromInput()
        {
            SKSE::GetTaskInterface()->AddTask([] {
                if (placement) {
                    CancelPlacement();
                    active = false;
                }
            });
        }

        std::optional<std::pair<RE::INPUT_DEVICE, unsigned>> shotInput;
        std::array<Clock::time_point, 2> stickUpdates{};

        void Button(const RE::ButtonEvent& button)
        {
            const auto device = button.GetDevice();
            const auto key = button.GetIDCode();
            if (placement) {
                if (device == RE::INPUT_DEVICE::kMouse && (key == 8 || key == 9) && button.IsPressed()) {
                    RotatePlacement(key == 8);
                } else if (((device == RE::INPUT_DEVICE::kMouse && key == 1) ||
                    (device == RE::INPUT_DEVICE::kKeyboard && key == 1)) && button.IsDown()) {
                    CancelPlacementFromInput();
                }
                return;
            }
            if (!game || !game->previousCamera) {
                return;
            }
            if (device == RE::INPUT_DEVICE::kKeyboard && button.IsDown() && key == 0x21) {
                NextView();
            } else if (device == RE::INPUT_DEVICE::kMouse) {
                if ((key == 8 || key == 9) && button.IsPressed()) {
                    const float step = key == 8 ? 1.0f : -1.0f;
                    if (game->view == View::Aerial) {
                        game->targetZoom = std::clamp(game->targetZoom + 0.15f * step, 0.0f, 1.0f);
                    } else if (game->view == View::Orbit) {
                        game->targetOrbit += 0.18f * step;
                    }

                } else if (key == 0) {
                    ShotButton(button);
                }
            }
        }
    };

    constexpr std::uint32_t OpponentRecord = 0x4F50504E;  // OPPN

    constexpr std::uint32_t TableRecord = 0x5441424C; // TABL
    constexpr std::uint32_t TemporaryRefRecord = 0x54524546; // TREF

    void SaveOpponent(SKSE::SerializationInterface* serialization)
    {
        const auto remember = [&](const Ref& ref) {
            if (ref) serialization->WriteRecord(TemporaryRefRecord, 1, ref->GetFormID());
        };
        if (table) {
            remember(table->ref);
            if (table->visual != table->ref) remember(table->visual);
        }
        if (placement) for (const auto& ref : placement->preview) remember(ref);
        if (game) {
            for (const auto& ref : game->balls) remember(ref);
            remember(game->aim);
        }
        for (const auto& scene : NetworkPool::scenes) {
            if (scene.table) {
                remember(scene.table->ref);
                if (scene.table->ref != scene.table->visual) remember(scene.table->visual);
            }
            if (scene.game) {
                for (const auto& ref : scene.game->balls) remember(ref);
                remember(scene.game->aim);
            }
        }
        for (const auto& ball : departingBalls) remember(ball.ref);
        if (game && (game->pausedOpponentAI || game->blockedOpponent)) {
            if (const auto npc = game->opponent.get()) {
                const auto flags = static_cast<std::uint8_t>((game->pausedOpponentAI ? 1 : 0) |
                    (game->blockedOpponent ? 2 : 0));
                if (serialization->OpenRecord(OpponentRecord, 2)) {
                    serialization->WriteRecordData(npc->GetFormID());
                    serialization->WriteRecordData(flags);
                }
            }
        }
        if (invitation && (invitation->holdAI || invitation->holdMovement)) {
            if (const auto npc = invitation->npc.get(); npc && serialization->OpenRecord(OpponentRecord, 2)) {
                const auto flags = static_cast<std::uint8_t>((invitation->holdAI ? 1 : 0) |
                    (invitation->holdMovement ? 2 : 0));
                serialization->WriteRecordData(npc->GetFormID());
                serialization->WriteRecordData(flags);
            }
        }
    }

    void LoadOpponent(SKSE::SerializationInterface* serialization)
    {
        savedOpponent = 0;
        savedOpponentFlags = 0;
        legacyTableCell = 0;
        savedReferences.clear();
        std::uint32_t type{}, version{}, length{};
        while (serialization->GetNextRecordInfo(type, version, length)) {
            RE::FormID id{};
            if (type == TableRecord && version == 1) {
                RE::FormID storedCell{};
                if (serialization->ReadRecordData(storedCell) == sizeof(storedCell)) {
                    serialization->ResolveFormID(storedCell, legacyTableCell);
                }
                continue;
            }
            if (type == TemporaryRefRecord && version == 1 && length == sizeof(id)) {
                if (serialization->ReadRecordData(id) == sizeof(id) && serialization->ResolveFormID(id, id)) {
                    savedReferences.push_back(id);
                }
                continue;
            }
            if (type != OpponentRecord) continue;
            if (version == 1 && length == sizeof(id) && serialization->ReadRecordData(id) == sizeof(id)) {
                savedOpponentFlags = 1;
            } else if (!(version == 2 && length == sizeof(id) + sizeof(savedOpponentFlags) &&
                serialization->ReadRecordData(id) == sizeof(id) &&
                serialization->ReadRecordData(savedOpponentFlags) == sizeof(savedOpponentFlags))) {
                continue;
            }
            serialization->ResolveFormID(id, savedOpponent);
        }
    }

    namespace Menu
    {
        struct ImVec2 { float x, y; };

        using Render = void (__stdcall*)();
        bool (*button)(const char*, ImVec2){};
        bool (*checkbox)(const char*, bool*){};
        bool (*radio)(const char*, bool){};
        void (*beginGroup)(){}, (*endGroup)(){};
        void (*cursorScreen)(ImVec2*){};
        void* (*windowDrawList)(){};
        void (*fillQuad)(void*, ImVec2, ImVec2, ImVec2, ImVec2, std::uint32_t){};

        struct Window
        {
            std::atomic<bool> IsOpen{false};
            std::atomic<bool> BlockUserInput{true};
        };
        Window* wagerWindow{};
        Window* waitingWindow{};
        std::atomic<unsigned> waitingGeneration{};
        struct Viewport { unsigned id; int flags; ImVec2 position, size; };
        Viewport* (*mainViewport)(){};
        void* (*foreground)(){};
        void (*fillRect)(void*, ImVec2, ImVec2, std::uint32_t, float, int){};
        void (*fillCircle)(void*, ImVec2, float, std::uint32_t, int){};
        void (*drawLine)(void*, ImVec2, ImVec2, std::uint32_t, float){};
        void* (*getFont)(){};
        float (*getFontSize)(){};
        void (*drawText)(void*, const void*, float, ImVec2, std::uint32_t, const char*, const char*, float, const void*){};
        constexpr float WaitingHalfWidth = 176.0f;
        constexpr float WaitingHalfHeight = 66.0f;
        constexpr float WagerHalfHeight = 120.0f;
        std::atomic<bool> trainingPanel{}, onlineWagerPanel{}, onlineWagerReserving{}, wagerSubmitted{}, wagerConfirmed{};
        std::atomic<int> opponentOffer{-1};
        constexpr float WagerHalfWidth = 242.0f;
        std::atomic<int> onlineWagerLocal{-1}, onlineWagerOther{-1}, onlineWagerLimit{}, onlineWagerAmount{};
        void (*measureText)(ImVec2*, const char*, const char*, bool, float){};
        std::atomic<int> waitingX{}, waitingY{};

        struct WaitingButton
        {
            const char* label;
            int left, top, right, bottom;
            std::uint8_t action;
            bool Contains(int x, int y) const { return x >= left && x < right && y >= top && y < bottom; }
        };

        constexpr std::array waitingButtons{
            WaitingButton{"Training", -162, 12, -66, 50, 7},
            WaitingButton{"Call Someone", -60, 12, 78, 50, 0},
            WaitingButton{"Local", 84, 12, 162, 50, 1},
            WaitingButton{"X", 141, -55, 166, -29, 2}
        };

        constexpr std::array trainingButtons{
            WaitingButton{"Easy", -162, 12, -87, 50, 8},
            WaitingButton{"Medium", -81, 12, -6, 50, 9},
            WaitingButton{"Hard", 0, 12, 75, 50, 10},
            WaitingButton{"Extreme", 81, 12, 162, 50, 11},
            WaitingButton{"X", 141, -55, 166, -29, 2}
        };

        constexpr std::array wagerIncrements{-1000, -100, -10, 10, 100, 1000};
        constexpr std::array onlineWagerButtons{
            WaitingButton{"-1000", -228, -37, -169, 0, 12},
            WaitingButton{"-100", -165, -37, -111, 0, 13},
            WaitingButton{"-10", -107, -37, -59, 0, 14},
            WaitingButton{"+10", 59, -37, 107, 0, 15},
            WaitingButton{"+100", 111, -37, 165, 0, 16},
            WaitingButton{"+1000", 169, -37, 228, 0, 17},
            WaitingButton{"OK", -79, 65, 79, 104, 5},
            WaitingButton{"X", 207, -109, 232, -83, 2}
        };

        constexpr std::uint32_t Color(unsigned r, unsigned g, unsigned b, unsigned a = 255)
        {
            return r | (g << 8) | (b << 16) | (a << 24);
        }
        bool (*begin)(const char*, bool*, int){};
        void (*end)(){};
        void (*text)(const char*, const char*){};
        bool (*inputInt)(const char*, int*, int, int, int){};
        void (*contentAvailable)(ImVec2*){};
        float (*cursorX)(){};
        void (*setCursorX)(float){};
        void (*setItemWidth)(float){};
        void (*sameLine)(float, float){};
        void (*separator)(){};
        void (*dummy)(ImVec2){};
        struct WagerView
        {
            std::string description;
            std::vector<Stake> items;
            int amount{};
        };
        std::mutex wagerMutex;
        WagerView wagerView;

        Window* interactionWindow{};
        std::mutex interactionMutex;
        std::string interactionText;

        void UpdateInteractionHint()
        {
            if (!interactionWindow) return;
            std::string hint;
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* ui = RE::UI::GetSingleton();
            if (player && !player->IsDead() && ui && !ui->GameIsPaused() && !placement &&
                !IsWaitingWindowOpen() && (!game || !game->previousCamera)) {
                const NetworkPool::Scene* other{};
                const bool secondary = NetworkPool::SelectAimedScene(*player, false, &other);
                const bool primary = table && CanActivateTable(*player, *table, TableCrosshairTarget());
                if (secondary || primary) {
                    const auto& session = secondary ? other->session : NetworkPool::online;
                    const auto& match = secondary ? other->game : game;
                    if (player->IsSneaking()) {
                        if (MatchInProgress(session, match)) hint = "Reset Game";
                    } else if (session.phase == 1 && session.accepting) {
                        const auto member = session.members.find(session.seats[0]);
                        const auto* waiting = session.token && session.token == session.seats[0] ? player :
                            member != session.members.end() ? RE::TESForm::LookupByID<RE::Actor>(member->second.actor) : nullptr;
                        const auto* name = waiting ? waiting->GetName() : nullptr;
                        hint = name && *name ? std::format("{} is waiting", name) : "A player is waiting";
                    } else if (session.phase == 2 || (!secondary && game && !game->waiting && game->match.Winner() < 0)) {
                        hint = session.phase == 2 && (secondary || NetworkPool::Side() < 0) ? "Watch" : "Play";
                    } else if (session.phase == 0 && (secondary || !invitation || VacancyVisible())) {
                        hint = "Play";
                    }
                }
            }
            std::scoped_lock lock(interactionMutex);
            interactionText = std::move(hint);
            interactionWindow->IsOpen = !interactionText.empty();
        }

        void __stdcall DrawInteractionHint()
        {
            std::scoped_lock lock(interactionMutex);
            if (interactionText.empty()) return;
            const auto* viewport = mainViewport();
            auto* draw = foreground();
            if (!viewport || !draw) return;
            ImVec2 size{};
            const auto* label = interactionText.c_str();
            measureText(&size, label, nullptr, false, -1.0f);
            const ImVec2 pos{viewport->position.x + (viewport->size.x - size.x) * 0.5f,
                viewport->position.y + viewport->size.y * 0.88f};
            fillRect(draw, {pos.x - 12, pos.y - 7}, {pos.x + size.x + 12, pos.y + size.y + 7},
                Color(15, 18, 25, 220), 4, 0);
            drawText(draw, getFont(), getFontSize(), pos, Color(255, 255, 255), label, nullptr, 0, nullptr);
        }

        void __stdcall DrawWaiting()
        {
            if (!waitingWindow->IsOpen) return;
            const auto* viewport = mainViewport();
            auto* draw = foreground();
            if (!viewport || !draw || viewport->size.x <= 0 || viewport->size.y <= 0) return;

            // Input and hit testing stay in panel coordinates. Rendering uses one scale for
            // both axes, so viewport shape cannot stretch buttons, labels, or the cursor.
            const bool betting = onlineWagerPanel.load();
            const float halfHeight = betting ? WagerHalfHeight : WaitingHalfHeight;
            const float halfWidth = betting ? WagerHalfWidth : WaitingHalfWidth;
            const float scale = std::min({2.0f * std::clamp(viewport->size.y / 1080.0f, 0.85f, 2.0f),
                viewport->size.x / (2.0f * halfWidth + 24.0f),
                viewport->size.y / (2.0f * halfHeight + 24.0f)});
            const auto* font = getFont();
            const float fontSize = getFontSize();
            if (!font || fontSize <= 0) return;
            const float labelSize = 20.0f * scale;
            const float labelScale = labelSize / fontSize;

            const ImVec2 center{viewport->position.x + viewport->size.x * 0.5f,
                viewport->position.y + viewport->size.y * 0.5f};
            const auto at = [&](float x, float y) { return ImVec2{center.x + x * scale, center.y + y * scale}; };
            const auto label = [&](const char* value, float x, float y, std::uint32_t color) {
                ImVec2 size{};
                measureText(&size, value, nullptr, false, -1.0f);
                drawText(draw, font, labelSize, {center.x + x * scale - size.x * labelScale * 0.5f,
                    center.y + y * scale - size.y * labelScale * 0.5f}, color, value, nullptr, 0, nullptr);
            };

            const auto x = waitingX.load();
            const auto y = waitingY.load();
            fillRect(draw, at(-halfWidth, -halfHeight), at(halfWidth, halfHeight),
                Color(0, 0, 0, 179), 5.0f * scale, 0);
            const auto drawButtons = [&](const auto& buttons) {
                for (const auto& item : buttons) {
                    const bool hovered = item.Contains(x, y);
                    const unsigned shade = hovered ? 62 : 44;
                    if (item.action != 2 || hovered) {
                        fillRect(draw, at(item.left, item.top), at(item.right, item.bottom),
                            Color(shade, shade, shade), 4.0f * scale, 0);
                    }
                    const float midX = (item.left + item.right) * 0.5f;
                    const float midY = (item.top + item.bottom) * 0.5f;
                    const auto ink = Color(247, 243, 233);
                    if (item.action == 2) {
                        constexpr float arm = 5.0f;
                        drawLine(draw, at(midX - arm, midY - arm), at(midX + arm, midY + arm), ink, 1.7f * scale);
                        drawLine(draw, at(midX + arm, midY - arm), at(midX - arm, midY + arm), ink, 1.7f * scale);
                    } else {
                        label(item.label, midX, midY, ink);
                    }
                }
            };
            if (betting) {
                label("Gold wager", 0, -96, Color(248, 241, 225));
                const auto other = onlineWagerOther.load();
                const auto balances = other >= 0 ?
                    std::format("You: {}   Opponent: {}", onlineWagerLocal.load(), other) :
                    std::format("You: {}   Opponent: ...", onlineWagerLocal.load());
                label(balances.c_str(), 0, -57, Color(214, 211, 202));
                const auto amount = onlineWagerAmount.load();
                const auto offer = opponentOffer.load();
                label(std::to_string(amount).c_str(), 0, -18, Color(248, 241, 225));
                const auto summary = offer < 0 ? std::format("Your wager: {} gold", amount) :
                    std::format("You: {}   Opponent: {}   Pot: {}", amount, offer, amount + offer);
                label(summary.c_str(), 0, 25, Color(248, 241, 225));
                if (onlineWagerReserving) label("Reserving gold...", 0, 50, Color(214, 211, 202));
                auto buttons = onlineWagerButtons;
                buttons[6].label = wagerSubmitted && offer >= 0 ? "Confirm?" : "OK";
                drawButtons(buttons);
                if (wagerConfirmed || (wagerSubmitted && offer < 0)) {
                    fillRect(draw, at(-79, 65), at(79, 104), Color(88, 77, 47), 4.0f * scale, 0);
                    label(wagerConfirmed ? "Confirmed" : "OK", 0, 84.5f, Color(255, 241, 192));
                }
            } else {
                const bool training = trainingPanel.load();
                label(training ? "Difficulty" : "Waiting for a player", 0, -30, Color(248, 241, 225));
                if (training) drawButtons(trainingButtons);
                else drawButtons(waitingButtons);
            }
            fillCircle(draw, at(x, y), 4.0f * scale, Color(15, 15, 15), 0);
            fillCircle(draw, at(x, y), 2.6f * scale, Color(255, 255, 255), 0);
        }

        void __stdcall DrawWager()
        {
            std::scoped_lock lock{wagerMutex};
            if (!wagerWindow->IsOpen) return;
            bool open = true;
            bool confirm = false;
            if (begin("SkyBall Pool - Wager", &open, 1 << 6)) {
                text(wagerView.description.c_str(), nullptr);
                const int maxGold = wagerView.items.empty() ? 0 : wagerView.items.front().count;
                text(std::format("Your gold: {}", maxGold).c_str(), nullptr);
                if (maxGold > 0) {
                    if (setItemWidth) setItemWidth(275);
                    inputInt("##GoldWager", &wagerView.amount, 1, 10, 0);
                    wagerView.amount = std::clamp(wagerView.amount, 0, maxGold);
                }
                if (separator) separator();
                constexpr float primaryWidth = 165;
                constexpr float cancelWidth = 90;
                constexpr float spacing = 12;
                const bool centered = contentAvailable && cursorX && setCursorX && sameLine;
                if (centered) {
                    ImVec2 space{};
                    contentAvailable(&space);
                    setCursorX(cursorX() + std::max(0.0f, (space.x - primaryWidth - cancelWidth - spacing) * 0.5f));
                }
                confirm = button(wagerView.amount == 0 ? "Play without a wager" : "Confirm wager", {primaryWidth, 0});
                if (centered) sameLine(0, spacing);
                if (button("Cancel", {cancelWidth, 0})) open = false;
            }
            end();
            if (confirm || !open) {
                std::vector<Stake> selected;
                if (wagerView.amount > 0) {
                    selected.push_back({0xF, wagerView.amount, wagerView.amount,
                        std::format("{} gold", wagerView.amount)});
                }
                wagerWindow->IsOpen = false;
                SKSE::GetTaskInterface()->AddTask([confirm, selected = std::move(selected)]() mutable {
                    if (confirm) ConfirmStake(std::move(selected));
                    else {
                        LeaveOnlineNpc();
                        CancelInvitation();
                    }
                });
            }
        }

        bool PresetTile(const char* name, TableStyle style, float width)
        {
            if (!cursorScreen || !windowDrawList || !fillQuad || !fillRect || !fillCircle || !drawText || !getFont)
                return button(name, {width, 0});
            const float fontSize = getFontSize ? getFontSize() : 14.0f;
            const float height = 82.0f + fontSize;
            ImVec2 top{};
            cursorScreen(&top);
            const auto id = std::string("##preset_") + name;
            const bool clicked = button(id.c_str(), {width, height});
            auto* draw = windowDrawList();
            if (!draw) return clicked;

            constexpr std::array cloth{Color(35, 97, 56), Color(83, 22, 30), Color(48, 49, 55), Color(14, 14, 15)};
            constexpr std::array wood{Color(66, 42, 31), Color(36, 25, 20), Color(198, 155, 68), Color(206, 200, 188)};
            constexpr std::array apron{Color(51, 33, 25), Color(27, 19, 16), Color(139, 98, 43), Color(157, 151, 141)};
            const auto at = [&](float x, float y) { return ImVec2{top.x + width * x, top.y + y}; };
            const auto quad = [&](float left, float right, float nearLeft, float nearRight, float y, float bottom, unsigned color) {
                fillQuad(draw, at(left, y), at(right, y), at(nearRight, bottom), at(nearLeft, bottom), color);
            };
            fillRect(draw, at(0.19f, 48), at(0.25f, 68), apron[style.wood], 1, 0);
            fillRect(draw, at(0.75f, 48), at(0.81f, 68), apron[style.wood], 1, 0);
            quad(0.12f, 0.88f, 0.12f, 0.88f, 48, 56, apron[style.wood]);
            quad(0.21f, 0.79f, 0.12f, 0.88f, 15, 48, wood[style.wood]);
            quad(0.25f, 0.75f, 0.17f, 0.83f, 19, 44, cloth[style.felt]);
            for (const float x : {0.25f, 0.5f, 0.75f}) fillCircle(draw, at(x, 19), 2.4f, Color(20, 17, 16), 0);
            for (const float x : {0.17f, 0.5f, 0.83f}) fillCircle(draw, at(x, 44), 2.4f, Color(20, 17, 16), 0);
            fillCircle(draw, at(0.31f, 33), 2.8f, Color(246, 241, 225), 0);
            constexpr std::array assorted{Color(226, 171, 35), Color(43, 86, 190), Color(190, 39, 42),
                Color(119, 53, 154), Color(228, 103, 33), Color(33, 122, 68)};
            for (unsigned i = 0; i < assorted.size(); ++i) {
                const float x = 0.59f + (i % 3) * 0.053f;
                const float y = 29.0f + (i / 3) * 7.0f;
                const auto color = (style.balls == 1 || style.balls == 3) ? assorted[i] : i % 2 ?
                    (style.balls == 2 ? Color(52, 138, 244) : Color(30, 78, 164)) :
                    (style.balls == 2 ? Color(241, 53, 62) : Color(184, 49, 32));
                if (style.balls >= 2)
                    fillCircle(draw, at(x, y), 4.4f, (color & 0xFFFFFFu) | 0x50000000u, 0);
                fillCircle(draw, at(x, y), 2.65f, i < 3 ? color : Color(246, 241, 225), 0);
                if (i >= 3) fillCircle(draw, at(x, y), 1.7f, color, 0);
            }
            ImVec2 titleSize{};
            if (measureText) measureText(&titleSize, name, nullptr, false, -1.0f);
            const ImVec2 title{top.x + std::max(4.0f, (width - titleSize.x) * 0.5f), top.y + 75};
            drawText(draw, getFont(), fontSize, title, Color(246, 241, 225), name, nullptr, 0, nullptr);
            return clicked;
        }

        void __stdcall Gameplay()
        {
#if BILLIARDS_ALLOW_PLACEMENT
            static TableStyle custom = TableStyle::Decode(GetPrivateProfileIntW(L"Gameplay", L"TableStyle",
                TableStyle{}.Encode(), Ini.c_str()));
            const auto saveStyle = [&] {
                if (!WritePrivateProfileStringW(L"Gameplay", L"TableStyle", std::to_wstring(custom.Encode()).c_str(), Ini.c_str()))
                    SKSE::log::warn("Could not save table style to SkyBilliards.ini");
            };
            constexpr std::array names{"Classic", "Red & Gold", "Neon", "Tournament"};
            constexpr std::array presets{TableStyle{0, 1, 0}, TableStyle{1, 2, 1},
                TableStyle{2, 1, 3}, TableStyle{0, 3, 1}};
            const auto place = [](TableStyle style) {
                SKSE::GetTaskInterface()->AddTask([style] { BeginPlacement(style); });
            };
            ImVec2 available{440.0f, 0};
            if (contentAvailable) contentAvailable(&available);
            const float width = std::max(70.0f, (available.x - 24.0f) / 4.0f);
            for (unsigned i = 0; i < presets.size(); ++i) {
                if (i && sameLine) sameLine(0, 8);
                if (PresetTile(names[i], presets[i], width)) {
                    custom = presets[i];
                    saveStyle();
                    place(custom);
                }
            }
            if (dummy) dummy({0, 9});
            if (separator) separator();
            if (dummy) dummy({0, 6});
            const auto previousStyle = custom.Encode();
            const auto options = [&](const char* heading, const auto& labels, unsigned& selected) {
                if (text) text(heading, nullptr);
                for (unsigned i = 0; i < labels.size(); ++i) {
                    const bool clicked = radio ? radio(labels[i], selected == i) :
                        button((std::string(selected == i ? "[x] " : "[ ] ") + labels[i]).c_str(), {});
                    if (clicked) selected = i;
                }
            };
            const bool columns = beginGroup && endGroup && sameLine;
            const float columnWidth = std::max(130.0f, available.x / 3.0f);
            const float firstX = cursorX ? cursorX() : 0.0f;
            const auto nextColumn = [&](unsigned index) {
                if (!columns) return;
                endGroup();
                sameLine(setCursorX ? firstX + columnWidth * index : 0.0f, 12.0f);
                beginGroup();
            };
            if (columns) beginGroup();
            options("Felt", std::array{"Classic Green", "Dark Red", "Purple Gray", "Black"}, custom.felt);
            nextColumn(1);
            options("Wood", std::array{"Dark Wood", "Ebony", "Gold", "White"}, custom.wood);
            nextColumn(2);
            options("Balls", std::array{"Red / Blue", "Multicolor", "Red / Blue Glow", "Multicolor Glow"}, custom.balls);
            if (columns) endGroup();
            if (previousStyle != custom.Encode()) saveStyle();
            if (dummy) dummy({0, 12});
            if (separator) separator();
            if (dummy) dummy({0, 8});
            const float buttonWidth = std::min(240.0f, available.x * 0.42f);
            const auto center = [&] {
                if (setCursorX) setCursorX(firstX + std::max(0.0f, (available.x - buttonWidth) * 0.5f));
            };
            bool assist = allowAssist.load();
            if (checkbox("Allow Assist", &assist)) {
                allowAssist = assist;
                if (!WritePrivateProfileStringW(L"Gameplay", L"AllowAssist", assist ? L"1" : L"0", Ini.c_str()))
                    SKSE::log::warn("Could not save Allow Assist to SkyBilliards.ini");
            }
            ImVec2 assistLabel{};
            if (measureText) measureText(&assistLabel, "Allow Assist", nullptr, false, -1.0f);
            const float fontHeight = getFontSize ? getFontSize() : 16.0f;
            if (sameLine && setCursorX && (available.x - buttonWidth) * 0.5f >= assistLabel.x + fontHeight + 24.0f)
                sameLine(0, 8.0f);
            center();
            if (button("Place", {buttonWidth, 0})) place(custom);
            if (dummy) dummy({0, 4});
            center();
            if (button("Remove placed table", {buttonWidth, 0})) SKSE::GetTaskInterface()->AddTask(NetworkPool::RemoveOwnedScene);
#endif
        }

        void __stdcall Debug()
        {
            if (checkbox("Debug Logs", &debugLogs)) {
                spdlog::set_level(debugLogs ? spdlog::level::debug : spdlog::level::warn);
                if (!WritePrivateProfileStringW(L"Debug", L"Logs", debugLogs ? L"1" : L"0", Ini.c_str())) {
                    SKSE::log::warn("Could not save Debug Logs to SkyBilliards.ini");
                }
                SKSE::log::debug("Debug Logs enabled");
            }
        }

        void Register()
        {
            const auto module = GetModuleHandleW(L"SKSEMenuFramework.dll");
            if (!module) {
                SKSE::log::warn("SKSE Menu Framework not loaded; table placement menu unavailable");
                return;
            }
            const auto addItem = reinterpret_cast<void (*)(const char*, Render)>(
                GetProcAddress(module, "AddSectionItem"));
            button = reinterpret_cast<decltype(button)>(GetProcAddress(module, "igButton"));
            checkbox = reinterpret_cast<decltype(checkbox)>(GetProcAddress(module, "igCheckbox"));
            if (!addItem || !button || !checkbox) {
                SKSE::log::warn("SKSE Menu Framework exports missing; table placement menu unavailable");
                return;
            }
            const auto addWindow = reinterpret_cast<Window* (*)(Render)>(GetProcAddress(module, "AddWindow"));
            begin = reinterpret_cast<decltype(begin)>(GetProcAddress(module, "igBegin"));
            end = reinterpret_cast<decltype(end)>(GetProcAddress(module, "igEnd"));
            text = reinterpret_cast<decltype(text)>(GetProcAddress(module, "igTextUnformatted"));
            inputInt = reinterpret_cast<decltype(inputInt)>(GetProcAddress(module, "igInputInt"));
            contentAvailable = reinterpret_cast<decltype(contentAvailable)>(GetProcAddress(module, "igGetContentRegionAvail"));
            cursorX = reinterpret_cast<decltype(cursorX)>(GetProcAddress(module, "igGetCursorPosX"));
            setCursorX = reinterpret_cast<decltype(setCursorX)>(GetProcAddress(module, "igSetCursorPosX"));
            setItemWidth = reinterpret_cast<decltype(setItemWidth)>(GetProcAddress(module, "igSetNextItemWidth"));
            sameLine = reinterpret_cast<decltype(sameLine)>(GetProcAddress(module, "igSameLine"));
            separator = reinterpret_cast<decltype(separator)>(GetProcAddress(module, "igSeparator"));
            dummy = reinterpret_cast<decltype(dummy)>(GetProcAddress(module, "igDummy"));
            mainViewport = reinterpret_cast<decltype(mainViewport)>(GetProcAddress(module, "igGetMainViewport"));
            foreground = reinterpret_cast<decltype(foreground)>(GetProcAddress(module, "igGetForegroundDrawList_Nil"));
            fillRect = reinterpret_cast<decltype(fillRect)>(GetProcAddress(module, "ImDrawList_AddRectFilled"));
            fillCircle = reinterpret_cast<decltype(fillCircle)>(GetProcAddress(module, "ImDrawList_AddCircleFilled"));
            drawLine = reinterpret_cast<decltype(drawLine)>(GetProcAddress(module, "ImDrawList_AddLine"));
            getFont = reinterpret_cast<decltype(getFont)>(GetProcAddress(module, "igGetFont"));
            getFontSize = reinterpret_cast<decltype(getFontSize)>(GetProcAddress(module, "igGetFontSize"));
            drawText = reinterpret_cast<decltype(drawText)>(GetProcAddress(module, "ImDrawList_AddText_FontPtr"));
            measureText = reinterpret_cast<decltype(measureText)>(GetProcAddress(module, "igCalcTextSize"));
            radio = reinterpret_cast<decltype(radio)>(GetProcAddress(module, "igRadioButton_Bool"));
            beginGroup = reinterpret_cast<decltype(beginGroup)>(GetProcAddress(module, "igBeginGroup"));
            endGroup = reinterpret_cast<decltype(endGroup)>(GetProcAddress(module, "igEndGroup"));
            cursorScreen = reinterpret_cast<decltype(cursorScreen)>(GetProcAddress(module, "igGetCursorScreenPos"));
            windowDrawList = reinterpret_cast<decltype(windowDrawList)>(GetProcAddress(module, "igGetWindowDrawList"));
            fillQuad = reinterpret_cast<decltype(fillQuad)>(GetProcAddress(module, "ImDrawList_AddQuadFilled"));
            if (addWindow && mainViewport && foreground && fillRect && fillCircle && drawLine && getFont && getFontSize && drawText && measureText) {
                interactionWindow = addWindow(DrawInteractionHint);
                if (interactionWindow) interactionWindow->BlockUserInput = false;
                waitingWindow = addWindow(DrawWaiting);
                if (waitingWindow) waitingWindow->BlockUserInput = false;
            } else {
                SKSE::log::warn("SkyBilliards: waiting panel draw exports unavailable");
            }
            if (addWindow && begin && end && text && inputInt) wagerWindow = addWindow(DrawWager);
#if BILLIARDS_ALLOW_PLACEMENT
            addItem("SkyBilliards/Gameplay", Gameplay);
#endif
            addItem("SkyBilliards/Debug", Debug);
        }
    }

    bool OpenWaitingWindow()
    {
        if (!Menu::waitingWindow) return false;
        if (!Menu::waitingWindow->IsOpen) {
            ++Menu::waitingGeneration;
            Menu::waitingX = 0;
            Menu::waitingY = -6;
            Menu::waitingWindow->BlockUserInput = false;
            Menu::waitingWindow->IsOpen = true;
        }
        return true;
    }

    void CloseWaitingWindow()
    {
        if (Menu::waitingWindow && Menu::waitingWindow->IsOpen.exchange(false)) ++Menu::waitingGeneration;
        Menu::onlineWagerPanel = false;
        Menu::trainingPanel = false;
    }

    bool IsWaitingWindowOpen()
    {
        return Menu::waitingWindow && Menu::waitingWindow->IsOpen;
    }

    bool IsTrainingWindowOpen()
    {
        return Menu::trainingPanel && IsWaitingWindowOpen();
    }

    bool OpenTrainingWindow()
    {
        if (!Menu::waitingWindow) return false;
        Menu::trainingPanel = true;
        if (NetworkPool::online.id) {
            NetworkPool::online.accepting = false;
            NetworkPool::online.transmitAt = {};
        }
        ++Menu::waitingGeneration;
        return OpenWaitingWindow();
    }

    bool OpenOnlineWagerWindow()
    {
        CloseWaitingWindow();
        Menu::onlineWagerAmount = 0;
        Menu::wagerSubmitted = Menu::wagerConfirmed = false;
        Menu::opponentOffer = -1;
        Menu::onlineWagerPanel = true;
        if (OpenWaitingWindow()) return true;
        Menu::onlineWagerPanel = false;
        return false;
    }

    void RefreshOnlineWagerWindow(int local, int other, int cap, bool reserving, bool submitted, bool confirmed, int offer)
    {
        Menu::onlineWagerLocal = local;
        Menu::onlineWagerOther = other;
        Menu::onlineWagerLimit = cap;
        Menu::onlineWagerReserving = reserving;
        Menu::wagerSubmitted = submitted;
        Menu::wagerConfirmed = confirmed;
        Menu::opponentOffer = offer;
        if (!submitted) Menu::onlineWagerAmount = std::min(Menu::onlineWagerAmount.load(), cap);
    }

    bool HandleWaitingInput(RE::InputEvent& event)
    {
        if (!Menu::waitingWindow || !Menu::waitingWindow->IsOpen) return false;
        if (event.eventType == RE::INPUT_EVENT_TYPE::kMouseMove) {
            auto& move = static_cast<RE::MouseMoveEvent&>(event);
            const int halfWidth = Menu::onlineWagerPanel ? 238 : 172;
            Menu::waitingX = std::clamp(Menu::waitingX.load() + move.mouseInputX, -halfWidth, halfWidth);
            const int halfHeight = Menu::onlineWagerPanel ? 117 : 63;
            Menu::waitingY = std::clamp(Menu::waitingY.load() + move.mouseInputY, -halfHeight, halfHeight);
            move.mouseInputX = move.mouseInputY = 0;
            return true;
        }
        auto* pressed = event.AsButtonEvent();
        if (!pressed) return false;
        std::optional<std::uint8_t> choice;
        if (pressed->GetDevice() == RE::INPUT_DEVICE::kMouse) {
            if (pressed->IsDown() && pressed->GetIDCode() == 0) {
                const auto select = [&](const auto& buttons) {
                    for (const auto& item : buttons) {
                        if (item.Contains(Menu::waitingX.load(), Menu::waitingY.load())) choice = item.action;
                    }
                };
                if (Menu::onlineWagerPanel) select(Menu::onlineWagerButtons);
                else if (Menu::trainingPanel) select(Menu::trainingButtons);
                else select(Menu::waitingButtons);
            }
            if (!choice) return true;
        } else {
            return false;
        }
        const auto generation = Menu::waitingGeneration.load();
        SKSE::GetTaskInterface()->AddTask([generation, action = *choice] {
            if (Menu::waitingGeneration.load() == generation && Menu::waitingWindow->IsOpen) {
                if (Menu::onlineWagerPanel) {
                    if (action == 2) {
                        NetworkPool::Interact(true);
                    } else if (!Menu::onlineWagerReserving) {
                        if (action >= 12 && action <= 17 && !NetworkPool::online.selection) {
                            Menu::onlineWagerAmount = std::clamp(Menu::onlineWagerAmount.load() +
                                Menu::wagerIncrements[action - 12], 0, Menu::onlineWagerLimit.load());
                        } else if (action == 5) {
                            NetworkPool::SubmitWager(static_cast<unsigned>(Menu::onlineWagerAmount.load()));
                        }
                    }
                } else {
                    if (action != 7) CloseWaitingWindow();
                    WaitingChoice(action);
                }
            }
        });
        return true;
    }

    bool OpenWagerWindow(const Invitation& offer)
    {
        if (!Menu::wagerWindow) return false;
        std::scoped_lock lock{Menu::wagerMutex};
        Menu::wagerView = {
            offer.offer ? std::format("{} offers {}.", offer.name, offer.offer->label) :
                std::format("{} is ready to play without a wager.", offer.name),
            offer.stakes, offer.offer && !offer.stakes.empty() ?
                std::min(offer.offer->count, offer.stakes.front().count) : 0};
        Menu::wagerWindow->IsOpen = true;
        return true;
    }

    void CloseWagerWindow()
    {
        if (Menu::wagerWindow) Menu::wagerWindow->IsOpen = false;
    }

    void ClearLegacyReferences(RE::TESObjectCELL& cell)
    {
        char plugin[256]{};
        GetPrivateProfileStringA("World", "Plugin", "BilliardsAssets.esp", plugin, std::size(plugin),
            Ini.string().c_str());
        const auto* file = RE::TESDataHandler::GetSingleton()->LookupModByName(plugin);
        if (!file || file->IsLight()) return;
        std::vector<Ref> oldRefs;
        cell.ForEachReference([&](RE::TESObjectREFR* ref) {
            const auto* base = ref ? ref->GetBaseObject() : nullptr;
            if (base && ref->IsDynamicForm() && !ref->IsDeleted()) {
                const auto id = base->GetFormID();
                const auto local = id & 0x00FFFFFF;
                if ((id >> 24) == file->compileIndex && ((local >= 0x800 && local <= 0x80A && local != 0x806) ||
                    (local >= 0x820 && local <= 0x860))) {
                    oldRefs.emplace_back(ref);

                }
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });
        for (const auto& ref : oldRefs) Remove(ref);
    }

    void OnMessage(SKSE::MessagingInterface::Message* message)
    {
        static Input input;
        static OpponentHits hits;
        switch (message->type) {
        case SKSE::MessagingInterface::kDataLoaded:
            Menu::Register();
            TableCameraUpdate::Install();
            TableLensRoll::Install();
            TableCameraButton<RE::FreeCameraState>::Install();
            TableCameraButton<RE::FirstPersonState>::Install();
            TableCameraButton<RE::ThirdPersonState>::Install();
            TableInputBlock<RE::FirstPersonState>::Install(RE::VTABLE_FirstPersonState[1]);
            TableInputBlock<RE::ThirdPersonState>::Install(RE::VTABLE_ThirdPersonState[1]);
            TableInputBlock<RE::FreeCameraState>::Install(RE::VTABLE_FreeCameraState[1]);
            TableInputBlock<RE::AttackBlockHandler>::Install(RE::VTABLE_AttackBlockHandler[0]);
            TableInputBlock<RE::ReadyWeaponHandler>::Install(RE::VTABLE_ReadyWeaponHandler[0]);
            TableInputBlock<RE::LookHandler>::Install(RE::VTABLE_LookHandler[0]);
            TableInputBlock<RE::ActivateHandler>::Install(RE::VTABLE_ActivateHandler[0]);
            TableInputBlock<RE::AutoMoveHandler>::Install(RE::VTABLE_AutoMoveHandler[0]);
            RE::ScriptEventSourceHolder::GetSingleton()->AddEventSink(&hits);
            RE::BSInputDeviceManager::GetSingleton()->PrependEventSink(&input);
            std::thread([] {
                for (;;) {
                    std::this_thread::sleep_for(8ms);
                    if ((active.load() || GetModuleHandleW(L"PlayerHub.dll") ||
                            (Menu::interactionWindow && Menu::interactionWindow->IsOpen)) && !queued.exchange(true)) {
                        SKSE::GetTaskInterface()->AddTask([] {
                            NetworkPool::Tick();
                            if (active.load()) Update();
                            Menu::UpdateInteractionHint();
                            queued = false;
                        });
                    }
                }
            }).detach();
            break;
        case SKSE::MessagingInterface::kPostLoadGame:
            if (message->data) {
                SKSE::GetTaskInterface()->AddTask([oldCell = std::exchange(legacyTableCell, 0),
                    refs = std::move(savedReferences)] {
                    for (const auto id : refs) {
                        if (auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id)) Remove(Ref{ref});
                    }
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    auto* currentCell = player ? player->GetParentCell() : nullptr;
                    if (currentCell) ClearLegacyReferences(*currentCell);
                    if (oldCell) {
                        if (auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(oldCell); cell && cell != currentCell) {
                            ClearLegacyReferences(*cell);
                        }
                    }

                });
            }
            if (const auto id = std::exchange(savedOpponent, 0); id && message->data) {
                SKSE::GetTaskInterface()->AddTask([id, flags = savedOpponentFlags] {
                    if (auto* npc = RE::TESForm::LookupByID<RE::Actor>(id)) {
                        if (flags & 2) npc->GetActorRuntimeData().boolFlags.reset(RE::Actor::BOOL_FLAGS::kMovementBlocked);
                        if (flags & 1) npc->EnableAI(true);
                        npc->EvaluatePackage(true, false);
                    }
                });
            }
            break;
        case SKSE::MessagingInterface::kPreLoadGame:
        case SKSE::MessagingInterface::kNewGame:
            NetworkPool::RemoveScenes();
            NetworkPool::Clear(false);
            NetworkPool::leave = {};
            NetworkPool::leaveCopies = 0;
            billiards::bridge::Reset();
            RemoveTable();
            break;
        }
    }
}

namespace
{
    void InitializeIni(const std::optional<std::filesystem::path>& logDirectory)
    {
        std::error_code error;
        auto absolute = std::filesystem::absolute(Ini, error);
        if (error) {
            SKSE::log::warn("Could not resolve SkyBilliards.ini: {}", error.message());
            return;
        }
        Ini = std::move(absolute);
        const auto directory = Ini.parent_path();
        std::filesystem::create_directories(directory, error);
        if (error) {
            SKSE::log::warn("Could not create SkyBilliards.ini directory: {}", error.message());
            return;
        }
        if (GetFileAttributesW(Ini.c_str()) != INVALID_FILE_ATTRIBUTES) return;

        const auto legacy = directory / "Billiards.ini";
        if (GetFileAttributesW(legacy.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!CopyFileW(legacy.c_str(), Ini.c_str(), TRUE)) {
                SKSE::log::warn("Could not migrate Billiards.ini: Win32 error {}", GetLastError());
                return;
            }
        } else {
            static_assert(TableStyle{}.Encode() == 4);
            constexpr char defaults[] =
                "[World]\r\nPlugin=BilliardsAssets.esp\r\nTable=800\r\nCueBall=801\r\n"
                "SolidBall=802\r\nEightBall=803\r\nStripedBall=804\r\nAimMarker=805\r\n"
                "SurfaceHeight=35\r\n\r\n[Gameplay]\r\nTableStyle=4\r\nAllowAssist=1\r\n"
                "\r\n[Debug]\r\nLogs=0\r\n";
            const auto file = CreateFileW(Ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                SKSE::log::warn("Could not create SkyBilliards.ini: Win32 error {}", GetLastError());
                return;
            }
            DWORD written{};
            const bool saved = WriteFile(file, defaults, sizeof(defaults) - 1, &written, nullptr) &&
                written == sizeof(defaults) - 1;
            CloseHandle(file);
            if (!saved) {
                DeleteFileW(Ini.c_str());
                SKSE::log::warn("Could not write default SkyBilliards.ini");
                return;
            }
        }

        if (logDirectory) {
            const auto legacyDebug = *logDirectory / "Billiards.settings.ini";
            const auto logs = GetPrivateProfileIntW(L"Debug", L"Logs", 2, legacyDebug.c_str());
            if (logs != 2 && !WritePrivateProfileStringW(L"Debug", L"Logs", logs ? L"1" : L"0", Ini.c_str()))
                SKSE::log::warn("Could not migrate Debug Logs to SkyBilliards.ini");
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
    SKSE::Init(skse);
    if (REL::Module::IsVR()) {
        return false;
    }
    const auto logDirectory = SKSE::log::log_directory();
    if (logDirectory) {
        const auto logPath = *logDirectory / "SkyBilliards.log";
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(logPath.string(), true);
        spdlog::set_default_logger(std::make_shared<spdlog::logger>("SkyBilliards", sink));
    }
    InitializeIni(logDirectory);
    allowAssist = GetPrivateProfileIntW(L"Gameplay", L"AllowAssist", 1, Ini.c_str()) != 0;
    debugLogs = GetPrivateProfileIntW(L"Debug", L"Logs", 0, Ini.c_str()) != 0;
    if (logDirectory) {
        spdlog::set_level(debugLogs ? spdlog::level::debug : spdlog::level::warn);
        spdlog::flush_on(spdlog::level::debug);
        SKSE::log::debug("SkyBilliards session started");
    }
    if (auto* serialization = SKSE::GetSerializationInterface()) {
        serialization->SetUniqueID(0x424C5244);  // BLRD
        serialization->SetSaveCallback(SaveOpponent);
        serialization->SetLoadCallback(LoadOpponent);
    }
    return SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
}
































