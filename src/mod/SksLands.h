#pragma once

#include "config/LandsConfig.h"

#include "ll/api/event/ListenerBase.h"
#include "ll/api/mod/NativeMod.h"

namespace sks::lands {

class SksLands {
public:
    static SksLands& getInstance();

    SksLands();
    ~SksLands();

    SksLands(SksLands const&)            = delete;
    SksLands(SksLands&&)                 = delete;
    SksLands& operator=(SksLands const&) = delete;
    SksLands& operator=(SksLands&&)      = delete;

    [[nodiscard]] ll::mod::NativeMod&       getSelf() const { return mSelf; }
    [[nodiscard]] LandsConfigManager&       config() { return mConfig; }
    [[nodiscard]] LandsConfigManager const& config() const { return mConfig; }

    /// @return True if the mod is loaded successfully.
    bool load();

    /// @return True if the mod is enabled successfully.
    bool enable();

    /// @return True if the mod is disabled successfully.
    bool disable();

private:
    ll::mod::NativeMod&    mSelf;
    LandsConfigManager     mConfig;
    ll::event::ListenerPtr mCoreReloadListener;
};

} // namespace sks::lands
