#include "config/LandsConfig.h"

#include "ll/api/Config.h"
#include "ll/api/i18n/I18n.h"
#include "ll/api/io/FileUtils.h"

#include "nlohmann/json.hpp"

#include <exception>
#include <mutex>
#include <string>
#include <utility>

namespace sks::lands {

namespace {

constexpr int              kDefaultMaxLands                 = 5;
constexpr int              kDefaultMaxAreas                 = 8;
constexpr int              kDefaultMaxBlocks                = 16384;
constexpr int              kDefaultMaxAreaSide              = 256;
constexpr int              kDefaultGlobalAreaChunkThreshold = 4096;
constexpr int              kDefaultTransferExpireSeconds    = 60;
constexpr int              kDefaultMinPriority              = -1000;
constexpr int              kDefaultMaxPriority              = 1000;
constexpr int              kDefaultTeamMaxLands             = 5;
constexpr int              kDefaultTeamMaxAreas             = 16;
constexpr int              kDefaultTeamMaxBlocks            = 65536;
constexpr int              kDefaultMovePollTicks            = 10;
constexpr int              kDefaultPreviewMaxParticles      = 400;
constexpr int              kDefaultPreviewDurationSeconds   = 15;
constexpr int              kDefaultPreviewMaxDistance       = 64;
constexpr std::string_view kDisbandTransferToOwner          = "transfer_to_owner";
constexpr std::string_view kDisbandUnclaim                  = "unclaim";

bool validateJsonFile(std::filesystem::path const& path, std::string& outError) {
    auto content = ll::file_utils::readFile(path);
    if (!content) {
        outError = "failed to read file";
        return false;
    }
    if (content->empty()) {
        outError = "file is empty";
        return false;
    }

    try {
        auto parsed = nlohmann::ordered_json::parse(*content, nullptr, true, true);
        if (!parsed.is_object()) {
            outError = "root JSON value must be an object";
            return false;
        }
        return true;
    } catch (std::exception const& e) {
        outError = e.what();
        return false;
    } catch (...) {
        outError = "unknown JSON parse error";
        return false;
    }
}

void sanitizePositive(int& value, int fallback, std::string_view name, ll::io::Logger& logger) {
    if (value < 1) {
        logger.warn("Invalid {} ({}); falling back to {}.", name, value, fallback);
        value = fallback;
    }
}

void sanitizeConfig(LandsConfig& config, ll::io::Logger& logger) {
    sanitizePositive(config.defaults.maxLands, kDefaultMaxLands, "defaults.maxLands", logger);
    sanitizePositive(config.defaults.maxAreas, kDefaultMaxAreas, "defaults.maxAreas", logger);
    sanitizePositive(config.defaults.maxBlocks, kDefaultMaxBlocks, "defaults.maxBlocks", logger);
    sanitizePositive(config.defaults.maxAreaSide, kDefaultMaxAreaSide, "defaults.maxAreaSide", logger);
    sanitizePositive(
        config.defaults.globalAreaChunkThreshold,
        kDefaultGlobalAreaChunkThreshold,
        "defaults.globalAreaChunkThreshold",
        logger
    );
    sanitizePositive(
        config.defaults.transferExpireSeconds,
        kDefaultTransferExpireSeconds,
        "defaults.transferExpireSeconds",
        logger
    );

    if (config.defaults.minPriority > config.defaults.maxPriority) {
        logger.warn(
            "Invalid priority range [{}, {}]; falling back to [{}, {}].",
            config.defaults.minPriority,
            config.defaults.maxPriority,
            kDefaultMinPriority,
            kDefaultMaxPriority
        );
        config.defaults.minPriority = kDefaultMinPriority;
        config.defaults.maxPriority = kDefaultMaxPriority;
    }

    if (config.team.onTeamDisband != kDisbandTransferToOwner && config.team.onTeamDisband != kDisbandUnclaim) {
        logger.warn(
            "Invalid team.onTeamDisband ('{}'); falling back to '{}'.",
            config.team.onTeamDisband,
            kDisbandTransferToOwner
        );
        config.team.onTeamDisband = std::string{kDisbandTransferToOwner};
    }

    sanitizePositive(config.team.teamMaxLands, kDefaultTeamMaxLands, "team.teamMaxLands", logger);
    sanitizePositive(config.team.teamMaxAreas, kDefaultTeamMaxAreas, "team.teamMaxAreas", logger);
    sanitizePositive(config.team.teamMaxBlocks, kDefaultTeamMaxBlocks, "team.teamMaxBlocks", logger);

    sanitizePositive(config.notify.movePollTicks, kDefaultMovePollTicks, "notify.movePollTicks", logger);
    sanitizePositive(
        config.notify.previewMaxParticles,
        kDefaultPreviewMaxParticles,
        "notify.previewMaxParticles",
        logger
    );
    sanitizePositive(
        config.notify.previewDurationSeconds,
        kDefaultPreviewDurationSeconds,
        "notify.previewDurationSeconds",
        logger
    );
    sanitizePositive(config.notify.previewMaxDistance, kDefaultPreviewMaxDistance, "notify.previewMaxDistance", logger);
}

bool loadConfigFile(std::filesystem::path const& configPath, LandsConfig& outConfig, ll::io::Logger& logger) {
    std::error_code ec;
    if (configPath.has_parent_path()) {
        std::filesystem::create_directories(configPath.parent_path(), ec);
        if (ec) {
            logger.warn("Failed to create config directory '{}': {}", configPath.parent_path().string(), ec.message());
        }
    }

    if (std::filesystem::exists(configPath)) {
        std::string parseErr;
        if (!validateJsonFile(configPath, parseErr)) {
            logger.error("Invalid JSON in config '{}' ({}); leaving file untouched.", configPath.string(), parseErr);
            return false;
        }
    }

    LandsConfig loaded{};
    bool const  upToDate = ll::config::loadConfig(loaded, configPath);
    if (!upToDate) {
        if (!ll::config::saveConfig(loaded, configPath)) {
            logger.warn("Failed to save migrated config to '{}'", configPath.string());
        }
    }

    sanitizeConfig(loaded, logger);
    outConfig = std::move(loaded);
    return true;
}

} // namespace

LandsConfigManager::LandsConfigManager() : mI18n(std::make_unique<ll::i18n::I18n>()) {}

LandsConfigManager::~LandsConfigManager() = default;

bool LandsConfigManager::load(std::filesystem::path const& configPath, ll::io::Logger& logger) {
    try {
        LandsConfig loaded{};
        if (!loadConfigFile(configPath, loaded, logger)) {
            return false;
        }
        std::unique_lock lock{mMutex};
        mConfig = std::move(loaded);
        return true;
    } catch (std::exception const& e) {
        logger.error("Failed to load config '{}': {}", configPath.string(), e.what());
        return false;
    } catch (...) {
        logger.error("Failed to load config '{}': unknown error", configPath.string());
        return false;
    }
}

bool LandsConfigManager::reload(std::filesystem::path const& configPath, ll::io::Logger& logger) {
    try {
        LandsConfig next{};
        if (!loadConfigFile(configPath, next, logger)) {
            return false;
        }
        std::unique_lock lock{mMutex};
        mConfig = std::move(next);
        return true;
    } catch (std::exception const& e) {
        logger.error("Failed to reload config '{}': {}", configPath.string(), e.what());
        return false;
    } catch (...) {
        logger.error("Failed to reload config '{}': unknown error", configPath.string());
        return false;
    }
}

bool LandsConfigManager::loadLang(std::filesystem::path const& langDir, ll::io::Logger& logger) {
    try {
        if (!std::filesystem::exists(langDir)) {
            return true;
        }
        auto next = std::make_unique<ll::i18n::I18n>();
        if (auto res = next->load(langDir); !res) {
            logger.warn("Failed to load i18n directory '{}': {}", langDir.string(), res.error().message());
            return false;
        }
        std::unique_lock lock{mMutex};
        mI18n = std::move(next);
        return true;
    } catch (std::exception const& e) {
        logger.warn("Exception while loading i18n directory '{}': {}", langDir.string(), e.what());
        return false;
    } catch (...) {
        logger.warn("Unknown exception while loading i18n directory '{}'", langDir.string());
        return false;
    }
}

LandsConfig LandsConfigManager::get() const {
    std::shared_lock lock{mMutex};
    return mConfig;
}

std::string LandsConfigManager::translate(std::string_view key, std::string_view localeHint) const {
    std::shared_lock  lock{mMutex};
    std::string_view  effectiveLocale = !localeHint.empty() ? localeHint : ll::i18n::getDefaultLocaleCode();
    if (!mI18n) {
        return std::string{key};
    }
    auto value = mI18n->get(key, effectiveLocale);
    if (value.empty()) {
        return std::string{key};
    }
    return std::string{value};
}

} // namespace sks::lands
