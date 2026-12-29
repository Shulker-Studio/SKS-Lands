#include "selector/SelectionManager.h"

#include "engine/LandService.h"

#include "ll/api/service/Bedrock.h"

#include "mc/deps/core/math/Vec3.h"
#include "mc/network/packet/SpawnParticleEffectPacket.h"
#include "mc/network/packet/SpawnParticleEffectPacketPayload.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sks::lands {

namespace {

constexpr std::string_view kPreviewParticleName = "minecraft:villager_happy";
constexpr double           kCenterOffset        = 0.5;

[[nodiscard]] Player* findOnlinePlayer(std::string_view playerXuid) {
    if (playerXuid.empty()) {
        return nullptr;
    }
    auto level = ll::service::getLevel();
    if (!level) {
        return nullptr;
    }
    return level->findPlayer([playerXuid](Player const& candidate) {
        return !candidate.isSimulated() && candidate.getXuid() == playerXuid;
    });
}

void addUniqueY(std::vector<int32_t>& levels, int32_t y) {
    if (std::find(levels.begin(), levels.end(), y) == levels.end()) {
        levels.push_back(y);
    }
}

[[nodiscard]] std::vector<int32_t> buildLocalYLevels(AreaEntry const& area, int32_t playerY, int32_t maxDistance) {
    std::vector<int32_t> levels;
    levels.reserve(3);

    int32_t const lo = playerY - SelectionManager::kPreviewYRadius;
    int32_t const hi = playerY + SelectionManager::kPreviewYRadius;

    if (area.is3d == 0) {
        // Prioritize player feet Y first so budget cuts preserve the closest ring.
        addUniqueY(levels, playerY);
        addUniqueY(levels, hi);
        addUniqueY(levels, lo);
        return levels;
    }

    int32_t const clampedLo = std::max(area.minY, lo);
    int32_t const clampedHi = std::min(area.maxY, hi);
    if (clampedLo <= clampedHi) {
        int32_t const mid = std::clamp(playerY, clampedLo, clampedHi);
        addUniqueY(levels, mid);
        addUniqueY(levels, clampedHi);
        addUniqueY(levels, clampedLo);
        return levels;
    }

    // Player is outside the 3D box vertically: show the nearest horizontal edge if within range.
    int32_t const nearestY = playerY < area.minY ? area.minY : area.maxY;
    int64_t const dy       = std::abs(static_cast<int64_t>(nearestY) - static_cast<int64_t>(playerY));
    if (dy <= static_cast<int64_t>(maxDistance)) {
        addUniqueY(levels, nearestY);
    }
    return levels;
}

void sendParticle(Player const& player, int32_t dimId, double x, double y, double z) {
    if (dimId < 0 || dimId > 255) {
        return;
    }
    SpawnParticleEffectPacketPayload payload{
        Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
        std::string{kPreviewParticleName},
        static_cast<uchar>(dimId),
        std::nullopt,
    };
    SpawnParticleEffectPacket packet{std::move(payload)};
    packet.sendTo(player);
}

[[nodiscard]] bool withinDistance(double px, double py, double pz, double x, double y, double z, double maxDistSq) {
    double const dx = x - px;
    double const dy = y - py;
    double const dz = z - pz;
    return (dx * dx + dy * dy + dz * dz) <= maxDistSq;
}

[[nodiscard]] int64_t estimateRingPoints(AreaEntry const& area, int32_t playerX, int32_t playerZ, int32_t maxDist) {
    int64_t const minVisX = std::max<int64_t>(area.minX, static_cast<int64_t>(playerX) - maxDist);
    int64_t const maxVisX = std::min<int64_t>(area.maxX, static_cast<int64_t>(playerX) + maxDist);
    int64_t const minVisZ = std::max<int64_t>(area.minZ, static_cast<int64_t>(playerZ) - maxDist);
    int64_t const maxVisZ = std::min<int64_t>(area.maxZ, static_cast<int64_t>(playerZ) + maxDist);

    int64_t count = 0;
    if (minVisX <= maxVisX) {
        count += 2 * (maxVisX - minVisX + 1);
    }
    if (minVisZ <= maxVisZ) {
        count += 2 * (maxVisZ - minVisZ + 1);
    }
    return count;
}

} // namespace

