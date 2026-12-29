#pragma once

#include "bridge/RankBridge.h"
#include "bridge/TeamBridge.h"
#include "config/LandsConfig.h"

#include "ll/api/event/ListenerBase.h"
#include "ll/api/mod/NativeMod.h"

#include <memory>

namespace sks::lands {

class LandRepository;
class LandService;
class PermissionCache;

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
    [[nodiscard]] TeamBridge const&            teamBridge() const { return mTeamBridge; }
    [[nodiscard]] PermissionCache*             permissionCache() const { return mPermCache.get(); }

    /// @return True if the mod is loaded successfully.
    bool load();

    /// @return True if the mod is enabled successfully.
    bool enable();

    /// @return True if the mod is disabled successfully.
    bool disable();

private:
    void registerPlaceholders();
    void wireBridgesAndCache();
    void handleTeamDisbanded(std::string_view teamId, std::string_view ownerXuid);

    ll::mod::NativeMod&              mSelf;
    LandsConfigManager               mConfig;
    std::unique_ptr<LandRepository>  mRepo;
    std::shared_ptr<LandService>     mLandService;
    std::unique_ptr<PermissionCache> mPermCache;
    RankBridge                       mRankBridge;
    TeamBridge                       mTeamBridge;
    ll::event::ListenerPtr           mCoreReloadListener;
    ll::event::ListenerPtr           mPlayerDisconnectListener;
    ll::event::ListenerPtr           mLandChangedListener;
};

} // namespace sks::lands
