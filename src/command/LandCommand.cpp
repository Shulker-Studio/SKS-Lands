#include "command/LandCommand.h"

#include "bridge/RankBridge.h"
#include "bridge/TeamBridge.h"
#include "config/LandsConfig.h"
#include "engine/LandService.h"
#include "model/LandModels.h"
#include "selector/SelectionManager.h"
#include "sks/core/Core.h"
#include "sks/core/IdentityService.h"
#include "sks/core/OwnerId.hpp"
#include "ui/LandForms.h"

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/service/Bedrock.h"

#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include "fmt/format.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sks::lands {

struct CommandSnapshot {
    std::shared_ptr<LandService>      landService;
    std::shared_ptr<SelectionManager> selectionManager;
    std::shared_ptr<LandForms>        landForms;
    LandsConfigManager*               config     = nullptr;
    RankBridge*                       rankBridge = nullptr;
    TeamBridge*                       teamBridge = nullptr;
};

struct LandCommand::State {
    std::atomic_bool                  active{false};
    std::mutex                        mutex;
    std::weak_ptr<LandService>        landService;
    std::weak_ptr<SelectionManager>   selectionManager;
    std::weak_ptr<LandForms>          landForms;
    LandsConfigManager*               config     = nullptr;
    RankBridge*                       rankBridge = nullptr;
    TeamBridge*                       teamBridge = nullptr;