SelectionManager::SelectionManager(LandService const& landService, LandsConfigManager const& config)
: mLandService(landService),
  mConfig(config) {}

SetPosOutcome SelectionManager::setPos1(std::string_view playerXuid, int32_t dimId, int32_t x, int32_t y, int32_t z) {
    if (playerXuid.empty() || !isValidY(y)) {
        return SetPosOutcome::InvalidY;
    }

    auto& sel = mSelections[std::string{playerXuid}];
    bool  resetOther = false;
    if (sel.pos2.has_value() && sel.pos2->dimId != dimId) {
        sel.pos2.reset();
        resetOther = true;
    }
    sel.pos1 = SelectionPoint{.dimId = dimId, .x = x, .y = y, .z = z};
    return resetOther ? SetPosOutcome::ResetOther : SetPosOutcome::Ok;
}

SetPosOutcome SelectionManager::setPos2(std::string_view playerXuid, int32_t dimId, int32_t x, int32_t y, int32_t z) {
    if (playerXuid.empty() || !isValidY(y)) {
        return SetPosOutcome::InvalidY;
    }

    auto const existingIt = mSelections.find(playerXuid);
    if (existingIt != mSelections.end() && existingIt->second.pos1.has_value()
        && existingIt->second.pos1->dimId != dimId) {
        return SetPosOutcome::CrossDimension;
    }

    auto& sel = mSelections[std::string{playerXuid}];
    sel.pos2  = SelectionPoint{.dimId = dimId, .x = x, .y = y, .z = z};
    return SetPosOutcome::Ok;
}

