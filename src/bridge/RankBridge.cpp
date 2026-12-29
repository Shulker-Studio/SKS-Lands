#include "bridge/RankBridge.h"

#if SKS_LANDS_HAS_RANKS_API
#include "sks/ranks/IRankService.h"
#include "sks/ranks/RankChangedEvent.h"
#include "sks/ranks/RankTypes.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/service/ServiceManager.h"
#endif

#include <algorithm>
#include <cstdint>
#include <string>

namespace sks::lands {

namespace {

#if SKS_LANDS_HAS_RANKS_API
constexpr std::string_view kModName = "SKS-Lands";

void registerKnownNodes(sks::ranks::IRankService& service, DefaultsConfig const& defaults) {
    service.registerKnownNode(kNodeCommandLand, sks::ranks::NodeType::Bool, "true", kModName);
    service.registerKnownNode(kNodeAdmin, sks::ranks::NodeType::Bool, "false", kModName);
    service.registerKnownNode(
        kNodeMaxLands,
        sks::ranks::NodeType::Int,
        std::to_string(std::max(1, defaults.maxLands)),
        kModName
    );
    service.registerKnownNode(
        kNodeMaxAreas,
        sks::ranks::NodeType::Int,
        std::to_string(std::max(1, defaults.maxAreas)),
        kModName
    );
    service.registerKnownNode(
        kNodeMaxBlocks,
        sks::ranks::NodeType::Int,
        std::to_string(std::max(1, defaults.maxBlocks)),
        kModName
    );
    service.registerKnownNode(
        kNodeMaxAreaSide,
        sks::ranks::NodeType::Int,
        std::to_string(std::max(1, defaults.maxAreaSide)),
        kModName
    );
}
#endif

} // namespace

void RankBridge::subscribe(RankBridgeCallbacks callbacks) {
#if SKS_LANDS_HAS_RANKS_API
    try {
        {
            std::lock_guard lock{mMutex};
            mCallbacks = std::move(callbacks);
        }

        auto serviceListener = ll::service::ServiceManager::getInstance().subscribeService<sks::ranks::IRankService>(
            [this](std::shared_ptr<sks::ranks::IRankService> const& service) {
                std::shared_ptr<sks::ranks::IRankService>       oldService;
                std::function<void(std::string_view)>           onInvalidate;
                std::function<DefaultsConfig()>                 getDefaults;
                {
                    std::lock_guard lock{mMutex};
                    oldService   = std::move(mRankService);
                    mRankService = service;
                    onInvalidate = mCallbacks.onInvalidate;
                    getDefaults  = mCallbacks.getDefaults;
                }
                if (oldService) {
                    try {
                        oldService->unregisterExtensionsByOwner(kModName);
                    } catch (...) {}
                    oldService.reset();
                }
                if (service) {
                    try {
                        DefaultsConfig const defaults = getDefaults ? getDefaults() : DefaultsConfig{};
                        registerKnownNodes(*service, defaults);
                    } catch (...) {}
                }
                if (onInvalidate) {
                    try {
                        onInvalidate({});
                    } catch (...) {}
                }
            }
        );

        auto rankListener = ll::event::EventBus::getInstance().emplaceListener<sks::ranks::RankChangedEvent>(
            [this](sks::ranks::RankChangedEvent const& ev) {
                std::function<void(std::string_view)> onInvalidate;
                {
                    std::lock_guard lock{mMutex};
                    onInvalidate = mCallbacks.onInvalidate;
                }
                if (!onInvalidate) {
                    return;
                }
                try {
                    bool const globalChange = ev.xuid().empty()
                                           || ev.action() == sks::ranks::RankChangeAction::Reloaded
                                           || ev.action() == sks::ranks::RankChangeAction::Deleted;
                    if (globalChange) {
                        onInvalidate({});
                    } else {
                        onInvalidate(ev.xuid());
                    }
                } catch (...) {}
            }
        );

        std::lock_guard lock{mMutex};
        mSubscription        = std::move(serviceListener);
        mRankChangedListener = std::move(rankListener);
    } catch (...) {}
#else
    static_cast<void>(callbacks);
#endif
}

void RankBridge::unsubscribe() {
#if SKS_LANDS_HAS_RANKS_API
    ll::event::ListenerPtr                    serviceListener;
    ll::event::ListenerPtr                    rankListener;
    std::shared_ptr<sks::ranks::IRankService> oldService;
    RankBridgeCallbacks                       oldCallbacks;
    {
        std::lock_guard lock{mMutex};
        serviceListener = std::move(mSubscription);
        rankListener    = std::move(mRankChangedListener);
        oldService      = std::move(mRankService);
        oldCallbacks    = std::move(mCallbacks);
    }
    if (rankListener) {
        try {
            ll::event::EventBus::getInstance().removeListener(rankListener);
        } catch (...) {}
    }
    if (serviceListener) {
        try {
            ll::event::EventBus::getInstance().removeListener(serviceListener);
        } catch (...) {}
    }
    if (oldService) {
        try {
            oldService->unregisterExtensionsByOwner(kModName);
        } catch (...) {}
        oldService.reset();
    }
    oldCallbacks = {};
#endif
}

bool RankBridge::isConnected() const {
#if SKS_LANDS_HAS_RANKS_API
    std::lock_guard lock{mMutex};
    return mRankService != nullptr;
#else
    return false;
#endif
}

bool RankBridge::canUseLandCommand(std::string_view xuid) const {
#if SKS_LANDS_HAS_RANKS_API
    std::shared_ptr<sks::ranks::IRankService> svc;
    {
        std::lock_guard lock{mMutex};
        svc = mRankService;
    }
    if (!svc || xuid.empty()) {
        return true;
    }
    try {
        return svc->getBool(xuid, kNodeCommandLand).value_or(true);
    } catch (...) {
        return true;
    }
#else
    static_cast<void>(xuid);
    return true;
#endif
}

bool RankBridge::isAdmin(std::string_view xuid) const {
#if SKS_LANDS_HAS_RANKS_API
    std::shared_ptr<sks::ranks::IRankService> svc;
    {
        std::lock_guard lock{mMutex};
        svc = mRankService;
    }
    if (!svc || xuid.empty()) {
        return false;
    }
    try {
        return svc->getBool(xuid, kNodeAdmin).value_or(false);
    } catch (...) {
        return false;
    }
#else
    static_cast<void>(xuid);
    return false;
#endif
}

LandQuota RankBridge::getQuota(std::string_view xuid, DefaultsConfig const& defaults, bool isOp) const {
    LandQuota quota{};
    quota.maxLands    = std::max(1, defaults.maxLands);
    quota.maxAreas    = std::max(1, defaults.maxAreas);
    quota.maxBlocks   = std::max<int64_t>(1, defaults.maxBlocks);
    quota.maxAreaSide = std::max(1, defaults.maxAreaSide);
    quota.unlimited   = isOp;

#if SKS_LANDS_HAS_RANKS_API
    if (isOp || xuid.empty()) {
        return quota;
    }
    std::shared_ptr<sks::ranks::IRankService> svc;
    {
        std::lock_guard lock{mMutex};
        svc = mRankService;
    }
    if (!svc) {
        return quota;
    }
    try {
        if (svc->getBool(xuid, kNodeAdmin).value_or(false)) {
            quota.unlimited = true;
            return quota;
        }
        quota.maxLands    = std::max(1, svc->getInt(xuid, kNodeMaxLands).value_or(quota.maxLands));
        quota.maxAreas    = std::max(1, svc->getInt(xuid, kNodeMaxAreas).value_or(quota.maxAreas));
        quota.maxBlocks   = std::max<int64_t>(1, svc->getInt(xuid, kNodeMaxBlocks).value_or(defaults.maxBlocks));
        quota.maxAreaSide = std::max(1, svc->getInt(xuid, kNodeMaxAreaSide).value_or(quota.maxAreaSide));
    } catch (...) {}
#else
    static_cast<void>(xuid);
#endif
    return quota;
}

} // namespace sks::lands