    [[nodiscard]] std::optional<CommandSnapshot> lock() {
        if (!active.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        std::scoped_lock guard(mutex);
        auto             svc = landService.lock();
        if (!svc) {
            return std::nullopt;
        }
        return CommandSnapshot{
            .landService      = std::move(svc),
            .selectionManager = selectionManager.lock(),
            .landForms        = landForms.lock(),
            .config           = config,
            .rankBridge       = rankBridge,
            .teamBridge       = teamBridge,
        };
    }
};

struct LandRequiredIdParam {
    LandRequiredTargetAction action{};
    int32_t                  id = 0;
};

struct LandRequiredNameParam {
    LandRequiredTargetAction action{};
    std::string              name;
};

struct LandOptionalParam {
    LandOptionalTargetAction action{};
};

struct LandOptionalIdParam {
    LandOptionalTargetAction action{};
    int32_t                  id = 0;
};

struct LandOptionalNameParam {
    LandOptionalTargetAction action{};
    std::string              name;
};

struct LandCreateParam {
    std::string name;
};

struct LandServerCreateParam {
    std::string slug;
    std::string name;
};

struct LandListOwnerParam {
    std::string owner;
};

struct LandRenameIdParam {
    int32_t     id = 0;
    std::string newName;
};

struct LandRenameNameParam {
    std::string name;
    std::string newName;
};

struct LandPriorityIdParam {
    int32_t id       = 0;
    int32_t priority = 0;
};

struct LandPriorityNameParam {
    std::string name;
    int32_t     priority = 0;
};

struct LandAreaRadiusSelfParam {
    int32_t radius = 0;
};

struct LandAreaRadiusIdParam {
    int32_t id     = 0;
    int32_t radius = 0;
};

struct LandAreaRadiusNameParam {
    std::string name;
    int32_t     radius = 0;
};

struct LandAreaAddIdParam {
    int32_t id   = 0;
    bool    is3d = false;
};

struct LandAreaAddNameParam {
    std::string name;
    bool        is3d = false;
};

struct LandAreaDelParam {
    int32_t areaId = 0;
};

struct LandAreaListIdParam {
    int32_t id = 0;
};

struct LandAreaListNameParam {
    std::string name;
};

struct LandTrustListIdParam {
    int32_t id = 0;
};

struct LandTrustListNameParam {
    std::string name;
};

struct LandTrustAddIdParam {
    int32_t       id = 0;
    std::string   target;
    LandTrustRole role = LandTrustRole::member;
};

struct LandTrustAddNameParam {
    std::string   name;
    std::string   target;
    LandTrustRole role = LandTrustRole::member;
};

struct LandTrustDelIdParam {
    int32_t     id = 0;
    std::string target;
};

struct LandTrustDelNameParam {
    std::string name;
    std::string target;
};

struct LandTransferReplyParam {
    LandTransferReply reply{};
};

struct LandTransferIdParam {
    int32_t     id = 0;
    std::string target;
};

struct LandTransferNameParam {
    std::string name;
    std::string target;
};

namespace {

constexpr std::string_view kDefaultQuickName  = "home";
constexpr int32_t          kDefaultQuickY     = 8;
constexpr int32_t          kAbsoluteMaxRadius = 100000;

[[nodiscard]] std::string tr(
    LandsConfigManager const* config,
    std::string_view          key,
    std::string_view          locale,
    std::string_view          fallback
) {
    if (config == nullptr) {
        return std::string{fallback};
    }
    auto value = config->translate(key, locale);
    if (value.empty() || value == key) {
        return std::string{fallback};
    }
    return value;
}

[[nodiscard]] std::string fmt1(std::string_view tmpl, std::string const& a) {
    try {
        return fmt::vformat(tmpl, fmt::make_format_args(a));
    } catch (...) {
        return std::string{tmpl};
    }
}

[[nodiscard]] std::string fmt2(std::string_view tmpl, std::string const& a, std::string const& b) {
    try {
        return fmt::vformat(tmpl, fmt::make_format_args(a, b));
    } catch (...) {
        return std::string{tmpl};
    }
}

[[nodiscard]] std::string
fmt3(std::string_view tmpl, std::string const& a, std::string const& b, std::string const& c) {
    try {
        return fmt::vformat(tmpl, fmt::make_format_args(a, b, c));
    } catch (...) {
        return std::string{tmpl};
    }
}

[[nodiscard]] std::string fmt4(
    std::string_view   tmpl,
    std::string const& a,
    std::string const& b,
    std::string const& c,
    std::string const& d
) {
    try {
        return fmt::vformat(tmpl, fmt::make_format_args(a, b, c, d));
    } catch (...) {
        return std::string{tmpl};
    }
}

[[nodiscard]] std::string trimAscii(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
        sv.remove_suffix(1);
    }
    return std::string{sv};
}

[[nodiscard]] Player* getOriginPlayer(CommandOrigin const& origin) {
    auto* entity = origin.getEntity();
    if (entity == nullptr || !entity->isPlayer()) {
        return nullptr;
    }
    return static_cast<Player*>(entity);
}

[[nodiscard]] std::string getOriginLocale(Player const* player) {
    return player != nullptr ? player->getLocaleCode() : std::string{"zh_CN"};
}

[[nodiscard]] Player* findOnlineByXuid(std::string_view xuid) {
    if (xuid.empty()) {
        return nullptr;
    }
    auto level = ll::service::getLevel();
    if (!level) {
        return nullptr;
    }
    return level->findPlayer([xuid](Player const& candidate) {
        return !candidate.isSimulated() && candidate.getXuid() == xuid;
    });
}

[[nodiscard]] Player* findOnlineByName(std::string_view name) {
    if (name.empty()) {
        return nullptr;
    }
    auto level = ll::service::getLevel();
    if (!level) {
        return nullptr;
    }
    return level->findPlayer([name](Player const& candidate) {
        return !candidate.isSimulated() && candidate.getRealName() == name;
    });
}

[[nodiscard]] std::string formatLandLabel(LandInfo const& info) {
    return "[ID:" + std::to_string(info.id) + "] " + info.name;
}

[[nodiscard]] std::string formatOwnerDisplay(std::string_view ownerId) {
    auto const view = sks::core::OwnerId::parse(ownerId);
    if (view.kind == sks::core::OwnerKind::Player) {
        if (auto* online = findOnlineByXuid(view.payload); online != nullptr) {
            return online->getRealName();
        }
        if (auto name = sks::core::identity().resolveNameByXuid(view.payload); name.has_value() && !name->empty()) {
            return *name;
        }
    }
    return std::string{ownerId};
}

[[nodiscard]] std::string describeError(LandsConfigManager const* config, LandOpError err, std::string_view locale) {
    switch (err) {
    case LandOpError::Ok:
        return tr(config, "sks.lands.err.ok", locale, "操作成功");
    case LandOpError::NotFound:
        return tr(config, "sks.lands.err.not_found", locale, "未找到指定领地");
    case LandOpError::AreaNotFound:
        return tr(config, "sks.lands.err.area_not_found", locale, "未找到指定选区");
    case LandOpError::PermissionDenied:
        return tr(config, "sks.lands.err.permission_denied", locale, "权限不足");
    case LandOpError::InvalidName:
        return tr(config, "sks.lands.err.invalid_name", locale, "领地名称不合法（1~24字符，禁空白/控制符/§）");
    case LandOpError::DuplicateName:
    case LandOpError::TargetNameConflict:
        return tr(config, "sks.lands.err.duplicate_name", locale, "目标归属下已存在同名领地");
    case LandOpError::InvalidBounds:
        return tr(config, "sks.lands.err.invalid_bounds", locale, "选区坐标无效");
    case LandOpError::AreaTooLarge:
        return tr(config, "sks.lands.err.area_too_large", locale, "选区单边长度超过上限");
    case LandOpError::Overlap:
        return tr(config, "sks.lands.err.overlap", locale, "与现有领地重叠");
    case LandOpError::SameLandOverlap:
        return tr(config, "sks.lands.err.same_land_overlap", locale, "与同一领地的其他选区重叠");
    case LandOpError::CrossDimension:
        return tr(config, "sks.lands.err.cross_dimension", locale, "禁止跨维度选区");
    case LandOpError::LimitLands:
        return tr(config, "sks.lands.err.limit_lands", locale, "领地数量已达上限");
    case LandOpError::LimitAreas:
        return tr(config, "sks.lands.err.limit_areas", locale, "该领地选区数量已达上限");
    case LandOpError::LimitBlocks:
        return tr(config, "sks.lands.err.limit_blocks", locale, "占地面积已达上限");
    case LandOpError::TargetQuotaExceeded:
        return tr(config, "sks.lands.err.target_quota_exceeded", locale, "目标配额不足");
    case LandOpError::PendingTransferExists:
        return tr(config, "sks.lands.err.pending_transfer_exists", locale, "目标已有待处理的过户请求");
    case LandOpError::TransferNotFound:
        return tr(config, "sks.lands.err.transfer_not_found", locale, "未找到待处理的过户请求");
    case LandOpError::TransferExpired:
        return tr(config, "sks.lands.err.transfer_expired", locale, "过户请求已过期");
    case LandOpError::TransferSelf:
        return tr(config, "sks.lands.err.transfer_self", locale, "不能过户给当前归属方");
    case LandOpError::TargetOffline:
        return tr(config, "sks.lands.err.target_offline", locale, "目标玩家不在线");
    case LandOpError::InvalidPriority:
        return tr(config, "sks.lands.err.invalid_priority", locale, "优先级超出允许范围");
    case LandOpError::InvalidOwner:
    case LandOpError::InvalidTarget:
        return tr(config, "sks.lands.err.invalid_target", locale, "无效的目标归属");
    default:
        return tr(config, "sks.lands.err.internal", locale, "操作失败，请稍后重试");
    }
}

[[nodiscard]] bool isAdmin(RankBridge const* rankBridge, CommandOrigin const& origin, Player const* player) {
    if (player == nullptr) {
        return origin.getPermissionsLevel() >= CommandPermissionLevel::GameDirectors;
    }
    if (player->isOperator()) {
        return true;
    }
    return rankBridge != nullptr && rankBridge->isAdmin(player->getXuid());
}

[[nodiscard]] bool canUseCommand(RankBridge const* rankBridge, CommandOrigin const& origin, Player const* player) {
    if (isAdmin(rankBridge, origin, player)) {
        return true;
    }
    if (player == nullptr) {
        return false;
    }
    return rankBridge == nullptr || rankBridge->canUseLandCommand(player->getXuid());
}

[[nodiscard]] bool canManageLand(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    Player const*                       player,
    LandInfo const&                     info
) {
    if (isAdmin(snap.rankBridge, origin, player)) {
        return true;
    }
    if (player == nullptr) {
        return false;
    }
    auto const xuid = player->getXuid();
    if (sks::core::OwnerId::matchesPlayer(info.ownerId, xuid)) {
        return true;
    }
    if (info.ownerKind == OwnerKind::Team && snap.teamBridge != nullptr) {
        auto const role = snap.teamBridge->getMemberRole(info.ownerId, xuid);
        if (role.has_value() && *role >= LandTeamRole::Officer) {
            return true;
        }
    }
    auto const personalKey = sks::core::OwnerId::player(xuid);
    if (auto const tRole = snap.landService->getTrustRole(info.id, personalKey);
        tRole.has_value() && *tRole == TrustRole::Admin) {
        return true;
    }
    if (snap.teamBridge != nullptr) {
        if (auto const teamId = snap.teamBridge->getPlayerTeamId(xuid);
            teamId.has_value() && teamId->starts_with("t:")) {
            if (auto const tRole = snap.landService->getTrustRole(info.id, *teamId);
                tRole.has_value() && *tRole == TrustRole::Admin) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] bool canDeleteOrTransferLand(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    Player const*                       player,
    LandInfo const&                     info
) {
    if (isAdmin(snap.rankBridge, origin, player)) {
        return true;
    }
    if (player == nullptr) {
        return false;
    }
    auto const xuid = player->getXuid();
    if (sks::core::OwnerId::matchesPlayer(info.ownerId, xuid)) {
        return true;
    }
    if (info.ownerKind == OwnerKind::Team && snap.teamBridge != nullptr) {
        auto const role = snap.teamBridge->getMemberRole(info.ownerId, xuid);
        return role.has_value() && *role == LandTeamRole::Owner;
    }
    return false;
}

[[nodiscard]] LandQuota getEffectiveQuota(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    Player const*                       player,
    bool                                forTeam
) {
    LandQuota quota{};
    if (snap.config == nullptr) {
        return quota;
    }
    auto const cfg = snap.config->get();
    if (isAdmin(snap.rankBridge, origin, player)) {
        quota.unlimited = true;
        return quota;
    }
    if (forTeam) {
        quota.maxLands    = cfg.team.teamMaxLands;
        quota.maxAreas    = cfg.team.teamMaxAreas;
        quota.maxBlocks   = cfg.team.teamMaxBlocks;
        quota.maxAreaSide = cfg.defaults.maxAreaSide;
        return quota;
    }
    if (player != nullptr && snap.rankBridge != nullptr) {
        return snap.rankBridge->getQuota(player->getXuid(), cfg.defaults, player->isOperator());
    }
    quota.maxLands    = cfg.defaults.maxLands;
    quota.maxAreas    = cfg.defaults.maxAreas;
    quota.maxBlocks   = cfg.defaults.maxBlocks;
    quota.maxAreaSide = cfg.defaults.maxAreaSide;
    return quota;
}

[[nodiscard]] LandQuota getQuotaForTargetOwner(
    CommandSnapshot const& snap,
    std::string_view                    targetOwnerId,
    bool                                isOp
) {
    LandQuota quota{};
    if (snap.config == nullptr) {
        return quota;
    }
    auto const cfg = snap.config->get();
    if (isOp) {
        quota.unlimited = true;
        return quota;
    }
    auto const view = sks::core::OwnerId::parse(targetOwnerId);
    if (view.kind == OwnerKind::Team) {
        quota.maxLands    = cfg.team.teamMaxLands;
        quota.maxAreas    = cfg.team.teamMaxAreas;
        quota.maxBlocks   = cfg.team.teamMaxBlocks;
        quota.maxAreaSide = cfg.defaults.maxAreaSide;
        return quota;
    }
    if (view.kind == OwnerKind::Player) {
        bool const targetOp = [&]() {
            if (auto* online = findOnlineByXuid(view.payload); online != nullptr) {
                return online->isOperator();
            }
            return false;
        }();
        if (snap.rankBridge != nullptr) {
            return snap.rankBridge->getQuota(view.payload, cfg.defaults, targetOp);
        }
    }
    quota.maxLands    = cfg.defaults.maxLands;
    quota.maxAreas    = cfg.defaults.maxAreas;
    quota.maxBlocks   = cfg.defaults.maxBlocks;
    quota.maxAreaSide = cfg.defaults.maxAreaSide;
    return quota;
}

// Numeric ID first; if not found, falls back to exact land name matching std::to_string(id).
[[nodiscard]] std::optional<int64_t> resolveLandByIdOrName(
    LandService const& svc,
    std::string_view   playerXuid,
    int32_t            idOrNumericName
) {
    return svc.resolveLandIdForPlayer(playerXuid, idOrNumericName);
}

[[nodiscard]] std::optional<int64_t> resolveLandByIdOrName(
    LandService const& svc,
    std::string_view   playerXuid,
    std::string_view   name
) {
    return svc.resolveLandIdForPlayerByName(playerXuid, name);
}

[[nodiscard]] bool isValidOwnerId(std::string_view ownerId) noexcept {
    auto const view = sks::core::OwnerId::parse(ownerId);
    return view.kind != sks::core::OwnerKind::Invalid && !view.payload.empty();
}

[[nodiscard]] std::optional<std::string> resolveOwnerOrPlayerTarget(std::string_view raw, bool allowServer) {
    auto const trimmed = trimAscii(raw);
    if (trimmed.empty()) {
        return std::nullopt;
    }
    if (trimmed.starts_with("p:") || trimmed.starts_with("t:") || (allowServer && trimmed.starts_with("s:"))) {
        if (!isValidOwnerId(trimmed)) {
            return std::nullopt;
        }
        return trimmed;
    }
    if (trimmed.starts_with("s:")) {
        return std::nullopt;
    }
    if (auto* online = findOnlineByName(trimmed); online != nullptr) {
        return sks::core::OwnerId::player(online->getXuid());
    }
    if (auto xuid = sks::core::identity().resolveXuidByName(trimmed); xuid.has_value() && !xuid->empty()) {
        return sks::core::OwnerId::player(*xuid);
    }
    return std::nullopt;
}

[[nodiscard]] AreaBounds makePlayerFeetPointBounds(Player const& player) {
    auto const    feet = player.getFeetPos();
    int32_t const bx   = static_cast<int32_t>(std::floor(feet.x));
    int32_t const by   = static_cast<int32_t>(std::floor(feet.y));
    int32_t const bz   = static_cast<int32_t>(std::floor(feet.z));
    return AreaBounds{
        .dimId = static_cast<int32_t>(player.getDimensionId()),
        .minX  = bx,
        .minY  = by,
        .minZ  = bz,
        .maxX  = bx,
        .maxY  = by,
        .maxZ  = bz,
        .is3d  = 0,
    };
}

[[nodiscard]] AreaBounds makeRadiusBounds(Player const& player, int32_t radius, bool is3d) {
    auto const    feet = player.getFeetPos();
    int32_t const bx   = static_cast<int32_t>(std::floor(feet.x));
    int32_t const by   = static_cast<int32_t>(std::floor(feet.y));
    int32_t const bz   = static_cast<int32_t>(std::floor(feet.z));
    return AreaBounds{
        .dimId = static_cast<int32_t>(player.getDimensionId()),
        .minX  = bx - radius,
        .minY  = is3d ? (by - kDefaultQuickY) : by,
        .minZ  = bz - radius,
        .maxX  = bx + radius,
        .maxY  = is3d ? (by + kDefaultQuickY) : by,
        .maxZ  = bz + radius,
        .is3d  = static_cast<uint8_t>(is3d ? 1 : 0),
    };
}

[[nodiscard]] bool requirePlayer(
    LandsConfigManager const* config,
    Player const*             player,
    CommandOutput&            output
) {
    if (player != nullptr) {
        return true;
    }
    output.error(tr(config, "sks.lands.cmd.player_only", "zh_CN", "该命令仅限玩家在游戏内执行。"));
    return false;
}

[[nodiscard]] bool requirePermission(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    Player const*                       player,
    CommandOutput&                      output
) {
    if (canUseCommand(snap.rankBridge, origin, player)) {
        return true;
    }
    output.error(describeError(snap.config, LandOpError::PermissionDenied, getOriginLocale(player)));
    return false;
}

[[nodiscard]] bool requireAdmin(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    Player const*                       player,
    CommandOutput&                      output
) {
    if (isAdmin(snap.rankBridge, origin, player)) {
        return true;
    }
    output.error(describeError(snap.config, LandOpError::PermissionDenied, getOriginLocale(player)));
    return false;
}

void showLandInfo(
    CommandSnapshot const& snap,
    Player const*                       player,
    int64_t                             landId,
    CommandOutput&                      output
) {
    auto const locale = getOriginLocale(player);
    auto const info   = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    output.success(
        fmt4(
            tr(
                snap.config,
                "sks.lands.cmd.info",
                locale,
                "领地 {}\n  归属: {}\n  选区: {} 个 | 面积: {} 格"
            ),
            formatLandLabel(*info),
            formatOwnerDisplay(info->ownerId),
            std::to_string(info->areaCount),
            std::to_string(info->totalBlocks)
        )
    );
    output.success(
        fmt1(tr(snap.config, "sks.lands.cmd.info_priority", locale, "  优先级: {}"), std::to_string(info->priority))
    );
}

void handleOptionalAction(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    LandOptionalTargetAction            action,
    std::optional<int64_t>              targetLandId
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }

    int64_t landId = 0;
    if (targetLandId.has_value()) {
        landId = *targetLandId;
    } else {
        if (!requirePlayer(snap.config, player, output)) {
            return;
        }
        auto const    feet   = player->getFeetPos();
        int32_t const dimId  = static_cast<int32_t>(player->getDimensionId());
        int32_t const bx     = static_cast<int32_t>(std::floor(feet.x));
        int32_t const by     = static_cast<int32_t>(std::floor(feet.y));
        int32_t const bz     = static_cast<int32_t>(std::floor(feet.z));
        auto const    hereId = snap.landService->getLandIdAt(dimId, bx, by, bz);
        if (!hereId.has_value()) {
            output.error(tr(snap.config, "sks.lands.cmd.not_in_land", locale, "当前脚下不在任何领地内。"));
            return;
        }
        landId = *hereId;
    }

    if (action == LandOptionalTargetAction::info) {
        showLandInfo(snap, player, landId, output);
        return;
    }

    // preview
    if (!requirePlayer(snap.config, player, output)) {
        return;
    }
    if (!snap.selectionManager) {
        output.error(tr(snap.config, "sks.lands.msg.preview_failed", locale, "无法开启预览（可能没有当前维度选区）。"));
        return;
    }
    if (snap.selectionManager->startPreview(player->getXuid(), landId)) {
        output.success(tr(snap.config, "sks.lands.msg.preview_started", locale, "已开启领地边界粒子预览。"));
    } else {
        output.error(tr(snap.config, "sks.lands.msg.preview_failed", locale, "无法开启预览（可能没有当前维度选区）。"));
    }
}

void handleRequiredAction(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    LandRequiredTargetAction            action,
    int64_t                             landId
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }

    if (action == LandRequiredTargetAction::del) {
        if (!canDeleteOrTransferLand(snap, origin, player, *info)) {
            output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
            return;
        }
        std::string const label = formatLandLabel(*info);
        auto const        err   = snap.landService->deleteLand(landId);
        if (err != LandOpError::Ok) {
            output.error(describeError(snap.config, err, locale));
            return;
        }
        output.success(fmt1(tr(snap.config, "sks.lands.cmd.deleted", locale, "已删除领地 {}。"), label));
        return;
    }

    // flag
    if (!requirePlayer(snap.config, player, output)) {
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    if (!snap.landForms) {
        output.error(describeError(snap.config, LandOpError::InternalError, locale));
        return;
    }
    snap.landForms->openFlagsMenu(*player, landId);
    output.success(fmt1(tr(snap.config, "sks.lands.cmd.opened_flags", locale, "已打开领地 {} 的权限旗标表单。"),
                        formatLandLabel(*info)));
}

void handleRename(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId,
    std::string_view                    rawNewName
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    std::string const newName = trimAscii(rawNewName);
    auto const        err     = snap.landService->renameLand(landId, newName);
    if (err != LandOpError::Ok) {
        output.error(describeError(snap.config, err, locale));
        return;
    }
    output.success(fmt1(tr(snap.config, "sks.lands.msg.renamed", locale, "领地已重命名为: {}"), newName));
}

void handlePriority(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId,
    int32_t                             priority
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requireAdmin(snap, origin, player, output)) {
        return;
    }
    auto const err = snap.landService->setPriority(landId, priority, true);
    if (err != LandOpError::Ok) {
        output.error(describeError(snap.config, err, locale));
        return;
    }
    output.success(
        fmt2(
            tr(snap.config, "sks.lands.cmd.priority_set", locale, "已将领地 [ID:{}] 的优先级设为 {}。"),
            std::to_string(landId),
            std::to_string(priority)
        )
    );
}

[[nodiscard]] bool validateRadius(
    CommandSnapshot const& snap,
    LandQuota const&       quota,
    int32_t                radius,
    std::string_view       locale,
    CommandOutput&         output
) {
    int32_t const effectiveMaxR =
        (quota.unlimited || quota.maxAreaSide <= 0) ? kAbsoluteMaxRadius : std::max(0, (quota.maxAreaSide - 1) / 2);
    if (radius < 1 || radius > effectiveMaxR) {
        output.error(
            fmt1(
                tr(snap.config, "sks.lands.cmd.invalid_radius", locale, "半径必须在 1~{} 之间。"),
                std::to_string(effectiveMaxR)
            )
        );
        return false;
    }
    return true;
}

void handleAreaRadiusTarget(
    CommandSnapshot const& snap,
    CommandOrigin const&   origin,
    CommandOutput&         output,
    int64_t                landId,
    int32_t                radius
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePlayer(snap.config, player, output) || !requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    auto const quota = getEffectiveQuota(snap, origin, player, info->ownerKind == OwnerKind::Team);
    if (!validateRadius(snap, quota, radius, locale, output)) {
        return;
    }
    auto const bounds = makeRadiusBounds(*player, radius, false);
    auto const res    = snap.landService->addArea(landId, bounds, quota, isAdmin(snap.rankBridge, origin, player));
    if (!res) {
        output.error(describeError(snap.config, res.error, locale));
        return;
    }
    output.success(
        fmt2(
            tr(snap.config, "sks.lands.msg.quick_added", locale, "已向领地 [ID:{}] 添加半径 {} 选区。"),
            std::to_string(landId),
            std::to_string(radius)
        )
    );
}

void handleAreaAdd(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId,
    bool                                is3d
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePlayer(snap.config, player, output) || !requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    auto const bounds = snap.selectionManager ? snap.selectionManager->getSelectionBounds(player->getXuid(), is3d)
                                              : std::nullopt;
    if (!bounds.has_value()) {
        output.error(
            tr(snap.config, "sks.lands.msg.selection_incomplete", locale, "请先用 pos1 和 pos2 设置同维度选区。")
        );
        return;
    }
    auto const quota = getEffectiveQuota(snap, origin, player, info->ownerKind == OwnerKind::Team);
    auto const res   = snap.landService->addArea(landId, *bounds, quota, isAdmin(snap.rankBridge, origin, player));
    if (!res || !res.value.has_value()) {
        output.error(describeError(snap.config, res.error, locale));
        return;
    }
    output.success(
        fmt1(tr(snap.config, "sks.lands.msg.area_added", locale, "选区已绑定 (#{})。"), std::to_string(*res.value))
    );
}

void handleAreaList(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    auto const areas = snap.landService->getLandAreas(landId);
    output.success(
        fmt2(
            tr(snap.config, "sks.lands.cmd.area_list_header", locale, "领地 {} 的选区列表 ({} 个):"),
            formatLandLabel(*info),
            std::to_string(areas.size())
        )
    );
    for (auto const& area : areas) {
        std::string const range = fmt::format(
            "#{}: dim={} ({}, {}, {}) -> ({}, {}, {}) [{}]",
            area.areaId,
            area.dimId,
            area.minX,
            area.minY,
            area.minZ,
            area.maxX,
            area.maxY,
            area.maxZ,
            area.is3d != 0 ? "3D" : "2D"
        );
        output.success(range);
    }
}

void handleTrustList(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    auto const entries = snap.landService->getLandTrustList(landId);
    if (entries.empty()) {
        output.success(
            fmt1(tr(snap.config, "sks.lands.cmd.trust_empty", locale, "领地 {} 当前没有信任对象。"),
                 formatLandLabel(*info))
        );
        return;
    }
    output.success(
        fmt2(
            tr(snap.config, "sks.lands.cmd.trust_header", locale, "领地 {} 信任名单 ({} 个):"),
            formatLandLabel(*info),
            std::to_string(entries.size())
        )
    );
    for (auto const& entry : entries) {
        output.success(
            fmt::format(
                "  - {} ({})",
                formatOwnerDisplay(entry.targetId),
                entry.role == TrustRole::Admin ? "admin" : "member"
            )
        );
    }
}

void handleTrustAdd(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId,
    std::string_view                    rawTarget,
    LandTrustRole                       role
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    auto const targetId = resolveOwnerOrPlayerTarget(rawTarget, false);
    if (!targetId.has_value()) {
        output.error(describeError(snap.config, LandOpError::InvalidTarget, locale));
        return;
    }
    TrustRole const trustRole = (role == LandTrustRole::admin) ? TrustRole::Admin : TrustRole::Member;
    auto const      err       = snap.landService->upsertTrust(landId, *targetId, trustRole);
    if (err != LandOpError::Ok) {
        output.error(describeError(snap.config, err, locale));
        return;
    }
    output.success(
        fmt1(tr(snap.config, "sks.lands.msg.trust_added", locale, "已更新信任对象: {}"),
             formatOwnerDisplay(*targetId))
    );
}

void handleTrustDel(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId,
    std::string_view                    rawTarget
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }
    auto const targetId = resolveOwnerOrPlayerTarget(rawTarget, false);
    if (!targetId.has_value()) {
        output.error(describeError(snap.config, LandOpError::InvalidTarget, locale));
        return;
    }
    auto const err = snap.landService->removeTrust(landId, *targetId);
    if (err != LandOpError::Ok) {
        output.error(describeError(snap.config, err, locale));
        return;
    }
    output.success(tr(snap.config, "sks.lands.msg.trust_removed", locale, "已移除信任对象。"));
}

