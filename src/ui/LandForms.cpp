#include "ui/LandForms.h"

#include "bridge/RankBridge.h"
#include "bridge/TeamBridge.h"
#include "config/LandsConfig.h"
#include "engine/LandService.h"
#include "selector/SelectionManager.h"
#include "sks/core/Core.h"
#include "sks/core/IdentityService.h"
#include "sks/core/OwnerId.hpp"
#include "sks/core/UiHubService.h"
#include "sks/lands/LandFlags.h"
#include "sks/ui/FormHelper.hpp"

#include "ll/api/form/CustomForm.h"
#include "ll/api/form/ModalForm.h"
#include "ll/api/service/Bedrock.h"

#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include "fmt/format.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace sks::lands {

namespace {

constexpr std::string_view kModName             = "SKS-Lands";
constexpr std::string_view kHubEntryId          = "lands.main";
constexpr std::string_view kHubLabelKey         = "sks.lands.hub.entry";
constexpr int32_t          kHubOrder            = 20;
constexpr std::string_view kDefaultQuickName    = "home";
constexpr int32_t          kDefaultQuickRadius  = 8;
constexpr int32_t          kDefaultQuickYHalf   = 8;
constexpr int32_t          kNavMain             = 0;
constexpr int32_t          kNavList             = 1;
constexpr int32_t          kNavDetail           = 2;
constexpr int32_t          kNavFlags            = 3;
constexpr int32_t          kNavTrust            = 4;

struct FlagSpec {
    uint64_t         bit;
    std::string_view key;
    std::string_view fallback;
    std::string_view fieldName;
};

constexpr std::array<FlagSpec, 12> kRoleFlagSpecs{{
    {flag::BlockBreak, "sks.lands.flag.block_break", "破坏方块", "block_break"},
    {flag::BlockPlace, "sks.lands.flag.block_place", "放置方块", "block_place"},
    {flag::Container, "sks.lands.flag.container", "访问容器", "container"},
    {flag::Interact, "sks.lands.flag.interact", "方块与实体交互", "interact"},
    {flag::ItemFrame, "sks.lands.flag.item_frame", "操作展示框", "item_frame"},
    {flag::Pvp, "sks.lands.flag.pvp", "玩家 PvP", "pvp"},
    {flag::AttackPassive, "sks.lands.flag.attack_passive", "攻击友好生物", "attack_passive"},
    {flag::AttackHostile, "sks.lands.flag.attack_hostile", "攻击敌对生物", "attack_hostile"},
    {flag::PickupItem, "sks.lands.flag.pickup_item", "拾取掉落物", "pickup_item"},
    {flag::UseBucket, "sks.lands.flag.use_bucket", "使用水桶/岩浆桶", "use_bucket"},
    {flag::UseRedstone, "sks.lands.flag.use_redstone", "使用红石/门/拉杆", "use_redstone"},
    {flag::Farmland, "sks.lands.flag.farmland", "踩踏/操作耕地", "farmland"},
}};

constexpr std::array<FlagSpec, 8> kEnvFlagSpecs{{
    {flag::EnvExplosion, "sks.lands.flag.env_explosion", "允许爆炸破坏", "env_explosion"},
    {flag::EnvFireSpread, "sks.lands.flag.env_fire_spread", "允许火焰蔓延", "env_fire_spread"},
    {flag::EnvPiston, "sks.lands.flag.env_piston", "允许活塞推拉", "env_piston"},
    {flag::EnvLiquidFlow, "sks.lands.flag.env_liquid_flow", "允许流体蔓延", "env_liquid_flow"},
    {flag::EnvDispenser, "sks.lands.flag.env_dispenser", "允许发射器跨界", "env_dispenser"},
    {flag::EnvMobGriefing, "sks.lands.flag.env_mob_griefing", "允许生物破坏", "env_mob_griefing"},
    {flag::EnvMinecartHopper, "sks.lands.flag.env_minecart_hopper", "允许漏斗矿车", "env_minecart_hopper"},
    {flag::EnvFrostWalker, "sks.lands.flag.env_frost_walker", "允许冰霜行者", "env_frost_walker"},
}};

[[nodiscard]] std::string fmtArgs(std::string_view tmpl, std::string const& a) {
    try {
        return fmt::vformat(tmpl, fmt::make_format_args(a));
    } catch (...) {
        return std::string{tmpl};
    }
}

[[nodiscard]] std::string fmtArgs(std::string_view tmpl, std::string const& a, std::string const& b) {
    try {
        return fmt::vformat(tmpl, fmt::make_format_args(a, b));
    } catch (...) {
        return std::string{tmpl};
    }
}

[[nodiscard]] std::string
fmtArgs(std::string_view tmpl, std::string const& a, std::string const& b, std::string const& c) {
    try {
        return fmt::vformat(tmpl, fmt::make_format_args(a, b, c));
    } catch (...) {
        return std::string{tmpl};
    }
}

[[nodiscard]] Player* resolveOnlinePlayer(std::string_view playerXuid, ActorUniqueID actorId) {
    auto level = ll::service::getLevel();
    if (!level) {
        return nullptr;
    }
    if (actorId != ActorUniqueID::INVALID_ID()) {
        if (auto* byId = level->getPlayer(actorId);
            byId != nullptr && !byId->isSimulated() && (playerXuid.empty() || byId->getXuid() == playerXuid)) {
            return byId;
        }
    }
    if (playerXuid.empty()) {
        return nullptr;
    }
    return level->findPlayer([playerXuid](Player const& candidate) {
        return !candidate.isSimulated() && candidate.getXuid() == playerXuid;
    });
}

[[nodiscard]] Player* findOnlineByXuid(std::string_view playerXuid) {
    return resolveOnlinePlayer(playerXuid, ActorUniqueID::INVALID_ID());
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

[[nodiscard]] std::string formatLandLabel(LandInfo const& info) {
    return "[ID:" + std::to_string(info.id) + "] " + info.name;
}

[[nodiscard]] std::string extractString(ll::form::CustomFormResult const& res, std::string const& name) {
    if (!res.has_value()) {
        return {};
    }
    auto const it = res->find(name);
    if (it == res->end()) {
        return {};
    }
    if (auto const* str = std::get_if<std::string>(&it->second); str != nullptr) {
        return *str;
    }
    return {};
}

[[nodiscard]] bool extractBool(ll::form::CustomFormResult const& res, std::string const& name, bool fallback) {
    if (!res.has_value()) {
        return fallback;
    }
    auto const it = res->find(name);
    if (it == res->end()) {
        return fallback;
    }
    if (auto const* v = std::get_if<uint64>(&it->second); v != nullptr) {
        return *v != 0;
    }
    if (auto const* d = std::get_if<double>(&it->second); d != nullptr) {
        return *d != 0.0;
    }
    return fallback;
}

[[nodiscard]] size_t extractIndex(ll::form::CustomFormResult const& res, std::string const& name) {
    if (!res.has_value()) {
        return 0;
    }
    auto const it = res->find(name);
    if (it == res->end()) {
        return 0;
    }
    if (auto const* v = std::get_if<uint64>(&it->second); v != nullptr) {
        return static_cast<size_t>(*v);
    }
    if (auto const* d = std::get_if<double>(&it->second); d != nullptr) {
        return *d < 0.0 ? 0 : static_cast<size_t>(*d);
    }
    return 0;
}

[[nodiscard]] std::optional<int32_t> parsePositiveInt(std::string_view raw) {
    if (raw.empty()) {
        return std::nullopt;
    }
    std::string copy{raw};
    char*       endPtr = nullptr;
    long const  parsed = std::strtol(copy.c_str(), &endPtr, 10);
    if (endPtr == copy.c_str() || *endPtr != '\0' || parsed < 1 || parsed > 100000) {
        return std::nullopt;
    }
    return static_cast<int32_t>(parsed);
}

[[nodiscard]] std::string roleLabel(TrustRole role, LandForms const& /*self*/, std::string_view /*locale*/) {
    return role == TrustRole::Admin ? "Admin" : "Member";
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

} // namespace

LandForms::LandForms(
    std::shared_ptr<LandService>      landService,
    std::shared_ptr<SelectionManager> selectionManager,
    LandsConfigManager&               config,
    RankBridge&                       rankBridge,
    TeamBridge&                       teamBridge
)
: mLandService(std::move(landService)),
  mSelectionManager(std::move(selectionManager)),
  mConfig(&config),
  mRankBridge(&rankBridge),
  mTeamBridge(&teamBridge) {}

void LandForms::registerHubEntry() {
    if (!isActive()) {
        return;
    }
    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    sks::core::HubEntry      entry;
    entry.ownerMod = std::string{kModName};
    entry.id       = std::string{kHubEntryId};
    entry.labelKey = std::string{kHubLabelKey};
    entry.iconPath = {};
    entry.order    = kHubOrder;
    entry.onClick  = [weakSelf](std::string_view playerXuid) {
        auto self = weakSelf.lock();
        if (!self || !self->isActive()) {
            return;
        }
        auto* player = findOnlineByXuid(playerXuid);
        if (player == nullptr) {
            return;
        }
        self->openMainMenu(*player);
    };
    static_cast<void>(sks::core::uiHub().registerEntry(std::move(entry)));
}

void LandForms::shutdown() {
    mActive.store(false, std::memory_order_release);
    mLandService.reset();
    mSelectionManager.reset();
    mConfig     = nullptr;
    mRankBridge = nullptr;
    mTeamBridge = nullptr;
}

std::string LandForms::tr(std::string_view key, std::string_view locale, std::string_view fallback) const {
    if (mConfig == nullptr) {
        return std::string{fallback};
    }
    auto value = mConfig->translate(key, locale);
    if (value.empty() || value == key) {
        return std::string{fallback};
    }
    return value;
}

std::string LandForms::describeError(LandOpError err, std::string_view locale) const {
    switch (err) {
    case LandOpError::Ok:
        return tr("sks.lands.err.ok", locale, "操作成功");
    case LandOpError::NotFound:
        return tr("sks.lands.err.not_found", locale, "未找到指定领地");
    case LandOpError::AreaNotFound:
        return tr("sks.lands.err.area_not_found", locale, "未找到指定选区");
    case LandOpError::PermissionDenied:
        return tr("sks.lands.err.permission_denied", locale, "权限不足");
    case LandOpError::InvalidName:
        return tr("sks.lands.err.invalid_name", locale, "领地名称不合法（1~24字符，禁空白/控制符/§）");
    case LandOpError::DuplicateName:
    case LandOpError::TargetNameConflict:
        return tr("sks.lands.err.duplicate_name", locale, "目标归属下已存在同名领地");
    case LandOpError::InvalidBounds:
        return tr("sks.lands.err.invalid_bounds", locale, "选区坐标无效");
    case LandOpError::AreaTooLarge:
        return tr("sks.lands.err.area_too_large", locale, "选区单边长度超过上限");
    case LandOpError::Overlap:
        return tr("sks.lands.err.overlap", locale, "与现有领地重叠");
    case LandOpError::SameLandOverlap:
        return tr("sks.lands.err.same_land_overlap", locale, "与同一领地的其他选区重叠");
    case LandOpError::CrossDimension:
        return tr("sks.lands.err.cross_dimension", locale, "禁止跨维度选区");
    case LandOpError::LimitLands:
        return tr("sks.lands.err.limit_lands", locale, "领地数量已达上限");
    case LandOpError::LimitAreas:
        return tr("sks.lands.err.limit_areas", locale, "该领地选区数量已达上限");
    case LandOpError::LimitBlocks:
        return tr("sks.lands.err.limit_blocks", locale, "占地面积已达上限");
    case LandOpError::TargetQuotaExceeded:
        return tr("sks.lands.err.target_quota_exceeded", locale, "目标配额不足");
    case LandOpError::PendingTransferExists:
        return tr("sks.lands.err.pending_transfer_exists", locale, "目标已有待处理的过户请求");
    case LandOpError::TransferNotFound:
        return tr("sks.lands.err.transfer_not_found", locale, "未找到待处理的过户请求");
    case LandOpError::TransferExpired:
        return tr("sks.lands.err.transfer_expired", locale, "过户请求已过期");
    case LandOpError::TransferSelf:
        return tr("sks.lands.err.transfer_self", locale, "不能过户给当前归属方");
    case LandOpError::TargetOffline:
        return tr("sks.lands.err.target_offline", locale, "目标玩家不在线");
    case LandOpError::InvalidOwner:
    case LandOpError::InvalidTarget:
        return tr("sks.lands.err.invalid_target", locale, "无效的目标归属");
    default:
        return tr("sks.lands.err.internal", locale, "操作失败，请稍后重试");
    }
}

bool LandForms::isAdminPlayer(Player const& player) const {
    if (player.isOperator()) {
        return true;
    }
    return mRankBridge != nullptr && mRankBridge->isAdmin(player.getXuid());
}

bool LandForms::canManageLand(Player const& player, LandInfo const& info) const {
    if (isAdminPlayer(player)) {
        return true;
    }
    auto const xuid = player.getXuid();
    if (sks::core::OwnerId::matchesPlayer(info.ownerId, xuid)) {
        return true;
    }
    if (info.ownerKind == OwnerKind::Team && mTeamBridge != nullptr) {
        auto const role = mTeamBridge->getMemberRole(info.ownerId, xuid);
        if (role.has_value() && *role >= LandTeamRole::Officer) {
            return true;
        }
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return false;
    }
    auto const personalKey = sks::core::OwnerId::player(xuid);
    if (auto const tRole = svc->getTrustRole(info.id, personalKey);
        tRole.has_value() && *tRole == TrustRole::Admin) {
        return true;
    }
    if (mTeamBridge != nullptr) {
        if (auto const teamId = mTeamBridge->getPlayerTeamId(xuid); teamId.has_value() && teamId->starts_with("t:")) {
            if (auto const tRole = svc->getTrustRole(info.id, *teamId);
                tRole.has_value() && *tRole == TrustRole::Admin) {
                return true;
            }
        }
    }
    return false;
}

bool LandForms::canDeleteOrTransferLand(Player const& player, LandInfo const& info) const {
    if (isAdminPlayer(player)) {
        return true;
    }
    auto const xuid = player.getXuid();
    if (sks::core::OwnerId::matchesPlayer(info.ownerId, xuid)) {
        return true;
    }
    if (info.ownerKind == OwnerKind::Team && mTeamBridge != nullptr) {
        auto const role = mTeamBridge->getMemberRole(info.ownerId, xuid);
        return role.has_value() && *role == LandTeamRole::Owner;
    }
    return false;
}

LandQuota LandForms::getEffectiveQuota(Player const& player, bool forTeam) const {
    LandQuota quota{};
    if (mConfig == nullptr) {
        return quota;
    }
    auto const cfg = mConfig->get();
    if (isAdminPlayer(player)) {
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
    if (mRankBridge != nullptr) {
        return mRankBridge->getQuota(player.getXuid(), cfg.defaults, player.isOperator());
    }
    quota.maxLands    = cfg.defaults.maxLands;
    quota.maxAreas    = cfg.defaults.maxAreas;
    quota.maxBlocks   = cfg.defaults.maxBlocks;
    quota.maxAreaSide = cfg.defaults.maxAreaSide;
    return quota;
}

void LandForms::pushNav(std::string_view playerXuid, int64_t landId, int menuKind) {
    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    sks::core::uiHub().pushNav(
        kModName,
        playerXuid,
        [weakSelf, landId, menuKind](std::string_view xuid) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* player = findOnlineByXuid(xuid);
            if (player == nullptr) {
                return;
            }
            switch (menuKind) {
            case kNavMain:
                self->openMainMenu(*player);
                break;
            case kNavList:
                self->openLandListMenu(*player);
                break;
            case kNavDetail:
                self->openLandDetailMenu(*player, landId);
                break;
            case kNavFlags:
                self->openFlagsMenu(*player, landId);
                break;
            case kNavTrust:
                self->openTrustMenu(*player, landId);
                break;
            default:
                self->openMainMenu(*player);
                break;
            }
        }
    );
}

void LandForms::openMainMenu(Player& player) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }

    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const ownerId    = sks::core::OwnerId::player(playerXuid);
    auto const ownedCount = svc->getLandCountByOwner(ownerId);
    auto const feetPos    = player.getFeetPos();
    auto const dimId      = static_cast<int32_t>(player.getDimensionId());
    auto const bx         = static_cast<int32_t>(std::floor(feetPos.x));
    auto const by         = static_cast<int32_t>(std::floor(feetPos.y));
    auto const bz         = static_cast<int32_t>(std::floor(feetPos.z));
    auto const hereInfo   = svc->getLandInfoAt(dimId, bx, by, bz);
    auto const pendingOpt = svc->getPendingTransfer(playerXuid);

