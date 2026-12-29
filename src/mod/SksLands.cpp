#include "mod/SksLands.h"

#include "event/LandChangedEventEmitter.h"
#include "sks/core/CoreReloadEvent.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/mod/RegisterHelper.h"

namespace sks::lands {

SksLands& SksLands::getInstance() {
    static SksLands instance;
    return instance;
}

SksLands::SksLands() : mSelf(*ll::mod::NativeMod::current()) {}

SksLands::~SksLands() = default;

bool SksLands::load() {
    auto& logger = getSelf().getLogger();
    logger.debug("Loading...");

    auto const configPath = getSelf().getConfigDir() / "config.json";
    if (!mConfig.load(configPath, logger)) {
        logger.error("Failed to initialize SKS-Lands configuration.");
        return false;
    }

    static_cast<void>(mConfig.loadLang(getSelf().getLangDir(), logger));
    registerLandChangedEventEmitter();
    return true;
}

bool SksLands::enable() {
    auto& logger = getSelf().getLogger();
    logger.debug("Enabling...");

    auto& bus           = ll::event::EventBus::getInstance();
    mCoreReloadListener = bus.emplaceListener<sks::core::CoreReloadEvent>([this, &logger](sks::core::CoreReloadEvent&) {
        auto const configPath = getSelf().getConfigDir() / "config.json";
        static_cast<void>(mConfig.reload(configPath, logger));
        static_cast<void>(mConfig.loadLang(getSelf().getLangDir(), logger));
        logger.info("Reloaded SKS-Lands configuration and language files.");
    });

    return true;
}

bool SksLands::disable() {
    getSelf().getLogger().debug("Disabling...");

    auto& bus = ll::event::EventBus::getInstance();
    if (mCoreReloadListener) {
        bus.removeListener(mCoreReloadListener);
        mCoreReloadListener.reset();
    }

    return true;
}

} // namespace sks::lands

LL_REGISTER_MOD(sks::lands::SksLands, sks::lands::SksLands::getInstance());