void handleTransfer(
    CommandSnapshot const& snap,
    CommandOrigin const&                origin,
    CommandOutput&                      output,
    int64_t                             landId,
    std::string_view                    rawTarget
) {
    auto*      player = getOriginPlayer(origin);
    auto const locale = getOriginLocale(player);
    if (!requirePermission(snap, origin, player, output)) {
        return;
    }
    auto const info = snap.landService->getLandInfo(landId);
    if (!info.has_value()) {
        output.error(describeError(snap.config, LandOpError::NotFound, locale));
        return;
    }
    if (!canDeleteOrTransferLand(snap, origin, player, *info)) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }

    bool const op = isAdmin(snap.rankBridge, origin, player);
    auto const raw = trimAscii(rawTarget);
    if (raw.empty()) {
        output.error(describeError(snap.config, LandOpError::InvalidTarget, locale));
        return;
    }

    if (raw.starts_with("s:")) {
        if (!op || !isValidOwnerId(raw)) {
            output.error(describeError(snap.config, op ? LandOpError::InvalidTarget : LandOpError::PermissionDenied,
                                       locale));
            return;
        }
        auto const err = snap.landService->transferLandByOp(landId, raw);
        if (err != LandOpError::Ok) {
            output.error(describeError(snap.config, err, locale));
            return;
        }
        output.success(tr(snap.config, "sks.lands.msg.transferred", locale, "领地过户成功。"));
        return;
    }

    if (raw.starts_with("t:")) {
        if (!isValidOwnerId(raw)) {
            output.error(describeError(snap.config, LandOpError::InvalidTarget, locale));
            return;
        }
        if (op) {
            auto const err = snap.landService->transferLandByOp(landId, raw);
            if (err != LandOpError::Ok) {
                output.error(describeError(snap.config, err, locale));
                return;
            }
            output.success(tr(snap.config, "sks.lands.msg.transferred", locale, "领地过户成功。"));
            return;
        }
        if (player == nullptr) {
            output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
            return;
        }
        auto const err = snap.landService->transferPersonalToTeam(
            landId,
            player->getXuid(),
            raw,
            getEffectiveQuota(snap, origin, player, true)
        );
        if (err != LandOpError::Ok) {
            output.error(describeError(snap.config, err, locale));
            return;
        }
        output.success(tr(snap.config, "sks.lands.msg.transferred", locale, "领地过户成功。"));
        return;
    }

    auto const targetOwnerId = resolveOwnerOrPlayerTarget(raw, false);
    if (!targetOwnerId.has_value()) {
        output.error(describeError(snap.config, LandOpError::InvalidTarget, locale));
        return;
    }
    auto const view = sks::core::OwnerId::parse(*targetOwnerId);
    if (view.kind != OwnerKind::Player) {
        output.error(describeError(snap.config, LandOpError::InvalidTarget, locale));
        return;
    }
    std::string const targetXuid{view.payload};

    if (op) {
        auto const err = snap.landService->transferLandByOp(landId, *targetOwnerId);
        if (err != LandOpError::Ok) {
            output.error(describeError(snap.config, err, locale));
            return;
        }
        output.success(tr(snap.config, "sks.lands.msg.transferred", locale, "领地过户成功。"));
        return;
    }

    if (player == nullptr) {
        output.error(describeError(snap.config, LandOpError::PermissionDenied, locale));
        return;
    }

    if (info->ownerKind == OwnerKind::Team) {
        auto const quota = getQuotaForTargetOwner(snap, *targetOwnerId, false);
        auto const err   = snap.landService->transferTeamToPersonal(landId, player->getXuid(), targetXuid, quota);
        if (err != LandOpError::Ok) {
            output.error(describeError(snap.config, err, locale));
            return;
        }
        output.success(tr(snap.config, "sks.lands.msg.transferred", locale, "领地过户成功。"));
        return;
    }

    auto const req = snap.landService->requestPlayerTransfer(landId, player->getXuid(), targetXuid);
    if (!req || !req.value.has_value()) {
        output.error(describeError(snap.config, req.error, locale));
        return;
    }
    if (auto* targetPlayer = findOnlineByXuid(targetXuid); targetPlayer != nullptr) {
        if (snap.landForms) {
            snap.landForms->openTransferConfirmModal(*targetPlayer, *req.value);
        } else {
            targetPlayer->sendMessage(
                fmt2(
                    tr(
                        snap.config,
                        "sks.lands.cmd.transfer_incoming",
                        targetPlayer->getLocaleCode(),
                        "玩家 {} 申请将领地 {} 过户给你，请输入 /land transfer accept 或 deny。"
                    ),
                    player->getRealName(),
                    formatLandLabel(*info)
                )
            );
        }
    }
    output.success(
        tr(snap.config, "sks.lands.msg.transfer_requested", locale, "已发送领地过户请求，等待对方确认（60秒内有效）。")
    );
}

} // namespace

