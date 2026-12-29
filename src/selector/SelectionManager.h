#pragma once

#include "config/LandsConfig.h"
#include "model/LandModels.h"

#include <parallel_hashmap/phmap.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace sks::lands {

class LandService;

struct SelectionPoint {
    int32_t dimId = 0;
    int32_t x     = 0;
    int32_t y     = 0;
    int32_t z     = 0;
};

struct PlayerSelection {
    std::optional<SelectionPoint> pos1;
    std::optional<SelectionPoint> pos2;
};

enum class SetPosOutcome : uint8_t {
    Ok = 0,
    ResetOther,
    CrossDimension,
    InvalidY,
};

struct PreviewSession {
    int64_t landId          = 0;
    int32_t dimId           = -1;
    int64_t expiresAtMillis = 0;
};

class SelectionManager {
public:
    static constexpr int32_t  kMinValidY            = -2048;
    static constexpr int32_t  kMaxValidY            = 2048;
    static constexpr int32_t  kPreviewYRadius       = 2;
    static constexpr uint64_t kPreviewIntervalTicks = 10;

    SelectionManager(LandService const& landService, LandsConfigManager const& config);
    ~SelectionManager() = default;

    SelectionManager(SelectionManager const&)            = delete;
    SelectionManager(SelectionManager&&)                 = delete;
    SelectionManager& operator=(SelectionManager const&) = delete;
    SelectionManager& operator=(SelectionManager&&)      = delete;

    // ===== Selection (pos1 / pos2) =====
    [[nodiscard]] SetPosOutcome setPos1(std::string_view playerXuid, int32_t dimId, int32_t x, int32_t y, int32_t z);
    [[nodiscard]] SetPosOutcome setPos2(std::string_view playerXuid, int32_t dimId, int32_t x, int32_t y, int32_t z);
    [[nodiscard]] std::optional<PlayerSelection> getSelection(std::string_view playerXuid) const;
    [[nodiscard]] std::optional<AreaBounds>      getSelectionBounds(std::string_view playerXuid, bool is3d) const;
    void                                         clearSelection(std::string_view playerXuid);

    // ===== Rate / distance / timeout-limited Y-local (±2) particle preview =====
    bool               startPreview(std::string_view playerXuid, int64_t landId, int64_t currentMillis = 0);
    bool               stopPreview(std::string_view playerXuid);
    void               stopPreviewsForLand(int64_t landId);
    [[nodiscard]] bool hasActivePreview(std::string_view playerXuid) const;
    void               tickPreviews(uint64_t currentTick, int64_t currentMillis = 0);

    // ===== Disconnect & lifecycle cleanup =====
    // Clears BOTH pos1/pos2 selection AND active particle preview for the player.
    void                 clearPlayer(std::string_view playerXuid);
    void                 clearAll();
    [[nodiscard]] size_t selectionCount() const noexcept { return mSelections.size(); }
    [[nodiscard]] size_t activePreviewCount() const noexcept { return mPreviews.size(); }

private:
    using SelectionMap = phmap::flat_hash_map<std::string, PlayerSelection, StringHash, std::equal_to<>>;
    using PreviewMap   = phmap::flat_hash_map<std::string, PreviewSession, StringHash, std::equal_to<>>;

    [[nodiscard]] static bool isValidY(int32_t y) noexcept { return y >= kMinValidY && y <= kMaxValidY; }
    [[nodiscard]] bool        emitPreviewForPlayer(std::string_view playerXuid, PreviewSession& session) const;

    LandService const&        mLandService;
    LandsConfigManager const& mConfig;
    SelectionMap              mSelections;
    PreviewMap                mPreviews;
    uint64_t                  mLastPreviewTick = 0;
};

} // namespace sks::lands