    std::string content = fmtArgs(
        tr("sks.lands.ui.main.content", locale, "我的领地数: {}"),
        std::to_string(ownedCount)
    );
    if (hereInfo.has_value()) {
        content += "\n" + fmtArgs(
            tr("sks.lands.ui.main.current_land", locale, "当前位置: {}"),
            formatLandLabel(*hereInfo)
        );
    }

    sks::ui::PagedSimpleForm form{
        "sks.lands.main",
        tr("sks.lands.ui.main.title", locale, "领地管理"),
        content
    };
    form.setPrevLabel(tr("sks.lands.ui.common.prev", locale, "上一页"))
        .setNextLabel(tr("sks.lands.ui.common.next", locale, "下一页"))
        .setBackLabel(tr("sks.lands.ui.common.back", locale, "返回"));

    std::weak_ptr<LandForms> weakSelf = weak_from_this();

    form.addItem(
        tr("sks.lands.ui.main.quick_claim", locale, "一键半径圈地"),
        [weakSelf, playerXuid, actorId](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                self->pushNav(playerXuid, 0, kNavMain);
                self->openQuickClaimForm(*p);
            }
        }
    );

    form.addItem(
        tr("sks.lands.ui.main.my_lands", locale, "我的领地列表"),
        [weakSelf, playerXuid, actorId](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                self->pushNav(playerXuid, 0, kNavMain);
                self->openLandListMenu(*p);
            }
        }
    );

    form.addItem(
        tr("sks.lands.ui.main.create", locale, "创建空领地"),
        [weakSelf, playerXuid, actorId](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                self->pushNav(playerXuid, 0, kNavMain);
                self->openCreateLandForm(*p);
            }
        }
    );

    if (hereInfo.has_value()) {
        int64_t const hereId = hereInfo->id;
        form.addItem(
            fmtArgs(tr("sks.lands.ui.main.manage_current", locale, "管理脚下领地 ({})"), hereInfo->name),
            [weakSelf, playerXuid, actorId, hereId](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                    self->pushNav(playerXuid, 0, kNavMain);
                    self->openLandDetailMenu(*p, hereId);
                }
            }
        );
    }

    if (pendingOpt.has_value()) {
        PendingTransfer const pendingCopy = *pendingOpt;
        form.addItem(
            tr("sks.lands.ui.main.pending_transfer", locale, "处理待接收领地过户"),
            [weakSelf, playerXuid, actorId, pendingCopy](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                    self->openTransferConfirmModal(*p, pendingCopy);
                }
            }
        );
    }

    if (auto const cur = mSelectionManager.lock(); cur && cur->hasActivePreview(playerXuid)) {
        form.addItem(
            tr("sks.lands.ui.main.stop_preview", locale, "停止边界预览"),
            [weakSelf, playerXuid, actorId](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                auto* p = resolveOnlinePlayer(playerXuid, actorId);
                if (p == nullptr) {
                    return;
                }
                if (auto s = self->mSelectionManager.lock()) {
                    static_cast<void>(s->stopPreview(playerXuid));
                }
                p->sendMessage(self->tr("sks.lands.msg.preview_stopped", p->getLocaleCode(), "已停止领地边界预览。"));
            }
        );
    }

    form.sendTo(player);
}