LandCommand::~LandCommand() { unregister(); }

void LandCommand::unregister() {
    if (mState) {
        mState->active.store(false, std::memory_order_release);
        std::scoped_lock guard(mState->mutex);
        mState->landService.reset();
        mState->selectionManager.reset();
        mState->landForms.reset();
        mState->config     = nullptr;
        mState->rankBridge = nullptr;
        mState->teamBridge = nullptr;
    }
}

void LandCommand::registerCommands(LandCommandDeps deps) {
    if (!mState) {
        mState = std::make_shared<State>();
    }
    {
        std::scoped_lock guard(mState->mutex);
        mState->landService      = deps.landService;
        mState->selectionManager = deps.selectionManager;
        mState->landForms        = deps.landForms;
        mState->config           = deps.config;
        mState->rankBridge       = deps.rankBridge;
        mState->teamBridge       = deps.teamBridge;
    }
    mState->active.store(true, std::memory_order_release);

    if (mRegistered) {
        return;
    }
    mRegistered = true;

    std::weak_ptr<State> weakState = mState;
    auto&                cmd       = ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
        "land",
        "Manage lands",
        CommandPermissionLevel::Any
    );

    // 1. /land (open GUI main menu)
    cmd.overload().execute([weakState](CommandOrigin const& origin, CommandOutput& output) {
        auto state = weakState.lock();
        if (!state) {
            return;
        }
        auto snap = state->lock();
        if (!snap) {
            return;
        }
        auto* player = getOriginPlayer(origin);
        if (!requirePlayer(snap->config, player, output) || !requirePermission(*snap, origin, player, output)) {
            return;
        }
        if (!snap->landForms) {
            output.error(describeError(snap->config, LandOpError::InternalError, getOriginLocale(player)));
            return;
        }
        snap->landForms->openMainMenu(*player);
    });

    // 2. /land pos1 | /land pos2
    cmd.overload().text("pos1").execute([weakState](CommandOrigin const& origin, CommandOutput& output) {
        auto state = weakState.lock();
        if (!state) {
            return;
        }
        auto snap = state->lock();
        if (!snap) {
            return;
        }
        auto*      player = getOriginPlayer(origin);
        auto const locale = getOriginLocale(player);
        if (!requirePlayer(snap->config, player, output) || !requirePermission(*snap, origin, player, output)) {
            return;
        }
        if (!snap->selectionManager) {
            output.error(describeError(snap->config, LandOpError::InternalError, locale));
            return;
        }
        auto const    feet  = player->getFeetPos();
        int32_t const dimId = static_cast<int32_t>(player->getDimensionId());
        int32_t const bx    = static_cast<int32_t>(std::floor(feet.x));
        int32_t const by    = static_cast<int32_t>(std::floor(feet.y));
        int32_t const bz    = static_cast<int32_t>(std::floor(feet.z));
        auto const    res   = snap->selectionManager->setPos1(player->getXuid(), dimId, bx, by, bz);
        if (res == SetPosOutcome::InvalidY) {
            output.error(describeError(snap->config, LandOpError::InvalidBounds, locale));
            return;
        }
        if (res == SetPosOutcome::ResetOther) {
            output.success(tr(snap->config, "sks.lands.cmd.pos_reset_other", locale, "已切换维度并重置另一端点。"));
        }
        output.success(
            fmt::format(
                "{} ({}, {}, {}, dim={})",
                tr(snap->config, "sks.lands.cmd.pos1_set", locale, "已设置选区点 1:"),
                bx,
                by,
                bz,
                dimId
            )
        );
    });

    cmd.overload().text("pos2").execute([weakState](CommandOrigin const& origin, CommandOutput& output) {
        auto state = weakState.lock();
        if (!state) {
            return;
        }
        auto snap = state->lock();
        if (!snap) {
            return;
        }
        auto*      player = getOriginPlayer(origin);
        auto const locale = getOriginLocale(player);
        if (!requirePlayer(snap->config, player, output) || !requirePermission(*snap, origin, player, output)) {
            return;
        }
        if (!snap->selectionManager) {
            output.error(describeError(snap->config, LandOpError::InternalError, locale));
            return;
        }
        auto const    feet  = player->getFeetPos();
        int32_t const dimId = static_cast<int32_t>(player->getDimensionId());
        int32_t const bx    = static_cast<int32_t>(std::floor(feet.x));
        int32_t const by    = static_cast<int32_t>(std::floor(feet.y));
        int32_t const bz    = static_cast<int32_t>(std::floor(feet.z));
        auto const    res   = snap->selectionManager->setPos2(player->getXuid(), dimId, bx, by, bz);
        if (res == SetPosOutcome::InvalidY) {
            output.error(describeError(snap->config, LandOpError::InvalidBounds, locale));
            return;
        }
        if (res == SetPosOutcome::ResetOther) {
            output.success(tr(snap->config, "sks.lands.cmd.pos_reset_other", locale, "已切换维度并重置另一端点。"));
        }
        output.success(
            fmt::format(
                "{} ({}, {}, {}, dim={})",
                tr(snap->config, "sks.lands.cmd.pos2_set", locale, "已设置选区点 2:"),
                bx,
                by,
                bz,
                dimId
            )
        );
    });

    // 3. /land create <name>
    cmd.overload<LandCreateParam>().text("create").required("name").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandCreateParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*      player = getOriginPlayer(origin);
            auto const locale = getOriginLocale(player);
            if (!requirePlayer(snap->config, player, output) || !requirePermission(*snap, origin, player, output)) {
                return;
            }
            std::string const name = trimAscii(param.name);
            auto              bounds =
                snap->selectionManager ? snap->selectionManager->getSelectionBounds(player->getXuid(), false)
                                       : std::nullopt;
            if (!bounds.has_value()) {
                bounds = makePlayerFeetPointBounds(*player);
            }
            auto const created = snap->landService->createLand(CreateLandParams{
                .ownerId  = sks::core::OwnerId::player(player->getXuid()),
                .name     = name,
                .bounds   = *bounds,
                .quota    = getEffectiveQuota(*snap, origin, player, false),
                .priority = 0,
                .isOp     = isAdmin(snap->rankBridge, origin, player),
            });
            if (!created || !created.value.has_value()) {
                output.error(describeError(snap->config, created.error, locale));
                return;
            }
            output.success(
                fmt2(
                    tr(snap->config, "sks.lands.msg.created", locale, "领地创建成功: [ID:{}] {}"),
                    std::to_string(*created.value),
                    name
                )
            );
        }
    );

    // 4. /land server create <slug> <name>
    cmd.overload<LandServerCreateParam>().text("server").text("create").required("slug").required("name").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandServerCreateParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*      player = getOriginPlayer(origin);
            auto const locale = getOriginLocale(player);
            if (!requireAdmin(*snap, origin, player, output) || !requirePlayer(snap->config, player, output)) {
                return;
            }
            std::string const slug    = trimAscii(param.slug);
            std::string const name    = trimAscii(param.name);
            std::string const ownerId = sks::core::OwnerId::server(slug);
            if (!isValidOwnerId(ownerId)) {
                output.error(describeError(snap->config, LandOpError::InvalidOwner, locale));
                return;
            }
            auto sel = snap->selectionManager ? snap->selectionManager->getSelectionBounds(player->getXuid(), false)
                                              : std::nullopt;
            AreaBounds const bounds = sel.has_value() ? *sel : makePlayerFeetPointBounds(*player);
            LandQuota quota{};
            quota.unlimited    = true;
            auto const created = snap->landService->createLand(CreateLandParams{
                .ownerId  = ownerId,
                .name     = name,
                .bounds   = bounds,
                .quota    = quota,
                .priority = 0,
                .isOp     = true,
            });
            if (!created || !created.value.has_value()) {
                output.error(describeError(snap->config, created.error, locale));
                return;
            }
            output.success(
                fmt3(
                    tr(
                        snap->config,
                        "sks.lands.cmd.server_created",
                        locale,
                        "已创建系统领地: [ID:{}] {} ({})"
                    ),
                    std::to_string(*created.value),
                    name,
                    ownerId
                )
            );
        }
    );

    // 5. /land <info|preview> (no-arg, <id: int32_t>, <name: std::string>) — int BEFORE string!
    cmd.overload<LandOptionalParam>().required("action").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandOptionalParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            handleOptionalAction(*snap, origin, output, param.action, std::nullopt);
        }
    );

    cmd.overload<LandOptionalIdParam>().required("action").required("id").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandOptionalIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleOptionalAction(*snap, origin, output, param.action, *landId);
        }
    );

    cmd.overload<LandOptionalNameParam>().required("action").required("name").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandOptionalNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleOptionalAction(*snap, origin, output, param.action, *landId);
        }
    );

    // 6. /land <del|flag> (<id: int32_t>, <name: std::string>) — NO zero-arg overload; int BEFORE string!
    cmd.overload<LandRequiredIdParam>().required("action").required("id").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandRequiredIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleRequiredAction(*snap, origin, output, param.action, *landId);
        }
    );

    cmd.overload<LandRequiredNameParam>().required("action").required("name").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandRequiredNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleRequiredAction(*snap, origin, output, param.action, *landId);
        }
    );

    // 7. /land list [owner]
    cmd.overload().text("list").execute([weakState](CommandOrigin const& origin, CommandOutput& output) {
        auto state = weakState.lock();
        if (!state) {
            return;
        }
        auto snap = state->lock();
        if (!snap) {
            return;
        }
        auto*      player = getOriginPlayer(origin);
        auto const locale = getOriginLocale(player);
        if (!requirePlayer(snap->config, player, output) || !requirePermission(*snap, origin, player, output)) {
            return;
        }
        auto const           xuid = player->getXuid();
        std::vector<int64_t> ids  = snap->landService->getLandIdsByOwner(sks::core::OwnerId::player(xuid));
        if (snap->teamBridge != nullptr) {
            if (auto const teamId = snap->teamBridge->getPlayerTeamId(xuid);
                teamId.has_value() && teamId->starts_with("t:")) {
                auto const role = snap->teamBridge->getMemberRole(*teamId, xuid);
                if (role.has_value() && *role >= LandTeamRole::Member) {
                    auto teamIds = snap->landService->getLandIdsByOwner(*teamId);
                    ids.insert(ids.end(), teamIds.begin(), teamIds.end());
                }
            }
        }
        if (ids.empty()) {
            output.success(tr(snap->config, "sks.lands.ui.list.empty", locale, "当前没有任何领地。"));
            return;
        }
        output.success(
            fmt1(tr(snap->config, "sks.lands.cmd.list_header", locale, "领地列表 ({} 个):"), std::to_string(ids.size()))
        );
        for (int64_t const id : ids) {
            if (auto const info = snap->landService->getLandInfo(id); info.has_value()) {
                output.success(fmt::format("  - {} ({})", formatLandLabel(*info), formatOwnerDisplay(info->ownerId)));
            }
        }
    });

    cmd.overload<LandListOwnerParam>().text("list").required("owner").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandListOwnerParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*      player = getOriginPlayer(origin);
            auto const locale = getOriginLocale(player);
            if (!requirePermission(*snap, origin, player, output)) {
                return;
            }
            auto const targetOwner = resolveOwnerOrPlayerTarget(param.owner, true);
            if (!targetOwner.has_value()) {
                output.error(describeError(snap->config, LandOpError::InvalidTarget, locale));
                return;
            }
            bool const isSelf = player != nullptr && sks::core::OwnerId::matchesPlayer(*targetOwner, player->getXuid());
            bool const isOwnTeam = [&]() {
                if (player == nullptr || !targetOwner->starts_with("t:") || snap->teamBridge == nullptr) {
                    return false;
                }
                auto const role = snap->teamBridge->getMemberRole(*targetOwner, player->getXuid());
                return role.has_value() && *role >= LandTeamRole::Member;
            }();
            if (!isSelf && !isOwnTeam && !isAdmin(snap->rankBridge, origin, player)) {
                output.error(describeError(snap->config, LandOpError::PermissionDenied, locale));
                return;
            }
            auto const ids = snap->landService->getLandIdsByOwner(*targetOwner);
            if (ids.empty()) {
                output.success(tr(snap->config, "sks.lands.ui.list.empty", locale, "当前没有任何领地。"));
                return;
            }
            output.success(
                fmt2(
                    tr(snap->config, "sks.lands.cmd.list_owner_header", locale, "{} 的领地列表 ({} 个):"),
                    formatOwnerDisplay(*targetOwner),
                    std::to_string(ids.size())
                )
            );
            for (int64_t const id : ids) {
                if (auto const info = snap->landService->getLandInfo(id); info.has_value()) {
                    output.success("  - " + formatLandLabel(*info));
                }
            }
        }
    );

    // 8. /land rename (<id> | <name>) <newName> — int BEFORE string!
    cmd.overload<LandRenameIdParam>().text("rename").required("id").required("newName").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandRenameIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleRename(*snap, origin, output, *landId, param.newName);
        }
    );

    cmd.overload<LandRenameNameParam>().text("rename").required("name").required("newName").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandRenameNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleRename(*snap, origin, output, *landId, param.newName);
        }
    );

    // 9. /land priority (<id> | <name>) <priority> — int BEFORE string!
    cmd.overload<LandPriorityIdParam>().text("priority").required("id").required("priority").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandPriorityIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handlePriority(*snap, origin, output, *landId, param.priority);
        }
    );

    cmd.overload<LandPriorityNameParam>().text("priority").required("name").required("priority").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandPriorityNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handlePriority(*snap, origin, output, *landId, param.priority);
        }
    );

    // 10. /land area radius <r> | <id> <r> | <name> <r> — int BEFORE string!
    cmd.overload<LandAreaRadiusSelfParam>().text("area").text("radius").required("radius").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaRadiusSelfParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*      player = getOriginPlayer(origin);
            auto const locale = getOriginLocale(player);
            if (!requirePlayer(snap->config, player, output) || !requirePermission(*snap, origin, player, output)) {
                return;
            }
            auto const quota = getEffectiveQuota(*snap, origin, player, false);
            if (!validateRadius(*snap, quota, param.radius, locale, output)) {
                return;
            }
            auto const ownerId = sks::core::OwnerId::player(player->getXuid());
            auto const bounds  = makeRadiusBounds(*player, param.radius, false);
            bool const op      = isAdmin(snap->rankBridge, origin, player);

            auto const existingIds = snap->landService->getLandIdsByOwner(ownerId);
            if (!existingIds.empty()) {
                int64_t const landId = existingIds.front();
                auto const    res    = snap->landService->addArea(landId, bounds, quota, op);
                if (!res) {
                    output.error(describeError(snap->config, res.error, locale));
                    return;
                }
                output.success(
                    fmt2(
                        tr(snap->config, "sks.lands.msg.quick_added", locale, "已向领地 [ID:{}] 添加半径 {} 选区。"),
                        std::to_string(landId),
                        std::to_string(param.radius)
                    )
                );
                return;
            }

            auto const created = snap->landService->createLand(CreateLandParams{
                .ownerId  = ownerId,
                .name     = kDefaultQuickName,
                .bounds   = bounds,
                .quota    = quota,
                .priority = 0,
                .isOp     = op,
            });
            if (!created || !created.value.has_value()) {
                output.error(describeError(snap->config, created.error, locale));
                return;
            }
            output.success(
                fmt3(
                    tr(
                        snap->config,
                        "sks.lands.msg.quick_created",
                        locale,
                        "快捷圈地成功: [ID:{}] {} (半径 {})"
                    ),
                    std::to_string(*created.value),
                    std::string{kDefaultQuickName},
                    std::to_string(param.radius)
                )
            );
        }
    );

    cmd.overload<LandAreaRadiusIdParam>().text("area").text("radius").required("id").required("radius").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaRadiusIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleAreaRadiusTarget(*snap, origin, output, *landId, param.radius);
        }
    );

    cmd.overload<LandAreaRadiusNameParam>().text("area").text("radius").required("name").required("radius").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaRadiusNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleAreaRadiusTarget(*snap, origin, output, *landId, param.radius);
        }
    );

    // 11. /land area add (<id> | <name>) [is3d] — int BEFORE string!
    cmd.overload<LandAreaAddIdParam>().text("area").text("add").required("id").optional("is3d").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaAddIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleAreaAdd(*snap, origin, output, *landId, param.is3d);
        }
    );

    cmd.overload<LandAreaAddNameParam>().text("area").text("add").required("name").optional("is3d").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaAddNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleAreaAdd(*snap, origin, output, *landId, param.is3d);
        }
    );

    // 12. /land area del <areaId>
    cmd.overload<LandAreaDelParam>().text("area").text("del").required("areaId").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaDelParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*      player = getOriginPlayer(origin);
            auto const locale = getOriginLocale(player);
            if (!requirePermission(*snap, origin, player, output)) {
                return;
            }
            auto const landId = snap->landService->findLandIdByAreaId(param.areaId);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::AreaNotFound, locale));
                return;
            }
            auto const info = snap->landService->getLandInfo(*landId);
            if (!info.has_value() || !canManageLand(*snap, origin, player, *info)) {
                output.error(describeError(snap->config, LandOpError::PermissionDenied, locale));
                return;
            }
            auto const err = snap->landService->removeArea(*landId, param.areaId);
            if (err != LandOpError::Ok) {
                output.error(describeError(snap->config, err, locale));
                return;
            }
            output.success(
                fmt1(tr(snap->config, "sks.lands.cmd.area_deleted", locale, "已移除选区 #{}。"),
                     std::to_string(param.areaId))
            );
        }
    );

    // 13. /land area list (<id> | <name>) — int BEFORE string!
    cmd.overload<LandAreaListIdParam>().text("area").text("list").required("id").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaListIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleAreaList(*snap, origin, output, *landId);
        }
    );

    cmd.overload<LandAreaListNameParam>().text("area").text("list").required("name").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandAreaListNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleAreaList(*snap, origin, output, *landId);
        }
    );

    // 14. /land trust list|add|del — int BEFORE string!
    cmd.overload<LandTrustListIdParam>().text("trust").text("list").required("id").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandTrustListIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTrustList(*snap, origin, output, *landId);
        }
    );

    cmd.overload<LandTrustListNameParam>().text("trust").text("list").required("name").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandTrustListNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTrustList(*snap, origin, output, *landId);
        }
    );

    cmd.overload<LandTrustAddIdParam>()
        .text("trust")
        .text("add")
        .required("id")
        .required("target")
        .optional("role")
        .execute([weakState](CommandOrigin const& origin, CommandOutput& output, LandTrustAddIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTrustAdd(*snap, origin, output, *landId, param.target, param.role);
        });

    cmd.overload<LandTrustAddNameParam>()
        .text("trust")
        .text("add")
        .required("name")
        .required("target")
        .optional("role")
        .execute([weakState](CommandOrigin const& origin, CommandOutput& output, LandTrustAddNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTrustAdd(*snap, origin, output, *landId, param.target, param.role);
        });

    cmd.overload<LandTrustDelIdParam>().text("trust").text("del").required("id").required("target").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandTrustDelIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTrustDel(*snap, origin, output, *landId, param.target);
        }
    );

    cmd.overload<LandTrustDelNameParam>().text("trust").text("del").required("name").required("target").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandTrustDelNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTrustDel(*snap, origin, output, *landId, param.target);
        }
    );

    // 15. /land transfer <accept|deny> | (<id> | <name>) <target> — int BEFORE string!
    cmd.overload<LandTransferReplyParam>().text("transfer").required("reply").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandTransferReplyParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*      player = getOriginPlayer(origin);
            auto const locale = getOriginLocale(player);
            if (!requirePlayer(snap->config, player, output) || !requirePermission(*snap, origin, player, output)) {
                return;
            }
            if (param.reply == LandTransferReply::deny) {
                auto const err = snap->landService->denyPendingTransfer(player->getXuid());
                if (err != LandOpError::Ok) {
                    output.error(describeError(snap->config, err, locale));
                    return;
                }
                output.success(tr(snap->config, "sks.lands.msg.transfer_denied", locale, "已拒绝领地过户请求。"));
                return;
            }
            auto const quota = getEffectiveQuota(*snap, origin, player, false);
            auto const err   = snap->landService->acceptPendingTransfer(player->getXuid(), quota);
            if (err != LandOpError::Ok) {
                output.error(describeError(snap->config, err, locale));
                return;
            }
            output.success(tr(snap->config, "sks.lands.msg.transfer_accepted", locale, "已接受领地过户！"));
        }
    );

    cmd.overload<LandTransferIdParam>().text("transfer").required("id").required("target").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandTransferIdParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.id);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTransfer(*snap, origin, output, *landId, param.target);
        }
    );

    cmd.overload<LandTransferNameParam>().text("transfer").required("name").required("target").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output, LandTransferNameParam const& param) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*            player = getOriginPlayer(origin);
            std::string const xuid = player != nullptr ? player->getXuid() : std::string{};
            auto const       landId = resolveLandByIdOrName(*snap->landService, xuid, param.name);
            if (!landId.has_value()) {
                output.error(describeError(snap->config, LandOpError::NotFound, getOriginLocale(player)));
                return;
            }
            handleTransfer(*snap, origin, output, *landId, param.target);
        }
    );

    // 16. /land orphan purge
    cmd.overload().text("orphan").text("purge").execute(
        [weakState](CommandOrigin const& origin, CommandOutput& output) {
            auto state = weakState.lock();
            if (!state) {
                return;
            }
            auto snap = state->lock();
            if (!snap) {
                return;
            }
            auto*      player = getOriginPlayer(origin);
            auto const locale = getOriginLocale(player);
            if (!requireAdmin(*snap, origin, player, output)) {
                return;
            }
            if (snap->teamBridge != nullptr && snap->teamBridge->isConnected()) {
                output.error(
                    tr(
                        snap->config,
                        "sks.lands.cmd.orphan_teams_active",
                        locale,
                        "SKS-Teams 当前已连接，无法执行孤儿领地清理。"
                    )
                );
                return;
            }
            auto const orphanIds = snap->landService->getOrphanTeamLandIds();
            if (orphanIds.empty()) {
                output.success(
                    tr(snap->config, "sks.lands.cmd.orphan_none", locale, "未检测到孤儿团队领地。")
                );
                return;
            }
            size_t purged = 0;
            for (int64_t const id : orphanIds) {
                if (snap->landService->deleteLand(id) == LandOpError::Ok) {
                    ++purged;
                }
            }
            output.success(
                fmt1(
                    tr(snap->config, "sks.lands.cmd.orphan_purged", locale, "已清理 {} 个孤儿团队领地。"),
                    std::to_string(purged)
                )
            );
        }
    );
}

} // namespace sks::lands
