#pragma once

#include "bridge/RankBridge.h"
#include "bridge/TeamBridge.h"
#include "command/LandCommand.h"
#include "config/LandsConfig.h"
#include "model/LandModels.h"

#include "ll/api/event/ListenerBase.h"
#include "ll/api/mod/NativeMod.h"

#include <parallel_hashmap/phmap.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace sks::lands {

class LandForms;
class LandRepository;
class LandService;
class PermissionCache;
class ProtectionEngine;
class SelectionManager;

class SksLands {
public:
    static SksLands& getInstance();

    SksLands();
    ~SksLands();

    SksLands(SksLands const&)            = delete;
    SksLands(SksLands&&)                 = delete;
    SksLands& operator=(SksLands const&) = delete;
    SksLands& operator=(SksLands&&)      = delete;

    [[nodiscard]] ll::mod::NativeMod&          getSelf() const { return mSelf; }
    [[nodiscard]] LandsConfigManager&          config() { return mConfig; }
    [[nodiscard]] LandsConfigManager const&    config() const { return mConfig; }
    [[nodiscard]] std::shared_ptr<LandService> landService() const { return mLandService; }
    [[nodiscard]] RankBridge&                  rankBridge() { return mRankBridge; }
    [[nodiscard]] RankBridge const&            rankBridge() const { return mRankBridge; }
    [[nodiscard]] TeamBridge&                  teamBridge() { return mTeamBridge; }
    [[nodiscard]] TeamBridge const&                teamBridge() const { return mTeamBridge; }
    [[nodiscard]] PermissionCache*                 permissionCache() const { return mPermCache.get(); }
    [[nodiscard]] ProtectionEngine*                protectionEngine() const { return mProtectionEngine.get(); }
    [[nodiscard]] std::shared_ptr<SelectionManager> selectionManager() const { return mSelectionManager; }
    [[nodiscard]] std::shared_ptr<LandForms>       landForms() const { return mLandForms; }

    /// @return True if the mod is loaded successfully.
    bool load();

    /// @return True if the mod is enabled successfully.
    bool enable();

    /// @return True if the mod is disabled successfully.
    bool disable();

private:
    struct LastLandState {
        int64_t     landId = 0;
        std::string landName;
    };

    using LastLandMap = phmap::flat_hash_map<std::string, LastLandState, StringHash, std::equal_to<>>;

    void registerPlaceholders();
    void wireBridgesAndCache();
    void handleTeamDisbanded(std::string_view teamId, std::string_view ownerXuid);
    void handlePlayerDisconnect(std::string_view playerXuid);
    void pollActionBars();

    ll::mod::NativeMod&               mSelf;
    LandsConfigManager                mConfig;
    std::unique_ptr<LandRepository>   mRepo;
    std::shared_ptr<LandService>      mLandService;
    std::shared_ptr<SelectionManager> mSelectionManager;
    std::shared_ptr<LandForms>        mLandForms;
    std::unique_ptr<PermissionCache>  mPermCache;
    std::unique_ptr<ProtectionEngine> mProtectionEngine;
    LandCommand                       mLandCommand;
    RankBridge                        mRankBridge;
    TeamBridge                        mTeamBridge;
    LastLandMap                       mPlayerLastLand;
    uint64_t                          mTickCounter = 0;
    ll::event::ListenerPtr            mCoreReloadListener;
    ll::event::ListenerPtr            mPlayerDisconnectListener;
    ll::event::ListenerPtr            mLandChangedListener;
    ll::event::ListenerPtr            mTickListener;
};

} // namespace sks::lands