void LandForms::openLandListMenu(Player& player) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }

    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const ownerId    = sks::core::OwnerId::player(playerXuid);

    std::vector<int64_t> ids = svc->getLandIdsByOwner(ownerId);
    if (mTeamBridge != nullptr) {
        if (auto const teamId = mTeamBridge->getPlayerTeamId(playerXuid);
            teamId.has_value() && teamId->starts_with("t:")) {
            auto const role = mTeamBridge->getMemberRole(*teamId, playerXuid);
            if (role.has_value() && *role >= LandTeamRole::Member) {
                auto teamIds = svc->getLandIdsByOwner(*teamId);
                ids.insert(ids.end(), teamIds.begin(), teamIds.end());
            }
        }
    }

    sks::ui::PagedSimpleForm form{
        "sks.lands.list",
        tr("sks.lands.ui.list.title", locale, "领地列表"),
        ids.empty()
            ? tr("sks.lands.ui.list.empty", locale, "当前没有任何领地。")
            : tr("sks.lands.ui.list.content", locale, "选择要管理的领地：")
    };
    form.setPrevLabel(tr("sks.lands.ui.common.prev", locale, "上一页"))
        .setNextLabel(tr("sks.lands.ui.common.next", locale, "下一页"))
        .setBackLabel(tr("sks.lands.ui.common.back", locale, "返回"));

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    for (int64_t const landId : ids) {
        auto const info = svc->getLandInfo(landId);
        if (!info.has_value()) {
            continue;
        }
        std::string label = formatLandLabel(*info);
        if (info->ownerKind == OwnerKind::Team) {
            label += " [T]";
        }
        form.addItem(std::move(label), [weakSelf, playerXuid, actorId, landId](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                self->pushNav(playerXuid, 0, kNavList);
                self->openLandDetailMenu(*p, landId);
            }
        });
    }

    form.sendTo(player);
}