std::optional<PlayerSelection> SelectionManager::getSelection(std::string_view playerXuid) const {
    auto const it = mSelections.find(playerXuid);
    if (it == mSelections.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<AreaBounds> SelectionManager::getSelectionBounds(std::string_view playerXuid, bool is3d) const {
    auto const it = mSelections.find(playerXuid);
    if (it == mSelections.end()) {
        return std::nullopt;
    }
    auto const& sel = it->second;
    if (!sel.pos1.has_value() || !sel.pos2.has_value()) {
        return std::nullopt;
    }
    if (sel.pos1->dimId != sel.pos2->dimId) {
        return std::nullopt;
    }
    return LandService::normalizeBounds(AreaBounds{
        .dimId = sel.pos1->dimId,
        .minX  = sel.pos1->x,
        .minY  = sel.pos1->y,
        .minZ  = sel.pos1->z,
        .maxX  = sel.pos2->x,
        .maxY  = sel.pos2->y,
        .maxZ  = sel.pos2->z,
        .is3d  = static_cast<uint8_t>(is3d ? 1 : 0),
    });
}

void SelectionManager::clearSelection(std::string_view playerXuid) {
    if (auto it = mSelections.find(playerXuid); it != mSelections.end()) {
        mSelections.erase(it);
    }
}

bool SelectionManager::startPreview(std::string_view playerXuid, int64_t landId, int64_t currentMillis) {
    if (playerXuid.empty() || landId <= 0) {
        return false;
    }
    if (!mLandService.getLandInfo(landId).has_value()) {
        return false;
    }

    auto* player = findOnlinePlayer(playerXuid);
    if (player == nullptr) {
        return false;
    }

    auto const    cfg             = mConfig.get();
    int64_t const durationSeconds = std::max<int64_t>(1, cfg.notify.previewDurationSeconds);
    int64_t const nowMs           = currentMillis > 0 ? currentMillis : LandService::nowMillis();

    PreviewSession session{
        .landId          = landId,
        .dimId           = static_cast<int32_t>(player->getDimensionId()),
        .expiresAtMillis = nowMs + durationSeconds * 1000,
    };

    if (!emitPreviewForPlayer(playerXuid, session)) {
        return false;
    }

    mPreviews[std::string{playerXuid}] = session;
    return true;
}

bool SelectionManager::stopPreview(std::string_view playerXuid) {
    auto it = mPreviews.find(playerXuid);
    if (it == mPreviews.end()) {
        return false;
    }
    mPreviews.erase(it);
    return true;
}

void SelectionManager::stopPreviewsForLand(int64_t landId) {
    for (auto it = mPreviews.begin(); it != mPreviews.end();) {
        if (it->second.landId == landId) {
            it = mPreviews.erase(it);
            continue;
        }
        ++it;
    }
}

bool SelectionManager::hasActivePreview(std::string_view playerXuid) const {
    return mPreviews.find(playerXuid) != mPreviews.end();
}

void SelectionManager::tickPreviews(uint64_t currentTick, int64_t currentMillis) {
    if (mPreviews.empty()) {
        return;
    }
    if (mLastPreviewTick != 0 && currentTick >= mLastPreviewTick
        && (currentTick - mLastPreviewTick) < kPreviewIntervalTicks) {
        return;
    }
    mLastPreviewTick = currentTick;

    int64_t const nowMs = currentMillis > 0 ? currentMillis : LandService::nowMillis();
    for (auto it = mPreviews.begin(); it != mPreviews.end();) {
        if (nowMs >= it->second.expiresAtMillis || !emitPreviewForPlayer(it->first, it->second)) {
            it = mPreviews.erase(it);
            continue;
        }
        ++it;
    }
}

bool SelectionManager::emitPreviewForPlayer(std::string_view playerXuid, PreviewSession& session) const {
    auto* player = findOnlinePlayer(playerXuid);
    if (player == nullptr) {
        return false;
    }

    int32_t const playerDim = static_cast<int32_t>(player->getDimensionId());
    if (session.dimId >= 0 && session.dimId != playerDim) {
        return false;
    }
    session.dimId = playerDim;

    if (playerDim < 0 || playerDim > 255) {
        return false;
    }

    if (!mLandService.getLandInfo(session.landId).has_value()) {
        return false;
    }

    auto const areas = mLandService.getLandAreas(session.landId);
    if (areas.empty()) {
        return false;
    }

    auto const    cfg          = mConfig.get();
    int32_t const maxParticles = std::max(1, cfg.notify.previewMaxParticles);
    int32_t const maxDistance  = std::max(1, cfg.notify.previewMaxDistance);
    double const  maxDistSq    = static_cast<double>(maxDistance) * static_cast<double>(maxDistance);

    auto const    feetPos = player->getFeetPos();
    double const  px      = static_cast<double>(feetPos.x);
    double const  py      = static_cast<double>(feetPos.y);
    double const  pz      = static_cast<double>(feetPos.z);
    int32_t const playerX = static_cast<int32_t>(std::floor(px));
    int32_t const playerY = static_cast<int32_t>(std::floor(py));
    int32_t const playerZ = static_cast<int32_t>(std::floor(pz));

    // Estimate total points across matching areas to adaptively increase spacing under the cap.
    bool    hasMatchingArea = false;
    int64_t estimatedTotal  = 0;
    for (auto const& area : areas) {
        if (area.alive == 0 || area.dimId != playerDim) {
            continue;
        }
        hasMatchingArea    = true;
        auto const yLevels = buildLocalYLevels(area, playerY, maxDistance);
        estimatedTotal += estimateRingPoints(area, playerX, playerZ, maxDistance)
                        * static_cast<int64_t>(yLevels.size());
    }
    if (!hasMatchingArea) {
        return false;
    }

    int32_t step = 1;
    if (estimatedTotal > maxParticles) {
        int64_t const computed = (estimatedTotal + maxParticles - 1) / maxParticles;
        step                   = static_cast<int32_t>(std::clamp<int64_t>(computed, 1, 8));
    }

    int32_t emitted = 0;
    auto    tryEmit = [&](double x, double y, double z) -> bool {
        if (emitted >= maxParticles) {
            return false;
        }
        if (!withinDistance(px, py, pz, x, y, z, maxDistSq)) {
            return true;
        }
        sendParticle(*player, playerDim, x, y, z);
        ++emitted;
        return emitted < maxParticles;
    };

    for (auto const& area : areas) {
        if (emitted >= maxParticles) {
            break;
        }
        if (area.alive == 0 || area.dimId != playerDim) {
            continue;
        }

        auto const    yLevels = buildLocalYLevels(area, playerY, maxDistance);
        int32_t const minVisX = std::max(area.minX, playerX - maxDistance);
        int32_t const maxVisX = std::min(area.maxX, playerX + maxDistance);
        int32_t const minVisZ = std::max(area.minZ, playerZ - maxDistance);
        int32_t const maxVisZ = std::min(area.maxZ, playerZ + maxDistance);
        bool const    showMinZ = area.minZ >= (playerZ - maxDistance) && area.minZ <= (playerZ + maxDistance);
        bool const    showMaxZ = area.maxZ >= (playerZ - maxDistance) && area.maxZ <= (playerZ + maxDistance)
                              && area.maxZ != area.minZ;
        bool const    showMinX = area.minX >= (playerX - maxDistance) && area.minX <= (playerX + maxDistance);
        bool const    showMaxX = area.maxX >= (playerX - maxDistance) && area.maxX <= (playerX + maxDistance)
                              && area.maxX != area.minX;

        for (int32_t const y : yLevels) {
            double const wy = static_cast<double>(y) + kCenterOffset;

            if (showMinZ) {
                for (int32_t x = minVisX; x <= maxVisX; x += step) {
                    if (!tryEmit(
                            static_cast<double>(x) + kCenterOffset,
                            wy,
                            static_cast<double>(area.minZ) + kCenterOffset
                        )) {
                        return true;
                    }
                }
            }
            if (showMaxZ) {
                for (int32_t x = minVisX; x <= maxVisX; x += step) {
                    if (!tryEmit(
                            static_cast<double>(x) + kCenterOffset,
                            wy,
                            static_cast<double>(area.maxZ) + kCenterOffset
                        )) {
                        return true;
                    }
                }
            }
            // Skip corner Z values already covered by the X edges to avoid duplicate packets.
            int32_t const innerMinZ = std::max(minVisZ, area.minZ + 1);
            int32_t const innerMaxZ = std::min(maxVisZ, area.maxZ - 1);
            if (showMinX && innerMinZ <= innerMaxZ) {
                for (int32_t z = innerMinZ; z <= innerMaxZ; z += step) {
                    if (!tryEmit(
                            static_cast<double>(area.minX) + kCenterOffset,
                            wy,
                            static_cast<double>(z) + kCenterOffset
                        )) {
                        return true;
                    }
                }
            }
            if (showMaxX && innerMinZ <= innerMaxZ) {
                for (int32_t z = innerMinZ; z <= innerMaxZ; z += step) {
                    if (!tryEmit(
                            static_cast<double>(area.maxX) + kCenterOffset,
                            wy,
                            static_cast<double>(z) + kCenterOffset
                        )) {
                        return true;
                    }
                }
            }
        }

        // For 3D claims, emit sparse corner vertical markers within Y ± 2.
        if (area.is3d != 0 && emitted < maxParticles) {
            int32_t const vLo = std::max(area.minY, playerY - kPreviewYRadius);
            int32_t const vHi = std::min(area.maxY, playerY + kPreviewYRadius);
            std::array<std::pair<int32_t, int32_t>, 4> const corners{{
                {area.minX, area.minZ},
                {area.maxX, area.minZ},
                {area.minX, area.maxZ},
                {area.maxX, area.maxZ},
            }};
            for (auto const& [cx, cz] : corners) {
                for (int32_t y = vLo; y <= vHi; ++y) {
                    if (!tryEmit(
                            static_cast<double>(cx) + kCenterOffset,
                            static_cast<double>(y) + kCenterOffset,
                            static_cast<double>(cz) + kCenterOffset
                        )) {
                        return true;
                    }
                }
            }
        }
    }

    return true;
}

void SelectionManager::clearPlayer(std::string_view playerXuid) {
    clearSelection(playerXuid);
    static_cast<void>(stopPreview(playerXuid));
}

void SelectionManager::clearAll() {
    mSelections.clear();
    mPreviews.clear();
    mLastPreviewTick = 0;
}

} // namespace sks::lands
