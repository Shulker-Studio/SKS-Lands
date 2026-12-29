#pragma once

#include "engine/LandService.h"

#include "ll/api/event/ListenerBase.h"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#if __has_include("sks/teams/ITeamService.h")
#define SKS_LANDS_HAS_TEAMS_API 1
namespace sks::teams {
class ITeamService;
}
#else
#define SKS_LANDS_HAS_TEAMS_API 0
#endif

namespace sks::lands {

struct TeamBridgeCallbacks {
    // Empty playerXuid means invalidate all cached entries (epoch bump).
    std::function<void(std::string_view playerXuid)> onInvalidate;
    // Invoked only when TeamChangedEvent::Disbanded has teamId starting with "t:" AND non-empty owner xuid.
    std::function<void(std::string_view teamId, std::string_view ownerXuid)> onTeamDisbanded;
};

class TeamBridge {
public:
    TeamBridge()  = default;
    ~TeamBridge() = default;

    TeamBridge(TeamBridge const&)            = delete;
    TeamBridge(TeamBridge&&)                 = delete;
    TeamBridge& operator=(TeamBridge const&) = delete;
    TeamBridge& operator=(TeamBridge&&)      = delete;

    void subscribe(TeamBridgeCallbacks callbacks);
    void unsubscribe();

    [[nodiscard]] static constexpr bool isApiHeaderAvailable() noexcept { return SKS_LANDS_HAS_TEAMS_API != 0; }
    [[nodiscard]] bool                  isConnected() const;

    // Returns the already-prefixed active team ID ("t:<id>" or "p:<xuid>") or std::nullopt if absent/disconnected.
    // Callers MUST NOT wrap this result with OwnerId::team(...).
    [[nodiscard]] std::optional<std::string> getPlayerTeamId(std::string_view playerXuid) const;

    // teamId must be the full prefixed ID ("p:..." / "t:..." / "s:...").
    [[nodiscard]] std::optional<std::string> getTeamOwner(std::string_view teamId) const;

    // teamId must be the full prefixed ID ("p:..." / "t:..." / "s:...").
    // Filters out TeamRole::Invited: returns std::nullopt unless *role >= TeamRole::Member.
    [[nodiscard]] std::optional<LandTeamRole> getMemberRole(std::string_view teamId, std::string_view xuid) const;

    // teamIdA and teamIdB must be full prefixed IDs.
    [[nodiscard]] bool isAlly(std::string_view teamIdA, std::string_view teamIdB) const;

private:
#if SKS_LANDS_HAS_TEAMS_API
    mutable std::mutex                        mMutex;
    TeamBridgeCallbacks                       mCallbacks;
    std::shared_ptr<sks::teams::ITeamService> mTeamService;
    ll::event::ListenerPtr                    mSubscription;
    ll::event::ListenerPtr                    mTeamChangedListener;
#endif
};

} // namespace sks::lands