void LandForms::openLandDetailMenu(Player& player, int64_t landId) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }

    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const info       = svc->getLandInfo(landId);
    if (!info.has_value()) {
        player.sendMessage(describeError(LandOpError::NotFound, locale));
        return;
    }

    std::string content = fmtArgs(
        tr("sks.lands.ui.detail.owner", locale, "归属: {}"),
        formatOwnerDisplay(info->ownerId)
    );
    content += "\n" + fmtArgs(
        tr("sks.lands.ui.detail.stats", locale, "选区: {} 个 | 面积: {} 格 | 优先级: {}"),
        std::to_string(info->areaCount),
        std::to_string(info->totalBlocks),
        std::to_string(info->priority)
    );

    sks::ui::PagedSimpleForm form{"sks.lands.detail", formatLandLabel(*info), content};
    form.setPrevLabel(tr("sks.lands.ui.common.prev", locale, "上一页"))
        .setNextLabel(tr("sks.lands.ui.common.next", locale, "下一页"))
        .setBackLabel(tr("sks.lands.ui.common.back", locale, "返回"));

    std::weak_ptr<LandForms> weakSelf   = weak_from_this();
    bool const               canManage  = canManageLand(player, *info);
    bool const               canOwnOps  = canDeleteOrTransferLand(player, *info);
    std::string const        nameCopy   = info->name;

    form.addItem(
        tr("sks.lands.ui.detail.preview", locale, "粒子边界预览"),
        [weakSelf, playerXuid, actorId, landId](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto const loc = p->getLocaleCode();
            auto       sel = self->mSelectionManager.lock();
            if (sel && sel->startPreview(playerXuid, landId)) {
                p->sendMessage(self->tr("sks.lands.msg.preview_started", loc, "已开启领地边界粒子预览。"));
            } else {
                p->sendMessage(self->tr("sks.lands.msg.preview_failed", loc, "无法开启预览（可能没有当前维度选区）。"));
            }
        }
    );

    if (canManage) {
        form.addItem(
            tr("sks.lands.ui.detail.flags", locale, "权限旗标设置"),
            [weakSelf, playerXuid, actorId, landId](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                    self->pushNav(playerXuid, landId, kNavDetail);
                    self->openFlagsMenu(*p, landId);
                }
            }
        );

        form.addItem(
            tr("sks.lands.ui.detail.trust", locale, "信任名单管理"),
            [weakSelf, playerXuid, actorId, landId](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                    self->pushNav(playerXuid, landId, kNavDetail);
                    self->openTrustMenu(*p, landId);
                }
            }
        );

        form.addItem(
            tr("sks.lands.ui.detail.add_area_selection", locale, "绑定当前选区 (pos1~pos2)"),
            [weakSelf, playerXuid, actorId, landId](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                auto* p = resolveOnlinePlayer(playerXuid, actorId);
                if (p == nullptr) {
                    return;
                }
                auto const loc = p->getLocaleCode();
                auto       s   = self->mLandService.lock();
                auto       sel = self->mSelectionManager.lock();
                if (!s || !sel) {
                    return;
                }
                auto const cur = s->getLandInfo(landId);
                if (!cur.has_value() || !self->canManageLand(*p, *cur)) {
                    p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                    return;
                }
                auto const bounds = sel->getSelectionBounds(playerXuid, false);
                if (!bounds.has_value()) {
                    p->sendMessage(
                        self->tr("sks.lands.msg.selection_incomplete", loc, "请先用 pos1 和 pos2 设置同维度选区。")
                    );
                    return;
                }
                auto const quota = self->getEffectiveQuota(*p, cur->ownerKind == OwnerKind::Team);
                auto const res   = s->addArea(landId, *bounds, quota, self->isAdminPlayer(*p));
                if (!res) {
                    p->sendMessage(self->describeError(res.error, loc));
                    return;
                }
                p->sendMessage(
                    fmtArgs(
                        self->tr("sks.lands.msg.area_added", loc, "选区已绑定 (#{})。"),
                        std::to_string(*res.value)
                    )
                );
            }
        );

        form.addItem(
            tr("sks.lands.ui.detail.rename", locale, "重命名领地"),
            [weakSelf, playerXuid, actorId, landId](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                    self->pushNav(playerXuid, landId, kNavDetail);
                    self->openRenameForm(*p, landId);
                }
            }
        );
    }

    if (canOwnOps) {
        form.addItem(
            tr("sks.lands.ui.detail.transfer", locale, "过户领地"),
            [weakSelf, playerXuid, actorId, landId](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                    self->pushNav(playerXuid, landId, kNavDetail);
                    self->openTransferForm(*p, landId);
                }
            }
        );

        form.addItem(
            tr("sks.lands.ui.detail.delete", locale, "删除领地"),
            [weakSelf, playerXuid, actorId, landId, nameCopy](Player&) {
                auto self = weakSelf.lock();
                if (!self || !self->isActive()) {
                    return;
                }
                if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                    self->openDeleteConfirmModal(*p, landId, nameCopy);
                }
            }
        );
    }

    form.sendTo(player);
}

void LandForms::openCreateLandForm(Player& player) {
    if (!isActive()) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();

    ll::form::CustomForm form{
        sks::ui::formatTitle("sks.lands.main", tr("sks.lands.ui.create.title", locale, "创建领地"))
    };
    form.appendInput(
        "name",
        tr("sks.lands.ui.create.name", locale, "领地名称 (1~24 字符)"),
        "home",
        {}
    );
    form.appendToggle(
        "use_selection",
        tr("sks.lands.ui.create.use_selection", locale, "同时绑定当前 pos1~pos2 选区"),
        false
    );
    form.appendToggle(
        "is_3d",
        tr("sks.lands.ui.create.is_3d", locale, "3D 立体选区"),
        false
    );

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId](
            Player&,
            ll::form::CustomFormResult const& res,
            ll::form::FormCancelReason        reason
        ) {
            if (reason.has_value() || !res.has_value()) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto svc = self->mLandService.lock();
            if (!svc) {
                return;
            }
            auto const loc  = p->getLocaleCode();
            auto const name = trimAscii(extractString(res, "name"));
            if (!LandService::validateName(name)) {
                p->sendMessage(self->describeError(LandOpError::InvalidName, loc));
                return;
            }

            bool const useSelection = extractBool(res, "use_selection", false);
            bool const is3d         = extractBool(res, "is_3d", false);
            AreaBounds bounds{};
            if (useSelection) {
                auto sel = self->mSelectionManager.lock();
                auto opt = sel ? sel->getSelectionBounds(playerXuid, is3d) : std::nullopt;
                if (!opt.has_value()) {
                    p->sendMessage(
                        self->tr("sks.lands.msg.selection_incomplete", loc, "请先用 pos1 和 pos2 设置同维度选区。")
                    );
                    return;
                }
                bounds = *opt;
            } else {
                auto const feet = p->getFeetPos();
                bounds          = AreaBounds{
                    .dimId = static_cast<int32_t>(p->getDimensionId()),
                    .minX  = static_cast<int32_t>(std::floor(feet.x)),
                    .minY  = static_cast<int32_t>(std::floor(feet.y)),
                    .minZ  = static_cast<int32_t>(std::floor(feet.z)),
                    .maxX  = static_cast<int32_t>(std::floor(feet.x)),
                    .maxY  = static_cast<int32_t>(std::floor(feet.y)),
                    .maxZ  = static_cast<int32_t>(std::floor(feet.z)),
                    .is3d  = 0,
                };
            }

            auto const created = svc->createLand(CreateLandParams{
                .ownerId  = sks::core::OwnerId::player(playerXuid),
                .name     = name,
                .bounds   = bounds,
                .quota    = self->getEffectiveQuota(*p, false),
                .priority = 0,
                .isOp     = self->isAdminPlayer(*p),
            });
            if (!created || !created.value.has_value()) {
                p->sendMessage(self->describeError(created.error, loc));
                return;
            }
            p->sendMessage(
                fmtArgs(
                    self->tr("sks.lands.msg.created", loc, "领地创建成功: [ID:{}] {}"),
                    std::to_string(*created.value),
                    name
                )
            );
            self->openLandDetailMenu(*p, *created.value);
        }
    );
}

