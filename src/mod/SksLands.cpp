#include "mod/SksLands.h"

#include "engine/LandService.h"
#include "engine/PermissionCache.h"
#include "engine/ProtectionEngine.h"
#include "event/LandChangedEventEmitter.h"
#include "selector/SelectionManager.h"
#include "sks/core/Core.h"
#include "sks/core/CoreReloadEvent.h"
#include "sks/core/DbService.h"
#include "sks/core/OwnerId.hpp"
#include "sks/core/PlaceholderService.h"
#include "sks/core/UiHubService.h"
#include "sks/lands/LandChangedEvent.h"
#include "storage/LandRepository.h"
#include "ui/LandForms.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerDisconnectEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/Bedrock.h"
#include "ll/api/service/ServiceManager.h"

#include "mc/network/packet/SetTitlePacket.h"
#include "mc/network/packet/SetTitlePacketPayload.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include "fmt/format.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace sks::lands {

namespace {

constexpr std::string_view kModName                    = "SKS-Lands";
constexpr uint64_t         kTransferPurgeIntervalTicks = 100;

void sendActionBar(Player const& player, std::string const& text) {
    SetTitlePacket pkt{SetTitlePacketPayload::TitleType::Actionbar, text, std::nullopt};
    pkt.sendTo(player);
}

[[nodiscard]] std::string trWithFallback(
    LandsConfigManager const& config,
    std::string_view          key,
    std::string_view          locale,
    std::string_view          fallback
) {
    auto val = config.translate(key, locale);
    if (val.empty() || val == key) {
        return std::string{fallback};
    }
    return val;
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

struct PlayerBlockLocation {
    int32_t dimId = 0;
    int32_t x     = 0;
    int32_t y     = 0;
    int32_t z     = 0;
};

[[nodiscard]] Player* findOnlinePlayer(std::string_view playerXuid) {
    if (playerXuid.empty()) {
        return nullptr;
    }
    auto level = ll::service::getLevel();
    if (!level) {
        return nullptr;
    }
    auto* player = level->findPlayer([playerXuid](Player const& candidate) {
        return !candidate.isSimulated() && candidate.getXuid() == playerXuid;
    });
    return player;
}

[[nodiscard]] std::optional<PlayerBlockLocation> getPlayerBlockLocation(std::string_view playerXuid) {
    auto* player = findOnlinePlayer(playerXuid);
    if (player == nullptr) {
        return std::nullopt;
    }
    auto const pos = player->getFeetPos();
    return PlayerBlockLocation{
        .dimId = static_cast<int32_t>(player->getDimensionId()),
        .x     = static_cast<int32_t>(std::floor(pos.x)),
        .y     = static_cast<int32_t>(std::floor(pos.y)),
        .z     = static_cast<int32_t>(std::floor(pos.z)),
    };
}

} // namespace

SksLands& SksLands::getInstance() {
    static SksLands instance;
    return instance;
}

SksLands::SksLands() : mSelf(*ll::mod::NativeMod::current()) {}

SksLands::~SksLands() = default;

void SksLands::registerPlaceholders() {
    auto&                      papi    = sks::core::placeholder();
    std::weak_ptr<LandService> weakSvc = mLandService;

    static_cast<void>(papi.registerPlaceholder(
        kModName,
        "sks_land_name",
        [weakSvc](std::string_view playerXuid, std::string_view) -> std::optional<std::string> {
            auto svc = weakSvc.lock();
            if (!svc) {
                return std::nullopt;
            }
            auto const loc = getPlayerBlockLocation(playerXuid);
            if (!loc.has_value()) {
                return std::nullopt;
            }
            return svc->getLandNameAt(loc->dimId, loc->x, loc->y, loc->z);
        }
    ));

    static_cast<void>(papi.registerPlaceholder(
        kModName,
        "sks_land_owner",
        [weakSvc](std::string_view playerXuid, std::string_view) -> std::optional<std::string> {
            auto svc = weakSvc.lock();
            if (!svc) {
                return std::nullopt;
            }
            auto const loc = getPlayerBlockLocation(playerXuid);
            if (!loc.has_value()) {
                return std::nullopt;
            }
            return svc->getOwnerIdAt(loc->dimId, loc->x, loc->y, loc->z);
        }
    ));

    static_cast<void>(papi.registerPlaceholder(
        kModName,
        "sks_lands_count",
        [weakSvc](std::string_view playerXuid, std::string_view) -> std::optional<std::string> {
            if (playerXuid.empty()) {
                return std::nullopt;
            }
            auto svc = weakSvc.lock();
            if (!svc) {
                return std::nullopt;
            }
            auto const ownerId = sks::core::OwnerId::player(playerXuid);
            return std::to_string(svc->getLandCountByOwner(ownerId));
        }
    ));
}

void SksLands::handleTeamDisbanded(std::string_view teamId, std::string_view ownerXuid) {
    if (!mLandService || !teamId.starts_with("t:") || ownerXuid.empty()) {
        return;
    }

    auto&             logger = getSelf().getLogger();
    std::string const mode   = mConfig.get().team.onTeamDisband;
    if (mode == "unclaim") {
        auto const res = mLandService->deleteLandsByOwner(teamId);
        if (res && res.value.has_value()) {
            logger.info("Unclaimed {} land(s) from disbanded team '{}'.", *res.value, teamId);
        } else {
            logger.warn("Failed to unclaim lands from disbanded team '{}'.", teamId);
        }
        return;
    }

    auto const res = mLandService->transferTeamLandsOnDisband(teamId, ownerXuid);
    if (res && res.value.has_value()) {
        size_t renamedCount = 0;
        for (auto const& item : *res.value) {
            if (item.renamed) {
                ++renamedCount;
            }
        }
        logger.info(
            "Transferred {} land(s) from disbanded team '{}' to owner '{}' ({} renamed).",
            res.value->size(),
            teamId,
            ownerXuid,
            renamedCount
        );
    } else {
        logger.warn("Failed to transfer lands from disbanded team '{}' to owner '{}'.", teamId, ownerXuid);
    }
}

void SksLands::wireBridgesAndCache() {
    auto& logger = getSelf().getLogger();

    mRankBridge.subscribe({
        .onInvalidate = [this](std::string_view playerXuid) {
            if (!mPermCache) {
                return;
            }
            if (playerXuid.empty()) {
                mPermCache->bumpRankEpoch();
            } else {
                mPermCache->invalidatePlayer(playerXuid);
            }
        },
        .getDefaults = [this]() { return mConfig.get().defaults; },
    });
    if (!RankBridge::isApiHeaderAvailable()) {
        logger.info("sks-ranks-api header not present; running with local LandsConfig defaults.");
    }

    mTeamBridge.subscribe({
        .onInvalidate = [this](std::string_view playerXuid) {
            if (!mPermCache) {
                return;
            }
            if (playerXuid.empty()) {
                mPermCache->bumpTeamEpoch();
            } else {
                mPermCache->invalidatePlayer(playerXuid);
            }
        },
        .onTeamDisbanded = [this](std::string_view teamId, std::string_view ownerXuid) {
            handleTeamDisbanded(teamId, ownerXuid);
        },
    });
    if (!TeamBridge::isApiHeaderAvailable()) {
        logger.info("sks-teams-api header not present; team ownership integration disabled.");
    }

    if (auto const orphanIds = mLandService->getOrphanTeamLandIds(); !orphanIds.empty() && !mTeamBridge.isConnected()) {
        logger.warn(
            "Detected {} team-owned land(s) ('t:...') while SKS-Teams is unavailable. "
            "OP may run '/land orphan purge' or '/land transfer <id> <target>'.",
            orphanIds.size()
        );
    }

    mPermCache->setDeps({
        .isAdmin = [this](std::string_view playerXuid) -> bool {
            if (auto* player = findOnlinePlayer(playerXuid); player != nullptr && player->isOperator()) {
                return true;
            }
            return mRankBridge.isAdmin(playerXuid);
        },
        .getPlayerTeamId = [this](std::string_view playerXuid) { return mTeamBridge.getPlayerTeamId(playerXuid); },
        .getTeamMemberRole =
            [this](std::string_view teamId, std::string_view playerXuid) {
                return mTeamBridge.getMemberRole(teamId, playerXuid);
            },
        .isAlly = [this](std::string_view teamIdA, std::string_view teamIdB) {
            return mTeamBridge.isAlly(teamIdA, teamIdB);
        },
    });

    mLandService->setTeamRoleQueryFn([this](std::string_view teamId, std::string_view playerXuid) {
        return mTeamBridge.getMemberRole(teamId, playerXuid);
    });
    mLandService->setPlayerTeamIdQueryFn(
        [this](std::string_view playerXuid) { return mTeamBridge.getPlayerTeamId(playerXuid); }
    );
    mLandService->setIsPlayerOnlineFn(
        [](std::string_view playerXuid) { return findOnlinePlayer(playerXuid) != nullptr; }
    );

    std::weak_ptr<LandService> weakSvc   = mLandService;
    PermissionCache*           cachePtr  = mPermCache.get();
    mLandService->setPermissionCheckFn(
        [weakSvc, cachePtr](
            std::string_view playerXuid,
            int32_t          dimId,
            int32_t          x,
            int32_t          y,
            int32_t          z,
            uint64_t         flagBit
        ) -> bool {
            auto svc = weakSvc.lock();
            if (!svc || cachePtr == nullptr) {
                return false;
            }
            return cachePtr->hasFlagAt(*svc, playerXuid, dimId, x, y, z, flagBit);
        }
    );
}

void SksLands::handlePlayerDisconnect(std::string_view playerXuid) {
    if (playerXuid.empty()) {
        return;
    }
    // Clean up all 5 per-player states:
    // 1) SelectionManager selection (pos1/pos2) + 2) SelectionManager active particle preview
    if (mSelectionManager) {
        mSelectionManager->clearPlayer(playerXuid);
    }
    // 3) Pending transfers involving the player
    if (mLandService) {
        mLandService->cancelPendingTransfersForPlayer(playerXuid);
    }
    // 4) Permission cache entries
    if (mPermCache) {
        mPermCache->invalidatePlayer(playerXuid);
    }
    // 5) ProtectionEngine deny feedback cooldown
    if (mProtectionEngine) {
        mProtectionEngine->handlePlayerDisconnect(playerXuid);
    }
    // 6) ActionBar last-shown land state
    if (auto it = mPlayerLastLand.find(playerXuid); it != mPlayerLastLand.end()) {
        mPlayerLastLand.erase(it);
    }
}

void SksLands::pollActionBars() {
    if (!mLandService) {
        return;
    }
    auto const cfg = mConfig.get();
    if (!cfg.notify.enableActionBar) {
        if (!mPlayerLastLand.empty()) {
            mPlayerLastLand.clear();
        }
        return;
    }
    auto level = ll::service::getLevel();
    if (!level) {
        return;
    }

    level->forEachPlayer([this](Player& player) -> bool {
        if (player.isSimulated()) {
            return true;
        }
        auto const xuid = player.getXuid();
        if (xuid.empty()) {
            return true;
        }

        auto const    feetPos = player.getFeetPos();
        int32_t const dimId   = static_cast<int32_t>(player.getDimensionId());
        int32_t const bx      = static_cast<int32_t>(std::floor(feetPos.x));
        int32_t const by      = static_cast<int32_t>(std::floor(feetPos.y));
        int32_t const bz      = static_cast<int32_t>(std::floor(feetPos.z));

        auto const    currOpt  = mLandService->getLandAt(dimId, bx, by, bz);
        int64_t const currId   = currOpt.has_value() ? currOpt->id : 0;
        std::string   currName = currOpt.has_value() ? currOpt->name : std::string{};

        auto const it      = mPlayerLastLand.find(xuid);
        bool const hadPrev = it != mPlayerLastLand.end();
        int64_t    prevId  = hadPrev ? it->second.landId : 0;

        if (!hadPrev) {
            mPlayerLastLand[xuid] = LastLandState{.landId = currId, .landName = currName};
            if (currId != 0) {
                auto const locale = player.getLocaleCode();
                auto const msg    = fmt1(
                    trWithFallback(mConfig, "sks.lands.actionbar.enter", locale, "进入领地: {}"),
                    currName
                );
                sendActionBar(player, msg);
            }
            return true;
        }

        if (prevId == currId) {
            if (it->second.landName != currName) {
                // Land was renamed while standing inside; refresh stored name quietly.
                it->second.landName = currName;
            }
            return true;
        }

        std::string const prevName = it->second.landName;
        it->second.landId          = currId;
        it->second.landName        = currName;

        auto const locale = player.getLocaleCode();
        if (prevId != 0 && currId != 0) {
            // Merge nested or adjacent transitions into a single ActionBar update.
            auto const msg = fmt2(
                trWithFallback(mConfig, "sks.lands.actionbar.switch", locale, "离开 {}，进入 {}"),
                prevName,
                currName
            );
            sendActionBar(player, msg);
        } else if (currId != 0) {
            auto const msg = fmt1(
                trWithFallback(mConfig, "sks.lands.actionbar.enter", locale, "进入领地: {}"),
                currName
            );
            sendActionBar(player, msg);
        } else if (prevId != 0) {
            auto const msg = fmt1(
                trWithFallback(mConfig, "sks.lands.actionbar.leave", locale, "离开领地: {}"),
                prevName
            );
            sendActionBar(player, msg);
        }
        return true;
    });
}

bool SksLands::load() {
    auto& logger = getSelf().getLogger();
    logger.debug("Loading...");

    auto const configPath = getSelf().getConfigDir() / "config.json";
    if (!mConfig.load(configPath, logger)) {
        logger.error("Failed to initialize SKS-Lands configuration.");
        return false;
    }

    if (!mConfig.loadLang(getSelf().getLangDir(), logger)) {
        logger.warn("Failed to load SKS-Lands language files during load().");
    }
    registerLandChangedEventEmitter();
    return true;
}

bool SksLands::enable() {
    auto& logger = getSelf().getLogger();
    logger.debug("Enabling...");

    mRepo = std::make_unique<LandRepository>(logger);
    if (auto res = mRepo->migrate(); !res) {
        logger.error("Failed to run SKS-Lands DB migration: {}", res.error().message());
        mRepo.reset();
        return false;
    }
    if (auto res = mRepo->initIdGenerators(); !res) {
        logger.error("Failed to initialize SKS-Lands ID generators: {}", res.error().message());
        mRepo.reset();
        return false;
    }

    mLandService = std::make_shared<LandService>(*mRepo, logger, mConfig.get());
    if (auto res = mLandService->loadFromRepository(); !res) {
        logger.error("Failed to load lands from repository: {}", res.error().message());
        mLandService.reset();
        mRepo.reset();
        return false;
    }

    mPermCache = std::make_unique<PermissionCache>();
    wireBridgesAndCache();

    mProtectionEngine = std::make_unique<ProtectionEngine>(mLandService, mConfig, logger);
    mProtectionEngine->syncConfig(mConfig.get().protections);

    mSelectionManager = std::make_shared<SelectionManager>(*mLandService, mConfig);
    mLandForms =
        std::make_shared<LandForms>(mLandService, mSelectionManager, mConfig, mRankBridge, mTeamBridge);

    auto& bus           = ll::event::EventBus::getInstance();
    mCoreReloadListener = bus.emplaceListener<sks::core::CoreReloadEvent>([this, &logger](sks::core::CoreReloadEvent&) {
        auto const configPath = getSelf().getConfigDir() / "config.json";
        bool const cfgOk      = mConfig.reload(configPath, logger);
        bool const langOk     = mConfig.loadLang(getSelf().getLangDir(), logger);
        if (cfgOk && mLandService) {
            mLandService->updateConfig(mConfig.get());
        }
        if (cfgOk && mProtectionEngine) {
            mProtectionEngine->syncConfig(mConfig.get().protections);
        }
        if (mPermCache) {
            mPermCache->invalidateAll();
        }
        if (!mConfig.get().notify.enableActionBar) {
            mPlayerLastLand.clear();
        }
        if (mLandForms) {
            mLandForms->registerHubEntry();
        }
        if (cfgOk && langOk) {
            logger.info("Reloaded SKS-Lands configuration and language files.");
        } else {
            logger.warn("Reloaded SKS-Lands with issues: configOk={}, langOk={}.", cfgOk, langOk);
        }
    });

    mPlayerDisconnectListener =
        bus.emplaceListener<ll::event::PlayerDisconnectEvent>([this](ll::event::PlayerDisconnectEvent& ev) {
            handlePlayerDisconnect(ev.self().getXuid());
        });

    mLandChangedListener = bus.emplaceListener<LandChangedEvent>([this](LandChangedEvent const& ev) {
        if (ev.action() == LandChangeAction::Deleted) {
            if (mPermCache) {
                mPermCache->invalidateLand(ev.landId());
            }
            if (mSelectionManager) {
                mSelectionManager->stopPreviewsForLand(ev.landId());
            }
        }
    });

    mTickCounter  = 0;
    mTickListener = bus.emplaceListener<ll::event::ServerLevelTickEvent>([this](ll::event::ServerLevelTickEvent&) {
        ++mTickCounter;
        if (mSelectionManager) {
            mSelectionManager->tickPreviews(mTickCounter);
        }
        auto const pollTicks = static_cast<uint64_t>(std::max(1, mConfig.get().notify.movePollTicks));
        if ((mTickCounter % pollTicks) == 0) {
            pollActionBars();
        }
        if (mLandService && (mTickCounter % kTransferPurgeIntervalTicks) == 0) {
            mLandService->purgeExpiredPendingTransfers();
        }
    });

    if (!ll::service::ServiceManager::getInstance().registerService(mLandService)) {
        logger.warn("Failed to register ILandService with ServiceManager.");
    }

    registerPlaceholders();
    mLandForms->registerHubEntry();
    mLandCommand.registerCommands({
        .landService      = mLandService,
        .selectionManager = mSelectionManager,
        .landForms        = mLandForms,
        .config           = &mConfig,
        .rankBridge       = &mRankBridge,
        .teamBridge       = &mTeamBridge,
    });
    return true;
}

bool SksLands::disable() {
    getSelf().getLogger().debug("Disabling...");

    // 1. Deactivate /land command handlers, unregister PAPI placeholders & /sks UI Hub entries.
    mLandCommand.unregister();
    sks::core::placeholder().unregisterByOwner(kModName);
    sks::core::uiHub().unregisterByOwner(kModName);

    // 2. Unregister ILandService from ServiceManager.
    ll::service::ServiceManager::getInstance().unregisterService(getSelf());

    // 3. Remove EventBus listeners in reverse registration order.
    auto& bus = ll::event::EventBus::getInstance();
    if (mTickListener) {
        bus.removeListener(mTickListener);
        mTickListener.reset();
    }
    if (mLandChangedListener) {
        bus.removeListener(mLandChangedListener);
        mLandChangedListener.reset();
    }
    if (mPlayerDisconnectListener) {
        bus.removeListener(mPlayerDisconnectListener);
        mPlayerDisconnectListener.reset();
    }
    if (mCoreReloadListener) {
        bus.removeListener(mCoreReloadListener);
        mCoreReloadListener.reset();
    }

    // 4. Shut down ProtectionEngine (unhooks all mounted hooks & removes EventBus listeners).
    if (mProtectionEngine) {
        mProtectionEngine->shutdown();
        mProtectionEngine.reset();
    }

    // 5. Shut down LandForms, clear SelectionManager & ActionBar state.
    if (mLandForms) {
        mLandForms->shutdown();
        mLandForms.reset();
    }
    if (mSelectionManager) {
        mSelectionManager->clearAll();
        mSelectionManager.reset();
    }
    mPlayerLastLand.clear();
    mTickCounter = 0;

    // 5. Detach DI callbacks before tearing down bridges & PermissionCache.
    if (mLandService) {
        mLandService->setPermissionCheckFn({});
        mLandService->setIsPlayerOnlineFn({});
        mLandService->setPlayerTeamIdQueryFn({});
        mLandService->setTeamRoleQueryFn({});
    }

    // 6. Unsubscribe soft-dependency bridges.
    mTeamBridge.unsubscribe();
    mRankBridge.unsubscribe();

    // 7. Clear & destroy PermissionCache.
    if (mPermCache) {
        mPermCache->clearDeps();
        mPermCache.reset();
    }

    // 8. Cancel pending DB callbacks.
    sks::core::db().cancelByOwner(kModName);
    if (mRepo) {
        mRepo->cancelPendingCallbacks();
    }

    // 9. Clear in-memory state and release service & repository.
    if (mLandService) {
        mLandService->clear();
        mLandService.reset();
    }
    mRepo.reset();

    return true;
}

} // namespace sks::lands

LL_REGISTER_MOD(sks::lands::SksLands, sks::lands::SksLands::getInstance());
