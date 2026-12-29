#include "bridge/TeamBridge.h"

#if SKS_LANDS_HAS_TEAMS_API
#include "sks/teams/ITeamService.h"
#include "sks/teams/TeamChangedEvent.h"
#include "sks/teams/TeamTypes.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/service/ServiceManager.h"
#endif

#include <cstdint>

namespace sks::lands {

#if SKS_LANDS_HAS_TEAMS_API
static_assert(static_cast<int32_t>(LandTeamRole::Invited) == static_cast<int32_t>(sks::teams::TeamRole::Invited));
static_assert(static_cast<int32_t>(LandTeamRole::Member) == static_cast<int32_t>(sks::teams::TeamRole::Member));
static_assert(static_cast<int32_t>(LandTeamRole::Officer) == static_cast<int32_t>(sks::teams::TeamRole::Officer));
static_assert(static_cast<int32_t>(LandTeamRole::Owner) == static_cast<int32_t>(sks::teams::TeamRole::Owner));
#endif

void TeamBridge::subscribe(TeamBridgeCallbacks callbacks) {
#if SKS_LANDS_HAS_TEAMS_API
    try {
        {
            std::lock_guard lock{mMutex};
            mCallbacks = std::move(callbacks);
        }

        auto serviceListener = ll::service::ServiceManager::getInstance().subscribeService<sks::teams::ITeamService>(
            [this](std::shared_ptr<sks::teams::ITeamService> const& service) {
                std::shared_ptr<sks::teams::ITeamService> oldService;
                std::function<void(std::string_view)>     onInvalidate;
                {
                    std::lock_guard lock{mMutex};
                    oldService   = std::move(mTeamService);
                    mTeamService = service;
                    onInvalidate = mCallbacks.onInvalidate;
                }
                oldService.reset();
                if (onInvalidate) {
                    try {
                        onInvalidate({});
                    } catch (...) {}
                }
            }
        );

        auto teamListener = ll::event::EventBus::getInstance().emplaceListener<sks::teams::TeamChangedEvent>(
            [this](sks::teams::TeamChangedEvent const& ev) {
                std::function<void(std::string_view)>                   onInvalidate;
                std::function<void(std::string_view, std::string_view)> onTeamDisbanded;
                {
                    std::lock_guard lock{mMutex};
                    onInvalidate    = mCallbacks.onInvalidate;
                    onTeamDisbanded = mCallbacks.onTeamDisbanded;
                }

                bool const globalInvalidation = ev.action() == sks::teams::TeamChangeAction::Disbanded
                                             || ev.action() == sks::teams::TeamChangeAction::AllyAdded
                                             || ev.action() == sks::teams::TeamChangeAction::AllyRemoved
                                             || ev.xuid().empty();
                if (onInvalidate) {
                    try {
                        if (globalInvalidation) {
                            onInvalidate({});
                        } else {
                            onInvalidate(ev.xuid());
                        }
                    } catch (...) {}
                }

                if (ev.action() == sks::teams::TeamChangeAction::Disbanded && onTeamDisbanded) {
                    if (ev.teamId().starts_with("t:") && !ev.xuid().empty()) {
                        try {
                            onTeamDisbanded(ev.teamId(), ev.xuid());
                        } catch (...) {}
                    }
                }
            }
        );

        std::lock_guard lock{mMutex};
        mSubscription        = std::move(serviceListener);
        mTeamChangedListener = std::move(teamListener);
    } catch (...) {}
#else
    static_cast<void>(callbacks);
#endif
}

void TeamBridge::unsubscribe() {
#if SKS_LANDS_HAS_TEAMS_API
    ll::event::ListenerPtr                    serviceListener;
    ll::event::ListenerPtr                    teamListener;
    std::shared_ptr<sks::teams::ITeamService> oldService;
    TeamBridgeCallbacks                       oldCallbacks;
    {
        std::lock_guard lock{mMutex};
        serviceListener = std::move(mSubscription);
        teamListener    = std::move(mTeamChangedListener);
        oldService      = std::move(mTeamService);
        oldCallbacks    = std::move(mCallbacks);
    }
    if (teamListener) {
        try {
            ll::event::EventBus::getInstance().removeListener(teamListener);
        } catch (...) {}
    }
    if (serviceListener) {
        try {
            ll::event::EventBus::getInstance().removeListener(serviceListener);
        } catch (...) {}
    }
    oldService.reset();
    oldCallbacks = {};
#endif
}

bool TeamBridge::isConnected() const {
#if SKS_LANDS_HAS_TEAMS_API
    std::lock_guard lock{mMutex};
    return mTeamService != nullptr;
#else
    return false;
#endif
}

std::optional<std::string> TeamBridge::getPlayerTeamId(std::string_view playerXuid) const {
#if SKS_LANDS_HAS_TEAMS_API
    if (playerXuid.empty()) {
        return std::nullopt;
    }
    std::shared_ptr<sks::teams::ITeamService> svc;
    {
        std::lock_guard lock{mMutex};
        svc = mTeamService;
    }
    if (!svc) {
        return std::nullopt;
    }
    try {
        std::string teamId = svc->getPlayerTeamId(playerXuid);
        if (teamId.empty()) {
            return std::nullopt;
        }
        return teamId;
    } catch (...) {
        return std::nullopt;
    }
#else
    static_cast<void>(playerXuid);
    return std::nullopt;
#endif
}

std::optional<std::string> TeamBridge::getTeamOwner(std::string_view teamId) const {
#if SKS_LANDS_HAS_TEAMS_API
    if (teamId.empty()) {
        return std::nullopt;
    }
    std::shared_ptr<sks::teams::ITeamService> svc;
    {
        std::lock_guard lock{mMutex};
        svc = mTeamService;
    }
    if (!svc) {
        return std::nullopt;
    }
    try {
        auto owner = svc->getTeamOwner(teamId);
        if (!owner.has_value() || owner->empty()) {
            return std::nullopt;
        }
        return owner;
    } catch (...) {
        return std::nullopt;
    }
#else
    static_cast<void>(teamId);
    return std::nullopt;
#endif
}

std::optional<LandTeamRole> TeamBridge::getMemberRole(std::string_view teamId, std::string_view xuid) const {
#if SKS_LANDS_HAS_TEAMS_API
    if (teamId.empty() || xuid.empty()) {
        return std::nullopt;
    }
    std::shared_ptr<sks::teams::ITeamService> svc;
    {
        std::lock_guard lock{mMutex};
        svc = mTeamService;
    }
    if (!svc) {
        return std::nullopt;
    }
    try {
        auto const role = svc->getMemberRole(teamId, xuid);
        if (!role.has_value() || *role < sks::teams::TeamRole::Member) {
            return std::nullopt;
        }
        return static_cast<LandTeamRole>(*role);
    } catch (...) {
        return std::nullopt;
    }
#else
    static_cast<void>(teamId);
    static_cast<void>(xuid);
    return std::nullopt;
#endif
}

bool TeamBridge::isAlly(std::string_view teamIdA, std::string_view teamIdB) const {
#if SKS_LANDS_HAS_TEAMS_API
    if (teamIdA.empty() || teamIdB.empty() || teamIdA == teamIdB) {
        return false;
    }
    std::shared_ptr<sks::teams::ITeamService> svc;
    {
        std::lock_guard lock{mMutex};
        svc = mTeamService;
    }
    if (!svc) {
        return false;
    }
    try {
        return svc->isAlly(teamIdA, teamIdB);
    } catch (...) {
        return false;
    }
#else
    static_cast<void>(teamIdA);
    static_cast<void>(teamIdB);
    return false;
#endif
}

} // namespace sks::lands