void LandForms::openQuickClaimForm(Player& player) {
    if (!isActive() || mConfig == nullptr) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const maxSide    = std::max(1, mConfig->get().defaults.maxAreaSide);
    int32_t const maxR    = std::max(1, (maxSide - 1) / 2);

    ll::form::CustomForm form{
        sks::ui::formatTitle("sks.lands.quick_claim", tr("sks.lands.ui.quick.title", locale, "一键半径圈地"))
    };
    form.appendInput(
        "name",
        tr("sks.lands.ui.quick.name", locale, "领地名称（留空则使用或创建 home）"),
        std::string{kDefaultQuickName},
        {}
    );
    form.appendInput(
        "radius",
        fmtArgs(tr("sks.lands.ui.quick.radius", locale, "圈地半径 (1~{})"), std::to_string(maxR)),
        std::to_string(std::min(kDefaultQuickRadius, maxR)),
        std::to_string(std::min(kDefaultQuickRadius, maxR))
    );
    form.appendToggle(
        "is_3d",
        tr("sks.lands.ui.quick.is_3d", locale, "使用 3D 立体选区（脚下 ±8 格）"),
        false
    );

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId](
            Player&,
            ll::form::CustomFormResult const& res,
            ll::form::FormCancelReason        reason
        ) {
            if (reason.has_value() || !res.has_value()) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto svc = self->mLandService.lock();
            if (!svc) {
                return;
            }

            auto const loc       = p->getLocaleCode();
            auto const radiusOpt = parsePositiveInt(trimAscii(extractString(res, "radius")));
            if (!radiusOpt.has_value()) {
                p->sendMessage(self->describeError(LandOpError::InvalidBounds, loc));
                return;
            }
            int32_t const radius = *radiusOpt;
            bool const    is3d   = extractBool(res, "is_3d", false);
            std::string   name   = trimAscii(extractString(res, "name"));
            if (name.empty()) {
                name = std::string{kDefaultQuickName};
            }
            if (!LandService::validateName(name)) {
                p->sendMessage(self->describeError(LandOpError::InvalidName, loc));
                return;
            }

            auto const    feet   = p->getFeetPos();
            int32_t const dimId  = static_cast<int32_t>(p->getDimensionId());
            int32_t const cx     = static_cast<int32_t>(std::floor(feet.x));
            int32_t const cy     = static_cast<int32_t>(std::floor(feet.y));
            int32_t const cz     = static_cast<int32_t>(std::floor(feet.z));
            AreaBounds const bounds{
                .dimId = dimId,
                .minX  = cx - radius,
                .minY  = is3d ? cy - kDefaultQuickYHalf : 0,
                .minZ  = cz - radius,
                .maxX  = cx + radius,
                .maxY  = is3d ? cy + kDefaultQuickYHalf : 0,
                .maxZ  = cz + radius,
                .is3d  = static_cast<uint8_t>(is3d ? 1 : 0),
            };

            auto const ownerId = sks::core::OwnerId::player(playerXuid);
            auto const quota   = self->getEffectiveQuota(*p, false);
            bool const isOp    = self->isAdminPlayer(*p);

            if (auto const existing = svc->findLandIdByName(ownerId, name); existing.has_value()) {
                auto const areaRes = svc->addArea(*existing, bounds, quota, isOp);
                if (!areaRes) {
                    p->sendMessage(self->describeError(areaRes.error, loc));
                    return;
                }
                p->sendMessage(
                    fmtArgs(
                        self->tr("sks.lands.msg.quick_added", loc, "已向领地 [ID:{}] 添加半径 {} 选区。"),
                        std::to_string(*existing),
                        std::to_string(radius)
                    )
                );
                if (auto sel = self->mSelectionManager.lock()) {
                    static_cast<void>(sel->startPreview(playerXuid, *existing));
                }
                return;
            }

            auto const created = svc->createLand(CreateLandParams{
                .ownerId  = ownerId,
                .name     = name,
                .bounds   = bounds,
                .quota    = quota,
                .priority = 0,
                .isOp     = isOp,
            });
            if (!created || !created.value.has_value()) {
                p->sendMessage(self->describeError(created.error, loc));
                return;
            }
            p->sendMessage(
                fmtArgs(
                    self->tr("sks.lands.msg.quick_created", loc, "快捷圈地成功: [ID:{}] {} (半径 {})"),
                    std::to_string(*created.value),
                    name,
                    std::to_string(radius)
                )
            );
            if (auto sel = self->mSelectionManager.lock()) {
                static_cast<void>(sel->startPreview(playerXuid, *created.value));
            }
        }
    );
}

void LandForms::openFlagsMenu(Player& player, int64_t landId) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const info       = svc->getLandInfo(landId);
    if (!info.has_value()) {
        player.sendMessage(describeError(LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(player, *info)) {
        player.sendMessage(describeError(LandOpError::PermissionDenied, locale));
        return;
    }

    sks::ui::PagedSimpleForm form{
        "sks.lands.flags",
        fmtArgs(tr("sks.lands.ui.flags.title", locale, "权限旗标 - {}"), info->name),
        tr("sks.lands.ui.flags.content", locale, "选择要编辑的权限分组：")
    };
    form.setPrevLabel(tr("sks.lands.ui.common.prev", locale, "上一页"))
        .setNextLabel(tr("sks.lands.ui.common.next", locale, "下一页"))
        .setBackLabel(tr("sks.lands.ui.common.back", locale, "返回"));

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    auto addTab = [&](std::string label, FlagTab tab) {
        form.addItem(std::move(label), [weakSelf, playerXuid, actorId, landId, tab](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                self->pushNav(playerXuid, landId, kNavFlags);
                self->openFlagTabEditor(*p, landId, tab);
            }
        });
    };

    addTab(tr("sks.lands.ui.flags.tab_guest", locale, "访客权限 (Guest)"), FlagTab::Guest);
    addTab(tr("sks.lands.ui.flags.tab_ally", locale, "盟友权限 (Ally)"), FlagTab::Ally);
    addTab(tr("sks.lands.ui.flags.tab_member", locale, "成员权限 (Member)"), FlagTab::Member);
    addTab(tr("sks.lands.ui.flags.tab_env", locale, "环境旗标 (Environment)"), FlagTab::Env);

    form.sendTo(player);
}

