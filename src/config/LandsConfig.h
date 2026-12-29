#pragma once

#include "ll/api/io/Logger.h"

#include <filesystem>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace ll::i18n {
class I18n;
}

namespace sks::lands {

struct DefaultsConfig {
    int maxLands                 = 5;
    int maxAreas                 = 8;
    int maxBlocks                = 16384; // Horizontal projection dx * dz
    int maxAreaSide              = 256;
    int globalAreaChunkThreshold = 4096; // Read only when writing / updating area bounds
    int transferExpireSeconds    = 60;
    int minPriority              = -1000;
    int maxPriority              = 1000;
};

struct TeamLandConfig {
    std::string onTeamDisband = "transfer_to_owner"; // "transfer_to_owner" | "unclaim"
    int         teamMaxLands  = 5;
    int         teamMaxAreas  = 16;
    int         teamMaxBlocks = 65536;
};

struct ProtectionsConfig {
    bool blockBreak      = true;
    bool blockPlace      = true;
    bool container       = true;
    bool interact        = true;
    bool itemFrame       = true;
    bool pvp             = true;
    bool entityDamage    = true;
    bool pickupItem      = true;
    bool explosion       = true;
    bool fireSpread      = true;
    bool piston          = true;
    bool liquidFlow      = true;
    bool dispenser       = true;
    bool mobGriefing     = true;
    bool farmlandTrample = true;
    bool frostWalker     = true;
    bool hopperEdgePlace = true;
    bool minecartHopper  = true;
};

struct NotifyConfig {
    int  movePollTicks          = 10;
    bool enableActionBar        = true;
    int  previewMaxParticles    = 400;
    int  previewDurationSeconds = 15;
    int  previewMaxDistance     = 64;
};

struct LandsConfig {
    int               version = 1;
    DefaultsConfig    defaults{};
    TeamLandConfig    team{};
    ProtectionsConfig protections{};
    NotifyConfig      notify{};
};

class LandsConfigManager {
public:
    LandsConfigManager();
    ~LandsConfigManager();

    LandsConfigManager(LandsConfigManager const&)            = delete;
    LandsConfigManager(LandsConfigManager&&)                 = delete;
    LandsConfigManager& operator=(LandsConfigManager const&) = delete;
    LandsConfigManager& operator=(LandsConfigManager&&)      = delete;

    bool load(std::filesystem::path const& configPath, ll::io::Logger& logger);
    bool reload(std::filesystem::path const& configPath, ll::io::Logger& logger);
    bool loadLang(std::filesystem::path const& langDir, ll::io::Logger& logger);

    [[nodiscard]] LandsConfig get() const;
    [[nodiscard]] std::string translate(std::string_view key, std::string_view localeHint = {}) const;

private:
    mutable std::shared_mutex       mMutex;
    LandsConfig                     mConfig;
    std::unique_ptr<ll::i18n::I18n> mI18n;
};

} // namespace sks::lands
