#pragma once

#include "config/LandsConfig.h"
#include "engine/LandService.h"

#include "ll/api/event/ListenerBase.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string_view>

#if __has_include("sks/ranks/IRankService.h")
#define SKS_LANDS_HAS_RANKS_API 1
namespace sks::ranks {
class IRankService;
}
#else
#define SKS_LANDS_HAS_RANKS_API 0
#endif

namespace sks::lands {

inline constexpr std::string_view kNodeCommandLand = "sks.lands.command.land";
inline constexpr std::string_view kNodeAdmin       = "sks.lands.admin";
inline constexpr std::string_view kNodeMaxLands    = "sks.lands.max_lands";
inline constexpr std::string_view kNodeMaxAreas    = "sks.lands.max_areas";
inline constexpr std::string_view kNodeMaxBlocks   = "sks.lands.max_blocks";
inline constexpr std::string_view kNodeMaxAreaSide = "sks.lands.max_area_side";

struct RankBridgeCallbacks {
    // Empty playerXuid means invalidate all cached entries (epoch bump).
    std::function<void(std::string_view playerXuid)> onInvalidate;
    // Called on connect/reload to obtain current DefaultsConfig values for registerKnownNode.
    std::function<DefaultsConfig()> getDefaults;
};

class RankBridge {
public:
    RankBridge()  = default;
    ~RankBridge() = default;

    RankBridge(RankBridge const&)            = delete;
    RankBridge(RankBridge&&)                 = delete;
    RankBridge& operator=(RankBridge const&) = delete;
    RankBridge& operator=(RankBridge&&)      = delete;

    void subscribe(RankBridgeCallbacks callbacks);
    void unsubscribe();

    [[nodiscard]] static constexpr bool isApiHeaderAvailable() noexcept { return SKS_LANDS_HAS_RANKS_API != 0; }
    [[nodiscard]] bool                  isConnected() const;

    [[nodiscard]] bool      canUseLandCommand(std::string_view xuid) const;
    [[nodiscard]] bool      isAdmin(std::string_view xuid) const;
    [[nodiscard]] LandQuota getQuota(std::string_view xuid, DefaultsConfig const& defaults, bool isOp) const;

private:
#if SKS_LANDS_HAS_RANKS_API
    mutable std::mutex                        mMutex;
    RankBridgeCallbacks                       mCallbacks;
    std::shared_ptr<sks::ranks::IRankService> mRankService;
    ll::event::ListenerPtr                    mSubscription;
    ll::event::ListenerPtr                    mRankChangedListener;
#endif
};

} // namespace sks::lands