void LandForms::openFlagTabEditor(Player& player, int64_t landId, FlagTab tab) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const info       = svc->getLandInfo(landId);
    if (!info.has_value()) {
        player.sendMessage(describeError(LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(player, *info)) {
        player.sendMessage(describeError(LandOpError::PermissionDenied, locale));
        return;
    }

    uint64_t    currentMask = 0;
    std::string tabTitle;
    switch (tab) {
    case FlagTab::Guest:
        currentMask = info->guestFlags;
        tabTitle    = tr("sks.lands.ui.flags.tab_guest", locale, "访客权限 (Guest)");
        break;
    case FlagTab::Ally:
        currentMask = info->allyFlags;
        tabTitle    = tr("sks.lands.ui.flags.tab_ally", locale, "盟友权限 (Ally)");
        break;
    case FlagTab::Member:
        currentMask = info->memberFlags;
        tabTitle    = tr("sks.lands.ui.flags.tab_member", locale, "成员权限 (Member)");
        break;
    case FlagTab::Env:
        currentMask = info->envFlags;
        tabTitle    = tr("sks.lands.ui.flags.tab_env", locale, "环境旗标 (Environment)");
        break;
    }

    ll::form::CustomForm form{sks::ui::formatTitle("sks.lands.flags", tabTitle + " - " + info->name)};
    if (tab == FlagTab::Env) {
        for (auto const& spec : kEnvFlagSpecs) {
            form.appendToggle(
                std::string{spec.fieldName},
                tr(spec.key, locale, spec.fallback),
                (currentMask & spec.bit) != 0
            );
        }
    } else {
        for (auto const& spec : kRoleFlagSpecs) {
            form.appendToggle(
                std::string{spec.fieldName},
                tr(spec.key, locale, spec.fallback),
                (currentMask & spec.bit) != 0
            );
        }
    }

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId, landId, tab](
            Player&,
            ll::form::CustomFormResult const& res,
            ll::form::FormCancelReason        reason
        ) {
            if (reason.has_value() || !res.has_value()) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto s = self->mLandService.lock();
            if (!s) {
                return;
            }
            auto const loc = p->getLocaleCode();
            auto const cur = s->getLandInfo(landId);
            if (!cur.has_value()) {
                p->sendMessage(self->describeError(LandOpError::NotFound, loc));
                return;
            }
            if (!self->canManageLand(*p, *cur)) {
                p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                return;
            }

            uint64_t guestFlags  = cur->guestFlags;
            uint64_t allyFlags   = cur->allyFlags;
            uint64_t memberFlags = cur->memberFlags;
            uint64_t envFlags    = cur->envFlags;

            if (tab == FlagTab::Env) {
                uint64_t newMask = cur->envFlags & ~flag::kEnvMask;
                for (auto const& spec : kEnvFlagSpecs) {
                    if (extractBool(res, std::string{spec.fieldName}, (cur->envFlags & spec.bit) != 0)) {
                        newMask |= spec.bit;
                    }
                }
                envFlags = newMask;
            } else {
                uint64_t const oldMask =
                    tab == FlagTab::Guest ? cur->guestFlags
                    : tab == FlagTab::Ally ? cur->allyFlags
                                           : cur->memberFlags;
                uint64_t newMask = oldMask & ~flag::kRoleMask;
                for (auto const& spec : kRoleFlagSpecs) {
                    if (extractBool(res, std::string{spec.fieldName}, (oldMask & spec.bit) != 0)) {
                        newMask |= spec.bit;
                    }
                }
                if (tab == FlagTab::Guest) {
                    guestFlags = newMask;
                } else if (tab == FlagTab::Ally) {
                    allyFlags = newMask;
                } else {
                    memberFlags = newMask;
                }
            }

            auto const err = s->setFlags(landId, guestFlags, allyFlags, memberFlags, envFlags);
            if (err != LandOpError::Ok) {
                p->sendMessage(self->describeError(err, loc));
                return;
            }
            p->sendMessage(self->tr("sks.lands.msg.flags_saved", loc, "权限旗标已保存。"));
            self->openFlagsMenu(*p, landId);
        }
    );
}

void LandForms::openTrustMenu(Player& player, int64_t landId) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const info       = svc->getLandInfo(landId);
    if (!info.has_value()) {
        player.sendMessage(describeError(LandOpError::NotFound, locale));
        return;
    }
    if (!canManageLand(player, *info)) {
        player.sendMessage(describeError(LandOpError::PermissionDenied, locale));
        return;
    }

    auto const trustList = svc->getLandTrustList(landId);

    sks::ui::PagedSimpleForm form{
        "sks.lands.trust",
        fmtArgs(tr("sks.lands.ui.trust.title", locale, "信任管理 - {}"), info->name),
        fmtArgs(tr("sks.lands.ui.trust.content", locale, "已信任对象: {} 个"), std::to_string(trustList.size()))
    };
    form.setPrevLabel(tr("sks.lands.ui.common.prev", locale, "上一页"))
        .setNextLabel(tr("sks.lands.ui.common.next", locale, "下一页"))
        .setBackLabel(tr("sks.lands.ui.common.back", locale, "返回"));

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.addItem(
        tr("sks.lands.ui.trust.add", locale, "+ 添加信任对象"),
        [weakSelf, playerXuid, actorId, landId](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                self->pushNav(playerXuid, landId, kNavTrust);
                self->openAddTrustForm(*p, landId);
            }
        }
    );

    for (auto const& entry : trustList) {
        std::string const targetIdCopy = entry.targetId;
        TrustRole const   roleCopy     = entry.role;
        std::string const label =
            formatOwnerDisplay(entry.targetId) + " [" + roleLabel(entry.role, *this, locale) + "]";
        form.addItem(label, [weakSelf, playerXuid, actorId, landId, targetIdCopy, roleCopy](Player&) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            if (auto* p = resolveOnlinePlayer(playerXuid, actorId); p != nullptr) {
                self->openTrustEntryMenu(*p, landId, targetIdCopy, roleCopy);
            }
        });
    }

    form.sendTo(player);
}

void LandForms::openAddTrustForm(Player& player, int64_t landId) {
    if (!isActive()) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();

    ll::form::CustomForm form{
        sks::ui::formatTitle("sks.lands.trust", tr("sks.lands.ui.trust.add_title", locale, "添加信任对象"))
    };
    form.appendInput(
        "target",
        tr("sks.lands.ui.trust.target", locale, "玩家名 / p:<xuid> / t:<teamId>"),
        "Steve",
        {}
    );
    form.appendDropdown(
        "role",
        tr("sks.lands.ui.trust.role", locale, "信任角色"),
        {
            tr("sks.lands.role.member", locale, "Member (成员)"),
            tr("sks.lands.role.admin", locale, "Admin (管理员，禁删/禁过户)"),
        },
        0
    );

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId, landId](
            Player&,
            ll::form::CustomFormResult const& res,
            ll::form::FormCancelReason        reason
        ) {
            if (reason.has_value() || !res.has_value()) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto s = self->mLandService.lock();
            if (!s) {
                return;
            }
            auto const loc = p->getLocaleCode();
            auto const cur = s->getLandInfo(landId);
            if (!cur.has_value() || !self->canManageLand(*p, *cur)) {
                p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                return;
            }

            std::string const rawTarget = trimAscii(extractString(res, "target"));
            if (rawTarget.empty()) {
                p->sendMessage(self->describeError(LandOpError::InvalidTarget, loc));
                return;
            }

            std::string targetId;
            if (rawTarget.starts_with("p:") || rawTarget.starts_with("t:")) {
                targetId = rawTarget;
            } else if (auto* online = findOnlineByName(rawTarget); online != nullptr) {
                targetId = sks::core::OwnerId::player(online->getXuid());
            } else if (auto xuid = sks::core::identity().resolveXuidByName(rawTarget);
                       xuid.has_value() && !xuid->empty()) {
                targetId = sks::core::OwnerId::player(*xuid);
            } else {
                p->sendMessage(self->describeError(LandOpError::InvalidTarget, loc));
                return;
            }

            TrustRole const role = extractIndex(res, "role") == 1 ? TrustRole::Admin : TrustRole::Member;
            auto const      err  = s->upsertTrust(landId, targetId, role);
            if (err != LandOpError::Ok) {
                p->sendMessage(self->describeError(err, loc));
                return;
            }
            p->sendMessage(
                fmtArgs(self->tr("sks.lands.msg.trust_added", loc, "已更新信任对象: {}"), formatOwnerDisplay(targetId))
            );
            self->openTrustMenu(*p, landId);
        }
    );
}

void LandForms::openTrustEntryMenu(
    Player&            player,
    int64_t            landId,
    std::string const& targetId,
    TrustRole          currentRole
) {
    if (!isActive()) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();
    auto const nextRole   = currentRole == TrustRole::Admin ? TrustRole::Member : TrustRole::Admin;

    ll::form::ModalForm form{
        sks::ui::formatTitle("sks.lands.trust", formatOwnerDisplay(targetId)),
        fmtArgs(
            tr("sks.lands.ui.trust.entry_content", locale, "当前角色: {}\n选择操作："),
            roleLabel(currentRole, *this, locale)
        ),
        fmtArgs(
            tr("sks.lands.ui.trust.toggle_role", locale, "切换为 {}"),
            roleLabel(nextRole, *this, locale)
        ),
        tr("sks.lands.ui.trust.remove", locale, "移除信任")
    };

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId, landId, targetId, nextRole](
            Player&,
            ll::form::ModalFormResult  res,
            ll::form::FormCancelReason reason
        ) {
            if (reason.has_value() || !res.has_value()) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto s = self->mLandService.lock();
            if (!s) {
                return;
            }
            auto const loc = p->getLocaleCode();
            auto const cur = s->getLandInfo(landId);
            if (!cur.has_value() || !self->canManageLand(*p, *cur)) {
                p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                return;
            }

            if (*res == ll::form::ModalFormSelectedButton::Upper) {
                auto const err = s->upsertTrust(landId, targetId, nextRole);
                p->sendMessage(
                    err == LandOpError::Ok
                        ? self->tr("sks.lands.msg.trust_updated", loc, "已更新信任角色。")
                        : self->describeError(err, loc)
                );
            } else {
                auto const err = s->removeTrust(landId, targetId);
                p->sendMessage(
                    err == LandOpError::Ok
                        ? self->tr("sks.lands.msg.trust_removed", loc, "已移除信任对象。")
                        : self->describeError(err, loc)
                );
            }
            self->openTrustMenu(*p, landId);
        }
    );
}

void LandForms::openRenameForm(Player& player, int64_t landId) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }
    auto const info = svc->getLandInfo(landId);
    if (!info.has_value()) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();

    ll::form::CustomForm form{
        sks::ui::formatTitle("sks.lands.detail", tr("sks.lands.ui.rename.title", locale, "重命名领地"))
    };
    form.appendInput(
        "new_name",
        tr("sks.lands.ui.rename.input", locale, "新名称 (1~24 字符)"),
        info->name,
        info->name
    );

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId, landId](
            Player&,
            ll::form::CustomFormResult const& res,
            ll::form::FormCancelReason        reason
        ) {
            if (reason.has_value() || !res.has_value()) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto s = self->mLandService.lock();
            if (!s) {
                return;
            }
            auto const loc = p->getLocaleCode();
            auto const cur = s->getLandInfo(landId);
            if (!cur.has_value() || !self->canManageLand(*p, *cur)) {
                p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                return;
            }
            std::string const newName = trimAscii(extractString(res, "new_name"));
            auto const        err     = s->renameLand(landId, newName);
            if (err != LandOpError::Ok) {
                p->sendMessage(self->describeError(err, loc));
                return;
            }
            p->sendMessage(fmtArgs(self->tr("sks.lands.msg.renamed", loc, "领地已重命名为: {}"), newName));
            self->openLandDetailMenu(*p, landId);
        }
    );
}

void LandForms::openTransferForm(Player& player, int64_t landId) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }
    auto const info = svc->getLandInfo(landId);
    if (!info.has_value()) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();

    ll::form::CustomForm form{
        sks::ui::formatTitle("sks.lands.detail", tr("sks.lands.ui.transfer.title", locale, "过户领地"))
    };
    form.appendInput(
        "target",
        tr("sks.lands.ui.transfer.target", locale, "目标玩家名 / p:<xuid> / t:<teamId> / s:<slug>(OP)"),
        "Steve",
        {}
    );

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId, landId](
            Player&,
            ll::form::CustomFormResult const& res,
            ll::form::FormCancelReason        reason
        ) {
            if (reason.has_value() || !res.has_value()) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto s = self->mLandService.lock();
            if (!s) {
                return;
            }
            auto const loc = p->getLocaleCode();
            auto const cur = s->getLandInfo(landId);
            if (!cur.has_value()) {
                p->sendMessage(self->describeError(LandOpError::NotFound, loc));
                return;
            }
            if (!self->canDeleteOrTransferLand(*p, *cur)) {
                p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                return;
            }

            std::string const raw = trimAscii(extractString(res, "target"));
            if (raw.empty()) {
                p->sendMessage(self->describeError(LandOpError::InvalidTarget, loc));
                return;
            }

            bool const isOp = self->isAdminPlayer(*p);
            if (raw.starts_with("s:")) {
                if (!isOp) {
                    p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                    return;
                }
                auto const err = s->transferLandByOp(landId, raw);
                p->sendMessage(
                    err == LandOpError::Ok
                        ? self->tr("sks.lands.msg.transferred", loc, "领地过户成功。")
                        : self->describeError(err, loc)
                );
                return;
            }

            if (raw.starts_with("t:")) {
                if (isOp) {
                    auto const err = s->transferLandByOp(landId, raw);
                    p->sendMessage(
                        err == LandOpError::Ok
                            ? self->tr("sks.lands.msg.transferred", loc, "领地过户成功。")
                            : self->describeError(err, loc)
                    );
                    return;
                }
                auto const err = s->transferPersonalToTeam(landId, playerXuid, raw, self->getEffectiveQuota(*p, true));
                p->sendMessage(
                    err == LandOpError::Ok
                        ? self->tr("sks.lands.msg.transferred", loc, "领地已过户给团队。")
                        : self->describeError(err, loc)
                );
                return;
            }

            std::string targetXuid;
            if (raw.starts_with("p:")) {
                targetXuid = raw.substr(2);
            } else if (auto* online = findOnlineByName(raw); online != nullptr) {
                targetXuid = online->getXuid();
            } else if (auto xuid = sks::core::identity().resolveXuidByName(raw); xuid.has_value()) {
                targetXuid = *xuid;
            }
            if (targetXuid.empty()) {
                p->sendMessage(self->describeError(LandOpError::InvalidTarget, loc));
                return;
            }

            if (isOp) {
                auto const err = s->transferLandByOp(landId, sks::core::OwnerId::player(targetXuid));
                p->sendMessage(
                    err == LandOpError::Ok
                        ? self->tr("sks.lands.msg.transferred", loc, "领地过户成功。")
                        : self->describeError(err, loc)
                );
                return;
            }

            if (cur->ownerKind == OwnerKind::Team) {
                auto const* targetOnline = findOnlineByXuid(targetXuid);
                auto const  targetQuota =
                    targetOnline != nullptr ? self->getEffectiveQuota(*targetOnline, false)
                                            : self->getEffectiveQuota(*p, false);
                auto const err = s->transferTeamToPersonal(landId, playerXuid, targetXuid, targetQuota);
                p->sendMessage(
                    err == LandOpError::Ok
                        ? self->tr("sks.lands.msg.transferred", loc, "领地已过户给玩家。")
                        : self->describeError(err, loc)
                );
                return;
            }

            auto const req = s->requestPlayerTransfer(landId, playerXuid, targetXuid);
            if (!req || !req.value.has_value()) {
                p->sendMessage(self->describeError(req.error, loc));
                return;
            }
            p->sendMessage(
                self->tr("sks.lands.msg.transfer_requested", loc, "已发送领地过户请求，等待对方确认（60秒内有效）。")
            );
            if (auto* targetPlayer = findOnlineByXuid(targetXuid); targetPlayer != nullptr) {
                self->openTransferConfirmModal(*targetPlayer, *req.value);
            }
        }
    );
}

void LandForms::openDeleteConfirmModal(Player& player, int64_t landId, std::string const& landName) {
    if (!isActive()) {
        return;
    }
    auto const locale     = player.getLocaleCode();
    auto const playerXuid = player.getXuid();
    auto const actorId    = player.getOrCreateUniqueID();

    ll::form::ModalForm form{
        sks::ui::formatTitle("sks.lands.detail", tr("sks.lands.ui.delete.title", locale, "确认删除领地")),
        fmtArgs(
            tr("sks.lands.ui.delete.content", locale, "确定删除领地 [ID:{}] {} 及其全部选区与信任记录？此操作不可撤销！"),
            std::to_string(landId),
            landName
        ),
        tr("sks.lands.ui.delete.confirm", locale, "确认删除"),
        tr("sks.lands.ui.common.cancel", locale, "取消")
    };

    std::weak_ptr<LandForms> weakSelf = weak_from_this();
    form.sendTo(
        player,
        [weakSelf, playerXuid, actorId, landId](
            Player&,
            ll::form::ModalFormResult  res,
            ll::form::FormCancelReason reason
        ) {
            if (reason.has_value() || !res.has_value() || *res != ll::form::ModalFormSelectedButton::Upper) {
                return;
            }
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto* p = resolveOnlinePlayer(playerXuid, actorId);
            if (p == nullptr) {
                return;
            }
            auto s = self->mLandService.lock();
            if (!s) {
                return;
            }
            auto const loc = p->getLocaleCode();
            auto const cur = s->getLandInfo(landId);
            if (!cur.has_value()) {
                p->sendMessage(self->describeError(LandOpError::NotFound, loc));
                return;
            }
            if (!self->canDeleteOrTransferLand(*p, *cur)) {
                p->sendMessage(self->describeError(LandOpError::PermissionDenied, loc));
                return;
            }
            auto const err = s->deleteLand(landId);
            p->sendMessage(
                err == LandOpError::Ok
                    ? self->tr("sks.lands.msg.deleted", loc, "领地已删除。")
                    : self->describeError(err, loc)
            );
        }
    );
}

void LandForms::openTransferConfirmModal(Player& targetPlayer, PendingTransfer const& pending) {
    if (!isActive()) {
        return;
    }
    auto svc = mLandService.lock();
    if (!svc) {
        return;
    }
    auto const info       = svc->getLandInfo(pending.landId);
    auto const locale     = targetPlayer.getLocaleCode();
    auto const targetXuid = targetPlayer.getXuid();
    auto const actorId    = targetPlayer.getOrCreateUniqueID();
    auto const landLabel  = info.has_value() ? formatLandLabel(*info) : ("[ID:" + std::to_string(pending.landId) + "]");
    auto const fromLabel  = formatOwnerDisplay(pending.fromOwnerId);

    ll::form::ModalForm form{
        sks::ui::formatTitle(
            "sks.lands.transfer_confirm",
            tr("sks.lands.ui.transfer_confirm.title", locale, "领地过户确认")
        ),
        fmtArgs(
            tr(
                "sks.lands.ui.transfer_confirm.content",
                locale,
                "玩家 {} 申请将领地 {} 过户给你，是否接受？\n也可使用 /land transfer accept 或 deny 响应。"
            ),
            fromLabel,
            landLabel
        ),
        tr("sks.lands.ui.transfer_confirm.accept", locale, "接受过户"),
        tr("sks.lands.ui.transfer_confirm.deny", locale, "拒绝过户")
    };

    auto const               expectedLandId       = pending.landId;
    auto const               expectedFromOwnerId  = pending.fromOwnerId;
    auto const               expectedLandRevision = pending.landRevision;
    auto const               expectedExpiresAt    = pending.expiresAtMillis;
    std::weak_ptr<LandForms> weakSelf             = weak_from_this();
    form.sendTo(
        targetPlayer,
        [weakSelf, targetXuid, actorId, expectedLandId, expectedFromOwnerId, expectedLandRevision, expectedExpiresAt](
            Player&,
            ll::form::ModalFormResult  res,
            ll::form::FormCancelReason reason
        ) {
            auto self = weakSelf.lock();
            if (!self || !self->isActive()) {
                return;
            }
            auto s = self->mLandService.lock();
            if (!s) {
                return;
            }
            auto* p = resolveOnlinePlayer(targetXuid, actorId);
            auto const live    = s->getPendingTransfer(targetXuid);
            bool const matches = live.has_value() && live->landId == expectedLandId
                              && live->fromOwnerId == expectedFromOwnerId
                              && live->landRevision == expectedLandRevision
                              && live->expiresAtMillis == expectedExpiresAt;
            if (!matches) {
                if (p != nullptr) {
                    p->sendMessage(
                        self->tr("sks.lands.msg.transfer_stale", p->getLocaleCode(), "该过户请求已失效或已被替换。")
                    );
                }
                return;
            }
            // Closing the modal counts as denying/canceling the pending request immediately (§6).
            if (reason.has_value() || !res.has_value() || *res != ll::form::ModalFormSelectedButton::Upper) {
                static_cast<void>(s->denyPendingTransfer(targetXuid));
                if (p != nullptr) {
                    p->sendMessage(self->tr("sks.lands.msg.transfer_denied", p->getLocaleCode(), "已拒绝领地过户请求。"));
                }
                return;
            }
            if (p == nullptr) {
                static_cast<void>(s->denyPendingTransfer(targetXuid));
                return;
            }
            auto const loc = p->getLocaleCode();
            auto const err = s->acceptPendingTransfer(targetXuid, self->getEffectiveQuota(*p, false));
            p->sendMessage(
                err == LandOpError::Ok
                    ? self->tr("sks.lands.msg.transfer_accepted", loc, "已接受领地过户！")
                    : self->describeError(err, loc)
            );
        }
    );
}

} // namespace sks::lands
