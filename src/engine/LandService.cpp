#include "engine/LandService.h"

#include "sks/core/OwnerId.hpp"

#include "ll/api/event/EventBus.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <mutex>
#include <utility>

namespace sks::lands {

namespace {

constexpr int64_t kDefaultTransferExpireSeconds = 60;
constexpr int64_t kMillisPerSecond              = 1000;
constexpr int64_t kMinSingleBlockCount          = 1;

struct DecodedCodepoint {
    uint32_t value  = 0;
    size_t   length = 0;
    bool     valid  = false;
};

[[nodiscard]] DecodedCodepoint decodeUtf8Codepoint(std::string_view input, size_t offset) noexcept {
    if (offset >= input.size()) {
        return {};
    }

    auto const b0 = static_cast<uint8_t>(input[offset]);
    if (b0 < 0x80u) {
        return {b0, 1, true};
    }

    if ((b0 & 0xE0u) == 0xC0u) {
        if (offset + 1 >= input.size()) {
            return {};
        }
        auto const b1 = static_cast<uint8_t>(input[offset + 1]);
        if ((b1 & 0xC0u) != 0x80u) {
            return {};
        }
        uint32_t const cp = (static_cast<uint32_t>(b0 & 0x1Fu) << 6) | static_cast<uint32_t>(b1 & 0x3Fu);
        if (cp < 0x80u) {
            return {};
        }
        return {cp, 2, true};
    }

    if ((b0 & 0xF0u) == 0xE0u) {
        if (offset + 2 >= input.size()) {
            return {};
        }
        auto const b1 = static_cast<uint8_t>(input[offset + 1]);
        auto const b2 = static_cast<uint8_t>(input[offset + 2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
            return {};
        }
        uint32_t const cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12) | (static_cast<uint32_t>(b1 & 0x3Fu) << 6)
                          | static_cast<uint32_t>(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return {};
        }
        return {cp, 3, true};
    }

    if ((b0 & 0xF8u) == 0xF0u) {
        if (offset + 3 >= input.size()) {
            return {};
        }
        auto const b1 = static_cast<uint8_t>(input[offset + 1]);
        auto const b2 = static_cast<uint8_t>(input[offset + 2]);
        auto const b3 = static_cast<uint8_t>(input[offset + 3]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
            return {};
        }
        uint32_t const cp = (static_cast<uint32_t>(b0 & 0x07u) << 18) | (static_cast<uint32_t>(b1 & 0x3Fu) << 12)
                          | (static_cast<uint32_t>(b2 & 0x3Fu) << 6) | static_cast<uint32_t>(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            return {};
        }
        return {cp, 4, true};
    }

    return {};
}

[[nodiscard]] bool isDisallowedNameCodepoint(uint32_t cp) noexcept {
    // ASCII space/control and C1 control characters
    if (cp <= 0x20u || cp == 0x7Fu || (cp >= 0x80u && cp <= 0x9Fu)) {
        return true;
    }
    // Section sign '§' (U+00A7)
    if (cp == 0x00A7u) {
        return true;
    }
    // Common Unicode whitespace & BOM
    switch (cp) {
    case 0x00A0u: // NBSP
    case 0x1680u:
    case 0x2028u:
    case 0x2029u:
    case 0x202Fu:
    case 0x205Fu:
    case 0x3000u: // Ideographic space
    case 0xFEFFu: // BOM
        return true;
    default:
        break;
    }
    if (cp >= 0x2000u && cp <= 0x200Au) {
        return true;
    }
    // '#' (0x23) and pure ASCII digits ('0'..'9') are explicitly allowed.
    return false;
}

[[nodiscard]] bool isValidLandOwnerKind(OwnerKind kind) noexcept {
    return kind == OwnerKind::Player || kind == OwnerKind::Team || kind == OwnerKind::Server;
}

[[nodiscard]] bool isValidTrustTargetKind(OwnerKind kind) noexcept {
    return kind == OwnerKind::Player || kind == OwnerKind::Team;
}

[[nodiscard]] bool isSideExceeded(AreaBounds const& norm, LandQuota const& quota) noexcept {
    if (quota.unlimited || quota.maxAreaSide <= 0) {
        return false;
    }
    int64_t const dx = static_cast<int64_t>(norm.maxX) - static_cast<int64_t>(norm.minX) + kMinSingleBlockCount;
    int64_t const dz = static_cast<int64_t>(norm.maxZ) - static_cast<int64_t>(norm.minZ) + kMinSingleBlockCount;
    return dx > quota.maxAreaSide || dz > quota.maxAreaSide;
}

[[nodiscard]] int64_t satAddInt64(int64_t a, int64_t b) noexcept {
    if (b > 0 && a > std::numeric_limits<int64_t>::max() - b) {
        return std::numeric_limits<int64_t>::max();
    }
    if (b < 0 && a < std::numeric_limits<int64_t>::min() - b) {
        return std::numeric_limits<int64_t>::min();
    }
    return a + b;
}

[[nodiscard]] AreaEntry
makeAreaEntry(int64_t areaId, int64_t landId, int32_t priority, AreaBounds const& norm) noexcept {
    AreaEntry entry{};
    entry.areaId   = areaId;
    entry.landId   = landId;
    entry.minX     = norm.minX;
    entry.minY     = norm.minY;
    entry.minZ     = norm.minZ;
    entry.maxX     = norm.maxX;
    entry.maxY     = norm.maxY;
    entry.maxZ     = norm.maxZ;
    entry.priority = priority;
    entry.dimId    = norm.dimId;
    entry.is3d     = norm.is3d;
    entry.alive    = 1;
    return entry;
}

[[nodiscard]] LandInfo buildLandInfo(LandRecord const& land, size_t areaCount, int64_t totalBlocks) {
    LandInfo info{};
    info.id              = land.id;
    info.ownerId         = land.ownerId;
    info.ownerKind       = land.ownerKind;
    info.name            = land.name;
    info.priority        = land.priority;
    info.guestFlags      = land.guestFlags;
    info.allyFlags       = land.allyFlags;
    info.memberFlags     = land.memberFlags;
    info.envFlags        = land.envFlags;
    info.adminTrustCount = land.adminTrustCount;
    info.revision        = land.revision;
    info.createdAt       = land.createdAt;
    info.updatedAt       = land.updatedAt;
    info.areaCount       = areaCount;
    info.totalBlocks     = totalBlocks;
    return info;
}

[[nodiscard]] std::string truncateUtf8(std::string_view input, size_t maxChars, size_t maxBytes) {
    std::string result;
    result.reserve(std::min(input.size(), maxBytes));
    size_t pos   = 0;
    size_t chars = 0;
    while (pos < input.size() && chars < maxChars) {
        auto const cp = decodeUtf8Codepoint(input, pos);
        if (!cp.valid || result.size() + cp.length > maxBytes) {
            break;
        }
        result.append(input.data() + pos, cp.length);
        pos += cp.length;
        ++chars;
    }
    return result;
}

} // namespace

LandService::LandService(LandRepository& repo, ll::io::Logger& logger, LandsConfig const& initialConfig)
: mRepo(repo),
  mLogger(logger),
  mConfig(initialConfig),
  mSpatialIndex(initialConfig.defaults.globalAreaChunkThreshold) {}

void LandService::updateConfig(LandsConfig const& config) {
    std::unique_lock lock(mMutex);
    mConfig = config;
    mSpatialIndex.setGlobalAreaChunkThreshold(config.defaults.globalAreaChunkThreshold);
}

ll::Expected<> LandService::loadFromRepository() {
    auto loadedRes = mRepo.loadAll();
    if (!loadedRes) {
        return ll::forwardError(loadedRes.error());
    }
    auto& loaded = loadedRes.value();

    size_t skippedAreas  = 0;
    size_t skippedTrusts = 0;

    std::unique_lock lock(mMutex);
    mSpatialIndex.clear();
    mSpatialIndex.setGlobalAreaChunkThreshold(mConfig.defaults.globalAreaChunkThreshold);
    mLandsById.clear();
    mOwnerToLandIds.clear();
    mOwnerNameToLandId.clear();
    mOwnerTotalBlocks.clear();
    mPendingByTarget.clear();

    mLandsById.reserve(loaded.lands.size());

    for (auto& land : loaded.lands) {
        auto const ownerView = sks::core::OwnerId::parse(land.ownerId);
        if (!isValidLandOwnerKind(ownerView.kind)) {
            mLogger.warn("Skipping loaded land id={} with invalid ownerId='{}'.", land.id, land.ownerId);
            continue;
        }
        land.ownerKind       = ownerView.kind;
        land.adminTrustCount = 0;
        land.revision        = 0;

        std::string const ownerCopy = land.ownerId;
        std::string const nameCopy  = land.name;
        int64_t const     landId    = land.id;

        auto [it, inserted] = mLandsById.emplace(landId, std::move(land));
        if (!inserted) {
            mLogger.warn("Skipping duplicate loaded land id={}.", landId);
            continue;
        }
        insertOwnerIndexLocked(ownerCopy, nameCopy, landId);
    }

    for (auto const& areaRec : loaded.areas) {
        auto landIt = mLandsById.find(areaRec.landId);
        if (landIt == mLandsById.end()) {
            ++skippedAreas;
            continue;
        }
        AreaBounds const norm  = normalizeBounds(areaRec.bounds);
        AreaEntry        entry = makeAreaEntry(areaRec.id, areaRec.landId, landIt->second.priority, norm);
        uint32_t const   idx   = mSpatialIndex.addArea(entry);
        if (idx == 0) {
            ++skippedAreas;
            continue;
        }
        int64_t const blocks = SpatialIndex::horizontalArea64(norm.minX, norm.minZ, norm.maxX, norm.maxZ);
        addOwnerBlocksLocked(landIt->second.ownerId, blocks);
    }

    for (auto const& trustRec : loaded.trusts) {
        auto landIt = mLandsById.find(trustRec.landId);
        if (landIt == mLandsById.end()) {
            ++skippedTrusts;
            continue;
        }
        auto const targetView = sks::core::OwnerId::parse(trustRec.targetId);
        if (!isValidTrustTargetKind(targetView.kind)) {
            ++skippedTrusts;
            continue;
        }
        upsertTrustEntryLocked(landIt->second, trustRec.targetId, trustRec.role);
    }

    if (skippedAreas > 0 || skippedTrusts > 0) {
        mLogger.warn(
            "Loaded lands with skipped orphan records: skippedAreas={}, skippedTrusts={}.",
            skippedAreas,
            skippedTrusts
        );
    }

    mLogger.info(
        "Loaded {} lands and {} areas into memory.",
        mLandsById.size(),
        mSpatialIndex.areaCount()
    );
    return {};
}

void LandService::clear() {
    std::unique_lock lock(mMutex);
    mSpatialIndex.clear();
    mLandsById.clear();
    mOwnerToLandIds.clear();
    mOwnerNameToLandId.clear();
    mOwnerTotalBlocks.clear();
    mPendingByTarget.clear();
}

void LandService::setTeamRoleQueryFn(TeamRoleQueryFn fn) {
    std::unique_lock lock(mMutex);
    mTeamRoleQueryFn = std::move(fn);
}

void LandService::setPlayerTeamIdQueryFn(PlayerTeamIdQueryFn fn) {
    std::unique_lock lock(mMutex);
    mPlayerTeamIdQueryFn = std::move(fn);
}

void LandService::setIsPlayerOnlineFn(IsPlayerOnlineFn fn) {
    std::unique_lock lock(mMutex);
    mIsPlayerOnlineFn = std::move(fn);
}

void LandService::setPermissionCheckFn(PermissionCheckFn fn) {
    std::unique_lock lock(mMutex);
    mPermissionCheckFn = std::move(fn);
}

bool LandService::validateName(std::string_view name) noexcept {
    if (name.empty() || name.size() > kMaxNameBytes) {
        return false;
    }

    size_t pos       = 0;
    size_t charCount = 0;
    while (pos < name.size()) {
        auto const cp = decodeUtf8Codepoint(name, pos);
        if (!cp.valid || isDisallowedNameCodepoint(cp.value)) {
            return false;
        }
        pos += cp.length;
        ++charCount;
        if (charCount > kMaxNameChars) {
            return false;
        }
    }
    return charCount >= 1;
}

bool LandService::validatePriority(int32_t priority, int32_t minPriority, int32_t maxPriority) noexcept {
    if (minPriority > maxPriority) {
        std::swap(minPriority, maxPriority);
    }
    return priority >= minPriority && priority <= maxPriority;
}

int32_t LandService::clampPriority(int32_t priority, int32_t minPriority, int32_t maxPriority) noexcept {
    if (minPriority > maxPriority) {
        std::swap(minPriority, maxPriority);
    }
    return std::clamp(priority, minPriority, maxPriority);
}

AreaBounds LandService::normalizeBounds(AreaBounds bounds) noexcept {
    if (bounds.minX > bounds.maxX) {
        std::swap(bounds.minX, bounds.maxX);
    }
    if (bounds.minY > bounds.maxY) {
        std::swap(bounds.minY, bounds.maxY);
    }
    if (bounds.minZ > bounds.maxZ) {
        std::swap(bounds.minZ, bounds.maxZ);
    }
    bounds.is3d = bounds.is3d != 0 ? uint8_t{1} : uint8_t{0};
    return bounds;
}

std::string LandService::disambiguateLandName(
    std::string_view baseName,
    int64_t          landId,
    size_t           maxChars,
    size_t           maxBytes
) {
    std::string suffix = "_";
    suffix += std::to_string(landId);
    if (suffix.size() >= maxChars || suffix.size() >= maxBytes) {
        return truncateUtf8(std::to_string(landId), maxChars, maxBytes);
    }
    size_t const prefixMaxChars = maxChars - suffix.size();
    size_t const prefixMaxBytes = maxBytes - suffix.size();
    std::string  result         = truncateUtf8(baseName, prefixMaxChars, prefixMaxBytes);
    result += suffix;
    return result;
}

int64_t LandService::nowSeconds() noexcept {
    auto const now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::seconds>(now).count();
}

int64_t LandService::nowMillis() noexcept {
    auto const now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

// ===== ILandService: Spatial queries (@threadsafe, std::shared_lock only) =====

std::optional<LandSnapshot> LandService::getLandAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const {
    try {
        std::shared_lock lock(mMutex);
        auto const       areaIdx = mSpatialIndex.queryAreaIndexAt(dimId, x, y, z);
        if (areaIdx == 0) {
            return std::nullopt;
        }
        auto const* area = mSpatialIndex.getAreaByIndex(areaIdx);
        if (area == nullptr || area->alive == 0) {
            return std::nullopt;
        }
        auto const landOpt = findLandLocked(area->landId);
        if (!landOpt.has_value()) {
            return std::nullopt;
        }
        auto const* land = *landOpt;
        return LandSnapshot{
            .id       = land->id,
            .ownerId  = land->ownerId,
            .name     = land->name,
            .priority = land->priority,
        };
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<int64_t> LandService::getLandIdAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const {
    try {
        std::shared_lock lock(mMutex);
        return mSpatialIndex.queryLandIdAt(dimId, x, y, z);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::string> LandService::getOwnerIdAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const {
    try {
        std::shared_lock lock(mMutex);
        auto const       landIdOpt = mSpatialIndex.queryLandIdAt(dimId, x, y, z);
        if (!landIdOpt.has_value()) {
            return std::nullopt;
        }
        auto const landOpt = findLandLocked(*landIdOpt);
        if (!landOpt.has_value()) {
            return std::nullopt;
        }
        return (*landOpt)->ownerId;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::string> LandService::getLandNameAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const {
    try {
        std::shared_lock lock(mMutex);
        auto const       landIdOpt = mSpatialIndex.queryLandIdAt(dimId, x, y, z);
        if (!landIdOpt.has_value()) {
            return std::nullopt;
        }
        auto const landOpt = findLandLocked(*landIdOpt);
        if (!landOpt.has_value()) {
            return std::nullopt;
        }
        return (*landOpt)->name;
    } catch (...) {
        return std::nullopt;
    }
}

// ===== ILandService: Permission checks (@mainthread) =====

bool LandService::canEditBlock(
    std::string_view playerXuid,
    int32_t          dimId,
    int32_t          x,
    int32_t          y,
    int32_t          z
) const {
    return hasFlagAt(playerXuid, dimId, x, y, z, flag::BlockBreak)
        && hasFlagAt(playerXuid, dimId, x, y, z, flag::BlockPlace);
}

bool LandService::canInteract(
    std::string_view playerXuid,
    int32_t          dimId,
    int32_t          x,
    int32_t          y,
    int32_t          z
) const {
    return hasFlagAt(playerXuid, dimId, x, y, z, flag::Interact);
}

bool LandService::hasFlagAt(
    std::string_view playerXuid,
    int32_t          dimId,
    int32_t          x,
    int32_t          y,
    int32_t          z,
    uint64_t         flagBit
) const {
    try {
        if (flagBit == 0 || (flagBit & ~flag::kRoleMask) != 0) {
            return false;
        }

        PermissionCheckFn permFn;
        {
            std::shared_lock lock(mMutex);
            permFn = mPermissionCheckFn;
        }
        if (permFn) {
            return permFn(playerXuid, dimId, x, y, z, flagBit);
        }

        std::shared_lock lock(mMutex);
        auto const       landIdOpt = mSpatialIndex.queryLandIdAt(dimId, x, y, z);
        if (!landIdOpt.has_value()) {
            return true;
        }
        auto const landOpt = findLandLocked(*landIdOpt);
        if (!landOpt.has_value()) {
            return true;
        }
        auto const* land = *landOpt;
        if (sks::core::OwnerId::matchesPlayer(land->ownerId, playerXuid)) {
            return true;
        }
        return (land->guestFlags & flagBit) != 0;
    } catch (...) {
        return false;
    }
}

// ===== Read-only Queries =====

std::optional<LandInfo> LandService::getLandInfo(int64_t landId) const {
    std::shared_lock lock(mMutex);
    auto const       landOpt = findLandLocked(landId);
    if (!landOpt.has_value()) {
        return std::nullopt;
    }
    auto const* land = *landOpt;
    return buildLandInfo(*land, getLandAreaCountLocked(landId), computeLandBlocksLocked(landId));
}

std::optional<LandInfo> LandService::getLandInfoAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const {
    std::shared_lock lock(mMutex);
    auto const       landIdOpt = mSpatialIndex.queryLandIdAt(dimId, x, y, z);
    if (!landIdOpt.has_value()) {
        return std::nullopt;
    }
    auto const landOpt = findLandLocked(*landIdOpt);
    if (!landOpt.has_value()) {
        return std::nullopt;
    }
    auto const* land = *landOpt;
    return buildLandInfo(*land, getLandAreaCountLocked(land->id), computeLandBlocksLocked(land->id));
}

std::optional<AreaEntry> LandService::queryBestAreaAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const {
    std::shared_lock lock(mMutex);
    return mSpatialIndex.queryAt(dimId, x, y, z);
}

std::optional<int64_t> LandService::findLandIdByAreaId(int64_t areaId) const {
    std::shared_lock lock(mMutex);
    auto const       area = mSpatialIndex.getAreaById(areaId);
    if (!area.has_value() || area->alive == 0) {
        return std::nullopt;
    }
    return area->landId;
}

std::vector<AreaEntry> LandService::getLandAreas(int64_t landId) const {
    std::shared_lock       lock(mMutex);
    std::vector<AreaEntry> result;
    auto const*            indices = mSpatialIndex.getLandAreaIndices(landId);
    if (indices == nullptr) {
        return result;
    }
    result.reserve(indices->size());
    for (uint32_t areaIdx : *indices) {
        auto const* entry = mSpatialIndex.getAreaByIndex(areaIdx);
        if (entry != nullptr && entry->alive != 0) {
            result.push_back(*entry);
        }
    }
    return result;
}

std::vector<LandTrustEntry> LandService::getLandTrustList(int64_t landId) const {
    std::shared_lock            lock(mMutex);
    std::vector<LandTrustEntry> result;
    auto const                  landOpt = findLandLocked(landId);
    if (!landOpt.has_value() || !(*landOpt)->trusted) {
        return result;
    }
    auto const& trustMap = *(*landOpt)->trusted;
    result.reserve(trustMap.size());
    for (auto const& [targetId, role] : trustMap) {
        result.push_back(LandTrustEntry{.targetId = targetId, .role = role});
    }
    return result;
}

std::optional<TrustRole> LandService::getTrustRole(int64_t landId, std::string_view targetId) const {
    std::shared_lock lock(mMutex);
    auto const       landOpt = findLandLocked(landId);
    if (!landOpt.has_value() || !(*landOpt)->trusted) {
        return std::nullopt;
    }
    auto const it = (*landOpt)->trusted->find(targetId);
    if (it == (*landOpt)->trusted->end()) {
        return std::nullopt;
    }
    return it->second;
}

std::vector<int64_t> LandService::getLandIdsByOwner(std::string_view ownerId) const {
    std::shared_lock lock(mMutex);
    auto const       it = mOwnerToLandIds.find(ownerId);
    if (it == mOwnerToLandIds.end()) {
        return {};
    }
    return it->second;
}

size_t LandService::getLandCountByOwner(std::string_view ownerId) const {
    std::shared_lock lock(mMutex);
    return getOwnerLandCountLocked(ownerId);
}

int64_t LandService::getTotalBlocksByOwner(std::string_view ownerId) const {
    std::shared_lock lock(mMutex);
    return getOwnerBlocksLocked(ownerId);
}

std::vector<int64_t> LandService::getOrphanTeamLandIds() const {
    std::shared_lock     lock(mMutex);
    std::vector<int64_t> result;
    for (auto const& [ownerId, landIds] : mOwnerToLandIds) {
        if (sks::core::OwnerId::parse(ownerId).kind == OwnerKind::Team) {
            result.insert(result.end(), landIds.begin(), landIds.end());
        }
    }
    return result;
}

std::optional<int64_t> LandService::findLandIdByName(std::string_view ownerId, std::string_view name) const {
    std::shared_lock lock(mMutex);
    return findLandIdByOwnerNameLocked(ownerId, name);
}

std::optional<int64_t> LandService::resolveLandIdForPlayer(
    std::string_view playerXuid,
    int32_t          idOrNumericName
) const {
    {
        std::shared_lock lock(mMutex);
        auto const       it = mLandsById.find(static_cast<int64_t>(idOrNumericName));
        if (it != mLandsById.end()) {
            return it->first;
        }
    }
    return resolveLandIdForPlayerByName(playerXuid, std::to_string(idOrNumericName));
}

std::optional<int64_t> LandService::resolveLandIdForPlayerByName(
    std::string_view playerXuid,
    std::string_view name
) const {
    if (playerXuid.empty() || name.empty()) {
        return std::nullopt;
    }

    std::string const   personalOwnerId = sks::core::OwnerId::player(playerXuid);
    PlayerTeamIdQueryFn teamQueryFn;
    {
        std::shared_lock lock(mMutex);
        if (auto const idOpt = findLandIdByOwnerNameLocked(personalOwnerId, name); idOpt.has_value()) {
            return idOpt;
        }
        teamQueryFn = mPlayerTeamIdQueryFn;
    }

    if (!teamQueryFn) {
        return std::nullopt;
    }
    auto const teamIdOpt = teamQueryFn(playerXuid);
    if (!teamIdOpt.has_value() || teamIdOpt->empty()) {
        return std::nullopt;
    }

    std::shared_lock lock(mMutex);
    return findLandIdByOwnerNameLocked(*teamIdOpt, name);
}

bool LandService::hasEnvFlagAt(int32_t dimId, int32_t x, int32_t y, int32_t z, uint64_t envFlagBit) const {
    if (envFlagBit == 0 || (envFlagBit & ~flag::kEnvMask) != 0) {
        return false;
    }
    std::shared_lock lock(mMutex);
    auto const       landIdOpt = mSpatialIndex.queryLandIdAt(dimId, x, y, z);
    if (!landIdOpt.has_value()) {
        return true;
    }
    auto const landOpt = findLandLocked(*landIdOpt);
    if (!landOpt.has_value()) {
        return true;
    }
    return ((*landOpt)->envFlags & envFlagBit) != 0;
}

std::vector<int64_t> LandService::findOverlappingLandIds(
    AreaBounds const&      bounds,
    std::optional<int64_t> excludeAreaId
) const {
    AreaBounds const     norm = normalizeBounds(bounds);
    std::shared_lock     lock(mMutex);
    auto const           hits = mSpatialIndex.findOverlappingAreas(
        norm.dimId,
        norm.minX,
        norm.minY,
        norm.minZ,
        norm.maxX,
        norm.maxY,
        norm.maxZ,
        norm.is3d,
        excludeAreaId
    );
    std::vector<int64_t> result;
    result.reserve(hits.size());
    for (uint32_t areaIdx : hits) {
        auto const* entry = mSpatialIndex.getAreaByIndex(areaIdx);
        if (entry == nullptr || entry->alive == 0) {
            continue;
        }
        if (std::find(result.begin(), result.end(), entry->landId) == result.end()) {
            result.push_back(entry->landId);
        }
    }
    return result;
}

size_t LandService::landCount() const noexcept {
    std::shared_lock lock(mMutex);
    return mLandsById.size();
}

size_t LandService::areaCount() const noexcept {
    std::shared_lock lock(mMutex);
    return mSpatialIndex.areaCount();
}

size_t LandService::globalAreaCount(int32_t dimId) const noexcept {
    std::shared_lock lock(mMutex);
    return mSpatialIndex.globalAreaCount(dimId);
}

bool LandService::areInSameLandOrWild(
    int32_t dimId,
    int32_t ax,
    int32_t ay,
    int32_t az,
    int32_t bx,
    int32_t by,
    int32_t bz
) const noexcept {
    std::shared_lock lock(mMutex);
    auto const       landA = mSpatialIndex.queryLandIdAt(dimId, ax, ay, az);
    auto const       landB = mSpatialIndex.queryLandIdAt(dimId, bx, by, bz);
    return landA == landB;
}

// ===== Land CRUD =====

LandResult<int64_t> LandService::createLand(CreateLandParams const& params) {
    auto const ownerView = sks::core::OwnerId::parse(params.ownerId);
    if (!isValidLandOwnerKind(ownerView.kind)) {
        return {LandOpError::InvalidOwner, std::nullopt};
    }
    if (!validateName(params.name)) {
        return {LandOpError::InvalidName, std::nullopt};
    }
    AreaBounds const norm = normalizeBounds(params.bounds);
    if (isSideExceeded(norm, params.quota)) {
        return {LandOpError::AreaTooLarge, std::nullopt};
    }

    int64_t const areaBlocks = SpatialIndex::horizontalArea64(norm.minX, norm.minZ, norm.maxX, norm.maxZ);
    int64_t const nowSec     = nowSeconds();

    LandRecord  landToPersist{};
    AreaRecord  areaToPersist{};
    int64_t     newLandId = 0;
    std::string ownerCopy;

    {
        std::unique_lock lock(mMutex);

        if (!params.isOp && params.priority != 0) {
            return {LandOpError::PermissionDenied, std::nullopt};
        }
        int32_t const effectivePriority = params.isOp ? params.priority : 0;
        if (!validatePriority(effectivePriority, mConfig.defaults.minPriority, mConfig.defaults.maxPriority)) {
            return {LandOpError::InvalidPriority, std::nullopt};
        }

        if (hasOwnerNameLocked(params.ownerId, params.name)) {
            return {LandOpError::DuplicateName, std::nullopt};
        }

        if (!params.quota.unlimited) {
            if (params.quota.maxLands > 0
                && getOwnerLandCountLocked(params.ownerId) >= static_cast<size_t>(params.quota.maxLands)) {
                return {LandOpError::LimitLands, std::nullopt};
            }
            if (params.quota.maxBlocks > 0
                && satAddInt64(getOwnerBlocksLocked(params.ownerId), areaBlocks) > params.quota.maxBlocks) {
                return {LandOpError::LimitBlocks, std::nullopt};
            }
        }

        LandOpError const overlapErr = checkAreaOverlapLocked(0, norm, params.isOp, std::nullopt);
        if (overlapErr != LandOpError::Ok) {
            return {overlapErr, std::nullopt};
        }

        newLandId = ownerView.kind == OwnerKind::Server ? mRepo.allocateSystemLandId() : mRepo.allocatePlayerLandId();
        int64_t const newAreaId = mRepo.allocateAreaId();

        LandRecord record{};
        record.id              = newLandId;
        record.ownerId         = std::string{params.ownerId};
        record.ownerKind       = ownerView.kind;
        record.name            = std::string{params.name};
        record.priority        = effectivePriority;
        record.guestFlags      = flag::kDefaultGuestFlags;
        record.allyFlags       = flag::kDefaultAllyFlags;
        record.memberFlags     = flag::kDefaultMemberFlags;
        record.envFlags =
            ownerView.kind == OwnerKind::Server ? flag::kDefaultSystemEnvFlags : flag::kDefaultEnvFlags;
        record.adminTrustCount = 0;
        record.revision        = 1;
        record.createdAt       = nowSec;
        record.updatedAt       = nowSec;

        AreaEntry const entry = makeAreaEntry(newAreaId, newLandId, effectivePriority, norm);
        if (mSpatialIndex.addArea(entry) == 0) {
            return {LandOpError::InternalError, std::nullopt};
        }

        ownerCopy = record.ownerId;
        insertOwnerIndexLocked(ownerCopy, record.name, newLandId);
        addOwnerBlocksLocked(ownerCopy, areaBlocks);

        landToPersist.id          = record.id;
        landToPersist.ownerId     = record.ownerId;
        landToPersist.ownerKind   = record.ownerKind;
        landToPersist.name        = record.name;
        landToPersist.priority    = record.priority;
        landToPersist.guestFlags  = record.guestFlags;
        landToPersist.allyFlags   = record.allyFlags;
        landToPersist.memberFlags = record.memberFlags;
        landToPersist.envFlags    = record.envFlags;
        landToPersist.createdAt   = record.createdAt;
        landToPersist.updatedAt   = record.updatedAt;

        areaToPersist.id        = newAreaId;
        areaToPersist.landId    = newLandId;
        areaToPersist.bounds    = norm;
        areaToPersist.createdAt = nowSec;

        mLandsById.emplace(newLandId, std::move(record));
    }

    mRepo.createLandWithAreaAsync(landToPersist, areaToPersist);
    publishEvent(newLandId, std::move(ownerCopy), LandChangeAction::Created);
    return {LandOpError::Ok, newLandId};
}

LandOpError LandService::deleteLand(int64_t landId) {
    std::string ownerCopy;
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        ownerCopy = it->second.ownerId;
        std::string const nameCopy = it->second.name;

        int64_t const removedBlocks = computeLandBlocksLocked(landId);
        std::vector<int64_t> areaIds;
        if (auto const* indices = mSpatialIndex.getLandAreaIndices(landId); indices != nullptr) {
            areaIds.reserve(indices->size());
            for (uint32_t areaIdx : *indices) {
                auto const* entry = mSpatialIndex.getAreaByIndex(areaIdx);
                if (entry != nullptr && entry->alive != 0) {
                    areaIds.push_back(entry->areaId);
                }
            }
        }
        for (int64_t areaId : areaIds) {
            mSpatialIndex.removeArea(areaId);
        }

        removeOwnerIndexLocked(ownerCopy, nameCopy, landId);
        subtractOwnerBlocksLocked(ownerCopy, removedBlocks);
        erasePendingForLandLocked(landId);
        mLandsById.erase(it);
    }

    mRepo.deleteLandAsync(landId);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::Deleted);
    return LandOpError::Ok;
}

LandResult<size_t> LandService::deleteLandsByOwner(std::string_view ownerId) {
    std::vector<int64_t>      deletedIds;
    std::vector<PendingEvent> events;
    {
        std::unique_lock lock(mMutex);
        auto             ownerIt = mOwnerToLandIds.find(ownerId);
        if (ownerIt == mOwnerToLandIds.end() || ownerIt->second.empty()) {
            return {LandOpError::Ok, size_t{0}};
        }
        deletedIds = ownerIt->second;
        events.reserve(deletedIds.size());

        for (int64_t landId : deletedIds) {
            auto landIt = mLandsById.find(landId);
            if (landIt == mLandsById.end()) {
                continue;
            }
            std::string const ownerCopy = landIt->second.ownerId;
            std::string const nameCopy  = landIt->second.name;

            std::vector<int64_t> areaIds;
            if (auto const* indices = mSpatialIndex.getLandAreaIndices(landId); indices != nullptr) {
                areaIds.reserve(indices->size());
                for (uint32_t areaIdx : *indices) {
                    auto const* entry = mSpatialIndex.getAreaByIndex(areaIdx);
                    if (entry != nullptr && entry->alive != 0) {
                        areaIds.push_back(entry->areaId);
                    }
                }
            }
            for (int64_t areaId : areaIds) {
                mSpatialIndex.removeArea(areaId);
            }

            removeOwnerIndexLocked(ownerCopy, nameCopy, landId);
            erasePendingForLandLocked(landId);
            events.push_back(PendingEvent{landId, ownerCopy, LandChangeAction::Deleted});
            mLandsById.erase(landIt);
        }
        mOwnerTotalBlocks.erase(ownerId);
    }

    mRepo.deleteLandsBatchAsync(deletedIds);
    publishEvents(events);
    return {LandOpError::Ok, deletedIds.size()};
}

LandOpError LandService::renameLand(int64_t landId, std::string_view newName) {
    if (!validateName(newName)) {
        return LandOpError::InvalidName;
    }

    int64_t const nowSec = nowSeconds();
    std::string   ownerCopy;
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = it->second;
        if (land.name == newName) {
            return LandOpError::Ok;
        }
        if (hasOwnerNameLocked(land.ownerId, newName)) {
            return LandOpError::DuplicateName;
        }

        ownerCopy = land.ownerId;
        removeOwnerIndexLocked(ownerCopy, land.name, landId);
        land.name = std::string{newName};
        insertOwnerIndexLocked(ownerCopy, land.name, landId);
        ++land.revision;
        land.updatedAt = nowSec;
        erasePendingForLandLocked(landId);
    }

    mRepo.renameLandAsync(landId, newName, nowSec);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::Renamed);
    return LandOpError::Ok;
}

LandOpError LandService::setPriority(int64_t landId, int32_t priority, bool isOp) {
    if (!isOp) {
        return LandOpError::PermissionDenied;
    }

    int64_t const nowSec = nowSeconds();
    std::string   ownerCopy;
    {
        std::unique_lock lock(mMutex);
        if (!validatePriority(priority, mConfig.defaults.minPriority, mConfig.defaults.maxPriority)) {
            return LandOpError::InvalidPriority;
        }
        auto it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = it->second;
        if (land.priority == priority) {
            return LandOpError::Ok;
        }
        land.priority = priority;
        ++land.revision;
        land.updatedAt = nowSec;
        ownerCopy      = land.ownerId;
        mSpatialIndex.updateLandPriority(landId, priority);
        erasePendingForLandLocked(landId);
    }

    mRepo.updatePriorityAsync(landId, priority, nowSec);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::PriorityChanged);
    return LandOpError::Ok;
}

LandOpError LandService::setFlags(
    int64_t  landId,
    uint64_t guestFlags,
    uint64_t allyFlags,
    uint64_t memberFlags,
    uint64_t envFlags
) {
    uint64_t const cleanGuest  = guestFlags & flag::kRoleMask;
    uint64_t const cleanAlly   = allyFlags & flag::kRoleMask;
    uint64_t const cleanMember = memberFlags & flag::kRoleMask;
    uint64_t const cleanEnv    = envFlags & flag::kEnvMask;
    int64_t const  nowSec      = nowSeconds();
    std::string    ownerCopy;
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land       = it->second;
        land.guestFlags  = cleanGuest;
        land.allyFlags   = cleanAlly;
        land.memberFlags = cleanMember;
        land.envFlags    = cleanEnv;
        ++land.revision;
        land.updatedAt = nowSec;
        ownerCopy      = land.ownerId;
        erasePendingForLandLocked(landId);
    }

    mRepo.updateFlagsAsync(landId, cleanGuest, cleanAlly, cleanMember, cleanEnv, nowSec);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::FlagsChanged);
    return LandOpError::Ok;
}

// ===== Area CRUD =====

LandResult<int64_t> LandService::addArea(
    int64_t           landId,
    AreaBounds const& bounds,
    LandQuota const&  quota,
    bool              isOp
) {
    AreaBounds const norm = normalizeBounds(bounds);
    if (isSideExceeded(norm, quota)) {
        return {LandOpError::AreaTooLarge, std::nullopt};
    }

    int64_t const areaBlocks = SpatialIndex::horizontalArea64(norm.minX, norm.minZ, norm.maxX, norm.maxZ);
    int64_t const nowSec     = nowSeconds();
    AreaRecord    areaToPersist{};
    std::string   ownerCopy;

    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return {LandOpError::NotFound, std::nullopt};
        }
        auto& land = it->second;
        ownerCopy  = land.ownerId;

        if (!quota.unlimited) {
            if (quota.maxAreas > 0 && getLandAreaCountLocked(landId) >= static_cast<size_t>(quota.maxAreas)) {
                return {LandOpError::LimitAreas, std::nullopt};
            }
            if (quota.maxBlocks > 0
                && satAddInt64(getOwnerBlocksLocked(ownerCopy), areaBlocks) > quota.maxBlocks) {
                return {LandOpError::LimitBlocks, std::nullopt};
            }
        }

        // Forbids self-overlap within the same land even for OP; cross-land overlap is OP-only.
        LandOpError const overlapErr = checkAreaOverlapLocked(landId, norm, isOp, std::nullopt);
        if (overlapErr != LandOpError::Ok) {
            return {overlapErr, std::nullopt};
        }

        int64_t const   newAreaId = mRepo.allocateAreaId();
        AreaEntry const entry     = makeAreaEntry(newAreaId, landId, land.priority, norm);
        if (mSpatialIndex.addArea(entry) == 0) {
            return {LandOpError::InternalError, std::nullopt};
        }
        addOwnerBlocksLocked(ownerCopy, areaBlocks);
        ++land.revision;
        land.updatedAt = nowSec;
        erasePendingForLandLocked(landId);

        areaToPersist.id        = newAreaId;
        areaToPersist.landId    = landId;
        areaToPersist.bounds    = norm;
        areaToPersist.createdAt = nowSec;
    }

    mRepo.insertAreaAsync(areaToPersist);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::AreaAdded);
    return {LandOpError::Ok, areaToPersist.id};
}

LandOpError LandService::updateAreaBounds(
    int64_t           landId,
    int64_t           areaId,
    AreaBounds const& bounds,
    LandQuota const&  quota,
    bool              isOp
) {
    AreaBounds const norm = normalizeBounds(bounds);
    if (isSideExceeded(norm, quota)) {
        return LandOpError::AreaTooLarge;
    }

    int64_t const newBlocks = SpatialIndex::horizontalArea64(norm.minX, norm.minZ, norm.maxX, norm.maxZ);
    int64_t const nowSec    = nowSeconds();
    std::string   ownerCopy;

    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto const existingOpt = mSpatialIndex.getAreaById(areaId);
        if (!existingOpt.has_value() || existingOpt->landId != landId || existingOpt->alive == 0) {
            return LandOpError::AreaNotFound;
        }
        auto& land = it->second;
        ownerCopy  = land.ownerId;

        int64_t const oldBlocks =
            SpatialIndex::horizontalArea64(existingOpt->minX, existingOpt->minZ, existingOpt->maxX, existingOpt->maxZ);
        int64_t const projectedBlocks =
            satAddInt64(std::max<int64_t>(0, getOwnerBlocksLocked(ownerCopy) - oldBlocks), newBlocks);
        if (!quota.unlimited && quota.maxBlocks > 0 && projectedBlocks > quota.maxBlocks) {
            return LandOpError::LimitBlocks;
        }

        LandOpError const overlapErr = checkAreaOverlapLocked(landId, norm, isOp, areaId);
        if (overlapErr != LandOpError::Ok) {
            return overlapErr;
        }

        if (!mSpatialIndex.updateAreaBounds(areaId, norm)) {
            return LandOpError::AreaNotFound;
        }
        if (newBlocks >= oldBlocks) {
            addOwnerBlocksLocked(ownerCopy, newBlocks - oldBlocks);
        } else {
            subtractOwnerBlocksLocked(ownerCopy, oldBlocks - newBlocks);
        }
        ++land.revision;
        land.updatedAt = nowSec;
        erasePendingForLandLocked(landId);
    }

    mRepo.updateAreaBoundsAsync(landId, areaId, norm, nowSec);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::AreaUpdated);
    return LandOpError::Ok;
}

LandOpError LandService::removeArea(int64_t landId, int64_t areaId) {
    int64_t const nowSec = nowSeconds();
    std::string   ownerCopy;
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto const existingOpt = mSpatialIndex.getAreaById(areaId);
        if (!existingOpt.has_value() || existingOpt->landId != landId || existingOpt->alive == 0) {
            return LandOpError::AreaNotFound;
        }
        auto& land = it->second;
        ownerCopy  = land.ownerId;

        int64_t const oldBlocks =
            SpatialIndex::horizontalArea64(existingOpt->minX, existingOpt->minZ, existingOpt->maxX, existingOpt->maxZ);
        if (!mSpatialIndex.removeArea(areaId)) {
            return LandOpError::AreaNotFound;
        }
        subtractOwnerBlocksLocked(ownerCopy, oldBlocks);
        ++land.revision;
        land.updatedAt = nowSec;
        erasePendingForLandLocked(landId);
    }

    mRepo.deleteAreaAsync(landId, areaId, nowSec);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::AreaRemoved);
    return LandOpError::Ok;
}

// ===== Trust Management =====

LandOpError LandService::upsertTrust(int64_t landId, std::string_view targetId, TrustRole role) {
    auto const targetView = sks::core::OwnerId::parse(targetId);
    if (!isValidTrustTargetKind(targetView.kind)) {
        return LandOpError::InvalidTarget;
    }

    int64_t const nowSec = nowSeconds();
    std::string   ownerCopy;
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = it->second;
        if (land.ownerId == targetId) {
            return LandOpError::InvalidTarget;
        }
        if (!upsertTrustEntryLocked(land, targetId, role)) {
            return LandOpError::Ok;
        }
        ++land.revision;
        land.updatedAt = nowSec;
        ownerCopy      = land.ownerId;
        erasePendingForLandLocked(landId);
    }

    mRepo.upsertTrustAsync(landId, targetId, role, nowSec);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::TrustChanged);
    return LandOpError::Ok;
}

LandOpError LandService::removeTrust(int64_t landId, std::string_view targetId) {
    int64_t const nowSec = nowSeconds();
    std::string   ownerCopy;
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = it->second;
        if (!removeTrustEntryLocked(land, targetId)) {
            return LandOpError::NotFound;
        }
        ++land.revision;
        land.updatedAt = nowSec;
        ownerCopy      = land.ownerId;
        erasePendingForLandLocked(landId);
    }

    mRepo.removeTrustAsync(landId, targetId, nowSec);
    publishEvent(landId, std::move(ownerCopy), LandChangeAction::TrustChanged);
    return LandOpError::Ok;
}

// ===== 4 Transfer Paths (§6) =====

// Path 1: OP transfer (quota-exempt, no popup, checks only original owner's remaining lands for conflict).
LandOpError LandService::transferLandByOp(int64_t landId, std::string_view targetOwnerId) {
    auto const targetView = sks::core::OwnerId::parse(targetOwnerId);
    if (!isValidLandOwnerKind(targetView.kind)) {
        return LandOpError::InvalidOwner;
    }

    int64_t const     nowSec = nowSeconds();
    LandTransferEntry txEntry{};
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = it->second;
        if (land.ownerId == targetOwnerId) {
            return LandOpError::TransferSelf;
        }
        if (hasOwnerNameLocked(targetOwnerId, land.name)) {
            return LandOpError::TargetNameConflict;
        }
        if (hasConflictWithOriginalOwnerLocked(land, /*allowHigherPriorityServerSubArea=*/true)) {
            return LandOpError::Overlap;
        }

        std::string const removedTrust =
            executeOwnerTransferLocked(land, targetOwnerId, targetView.kind, land.name, nowSec);
        txEntry = LandTransferEntry{
            .landId              = land.id,
            .newOwnerId          = land.ownerId,
            .newName             = land.name,
            .removeTrustTargetId = removedTrust,
        };
    }

    mRepo.batchTransferOwnerAsync({txEntry}, nowSec);
    publishEvent(landId, std::move(txEntry.newOwnerId), LandChangeAction::OwnerChanged);
    return LandOpError::Ok;
}

// Path 2a: Personal -> Team direct transfer (no popup).
LandOpError LandService::transferPersonalToTeam(
    int64_t          landId,
    std::string_view actorXuid,
    std::string_view targetTeamId,
    LandQuota const& targetTeamQuota
) {
    if (actorXuid.empty()) {
        return LandOpError::PermissionDenied;
    }
    auto const targetView = sks::core::OwnerId::parse(targetTeamId);
    if (targetView.kind != OwnerKind::Team) {
        return LandOpError::InvalidOwner;
    }

    TeamRoleQueryFn roleFn;
    {
        std::shared_lock lock(mMutex);
        roleFn = mTeamRoleQueryFn;
    }
    if (!roleFn) {
        return LandOpError::PermissionDenied;
    }
    auto const roleOpt = roleFn(targetTeamId, actorXuid);
    if (!roleOpt.has_value() || *roleOpt < LandTeamRole::Officer) {
        return LandOpError::PermissionDenied;
    }

    int64_t const     nowSec = nowSeconds();
    LandTransferEntry txEntry{};
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = it->second;
        if (!sks::core::OwnerId::matchesPlayer(land.ownerId, actorXuid)) {
            return LandOpError::PermissionDenied;
        }
        if (land.ownerId == targetTeamId) {
            return LandOpError::TransferSelf;
        }
        if (hasOwnerNameLocked(targetTeamId, land.name)) {
            return LandOpError::TargetNameConflict;
        }
        if (hasConflictWithOriginalOwnerLocked(land, /*allowHigherPriorityServerSubArea=*/false)) {
            return LandOpError::Overlap;
        }
        int64_t const landAreas  = static_cast<int64_t>(getLandAreaCountLocked(land.id));
        int64_t const landBlocks = computeLandBlocksLocked(land.id);
        if (!checkTargetQuotaLocked(targetTeamId, landAreas, landBlocks, targetTeamQuota)) {
            return LandOpError::TargetQuotaExceeded;
        }

        std::string const removedTrust =
            executeOwnerTransferLocked(land, targetTeamId, OwnerKind::Team, land.name, nowSec);
        txEntry = LandTransferEntry{
            .landId              = land.id,
            .newOwnerId          = land.ownerId,
            .newName             = land.name,
            .removeTrustTargetId = removedTrust,
        };
    }

    mRepo.batchTransferOwnerAsync({txEntry}, nowSec);
    publishEvent(landId, std::move(txEntry.newOwnerId), LandChangeAction::OwnerChanged);
    return LandOpError::Ok;
}

// Path 2b: Team -> Personal direct transfer (no popup).
LandOpError LandService::transferTeamToPersonal(
    int64_t          landId,
    std::string_view actorXuid,
    std::string_view targetPlayerXuid,
    LandQuota const& targetPlayerQuota
) {
    if (actorXuid.empty()) {
        return LandOpError::PermissionDenied;
    }
    if (targetPlayerXuid.empty()) {
        return LandOpError::InvalidTarget;
    }
    std::string const targetOwnerId = sks::core::OwnerId::player(targetPlayerXuid);
    if (sks::core::OwnerId::parse(targetOwnerId).kind != OwnerKind::Player) {
        return LandOpError::InvalidTarget;
    }

    std::string     teamOwnerId;
    TeamRoleQueryFn roleFn;
    {
        std::shared_lock lock(mMutex);
        auto const       landOpt = findLandLocked(landId);
        if (!landOpt.has_value()) {
            return LandOpError::NotFound;
        }
        if ((*landOpt)->ownerKind != OwnerKind::Team) {
            return LandOpError::InvalidOwner;
        }
        teamOwnerId = (*landOpt)->ownerId;
        roleFn      = mTeamRoleQueryFn;
    }

    if (!roleFn) {
        return LandOpError::PermissionDenied;
    }
    auto const roleOpt = roleFn(teamOwnerId, actorXuid);
    if (!roleOpt.has_value() || *roleOpt != LandTeamRole::Owner) {
        return LandOpError::PermissionDenied;
    }

    int64_t const     nowSec = nowSeconds();
    LandTransferEntry txEntry{};
    {
        std::unique_lock lock(mMutex);
        auto             it = mLandsById.find(landId);
        if (it == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = it->second;
        // Re-verify owner didn't change between releasing shared_lock and acquiring unique_lock.
        if (land.ownerId != teamOwnerId || land.ownerKind != OwnerKind::Team) {
            return LandOpError::PermissionDenied;
        }
        if (hasOwnerNameLocked(targetOwnerId, land.name)) {
            return LandOpError::TargetNameConflict;
        }
        if (hasConflictWithOriginalOwnerLocked(land, /*allowHigherPriorityServerSubArea=*/false)) {
            return LandOpError::Overlap;
        }
        int64_t const landAreas  = static_cast<int64_t>(getLandAreaCountLocked(land.id));
        int64_t const landBlocks = computeLandBlocksLocked(land.id);
        if (!checkTargetQuotaLocked(targetOwnerId, landAreas, landBlocks, targetPlayerQuota)) {
            return LandOpError::TargetQuotaExceeded;
        }

        std::string const removedTrust =
            executeOwnerTransferLocked(land, targetOwnerId, OwnerKind::Player, land.name, nowSec);
        txEntry = LandTransferEntry{
            .landId              = land.id,
            .newOwnerId          = land.ownerId,
            .newName             = land.name,
            .removeTrustTargetId = removedTrust,
        };
    }

    mRepo.batchTransferOwnerAsync({txEntry}, nowSec);
    publishEvent(landId, std::move(txEntry.newOwnerId), LandChangeAction::OwnerChanged);
    return LandOpError::Ok;
}

// Path 3: Non-OP Player-to-Player 60s PendingTransfer.
LandResult<PendingTransfer> LandService::requestPlayerTransfer(
    int64_t          landId,
    std::string_view senderXuid,
    std::string_view targetXuid,
    int64_t          currentMillis
) {
    if (senderXuid.empty() || targetXuid.empty()) {
        return {LandOpError::InvalidTarget, std::nullopt};
    }
    if (senderXuid == targetXuid) {
        return {LandOpError::TransferSelf, std::nullopt};
    }

    std::string const targetOwnerId = sks::core::OwnerId::player(targetXuid);
    if (sks::core::OwnerId::parse(targetOwnerId).kind != OwnerKind::Player) {
        return {LandOpError::InvalidTarget, std::nullopt};
    }

    IsPlayerOnlineFn onlineFn;
    {
        std::shared_lock lock(mMutex);
        onlineFn = mIsPlayerOnlineFn;
    }
    if (onlineFn && !onlineFn(targetXuid)) {
        return {LandOpError::TargetOffline, std::nullopt};
    }

    std::unique_lock lock(mMutex);
    eraseExpiredPendingLocked(currentMillis);

    auto const it = mLandsById.find(landId);
    if (it == mLandsById.end()) {
        return {LandOpError::NotFound, std::nullopt};
    }
    auto const& land = it->second;
    if (!sks::core::OwnerId::matchesPlayer(land.ownerId, senderXuid)) {
        return {LandOpError::PermissionDenied, std::nullopt};
    }
    if (hasOwnerNameLocked(targetOwnerId, land.name)) {
        return {LandOpError::TargetNameConflict, std::nullopt};
    }
    if (hasConflictWithOriginalOwnerLocked(land, /*allowHigherPriorityServerSubArea=*/false)) {
        return {LandOpError::Overlap, std::nullopt};
    }
    if (mPendingByTarget.contains(targetXuid)) {
        return {LandOpError::PendingTransferExists, std::nullopt};
    }
    for (auto const& [pendingTarget, pending] : mPendingByTarget) {
        if (pending.landId == landId) {
            return {LandOpError::PendingTransferExists, std::nullopt};
        }
    }

    int64_t const expireSec = mConfig.defaults.transferExpireSeconds >= kMinTransferExpireSeconds
                                ? static_cast<int64_t>(mConfig.defaults.transferExpireSeconds)
                                : kDefaultTransferExpireSeconds;

    PendingTransfer pending{};
    pending.landId          = land.id;
    pending.landRevision    = land.revision;
    pending.fromOwnerId     = land.ownerId;
    pending.fromOwnerKind   = land.ownerKind;
    pending.toOwnerId       = targetOwnerId;
    pending.toOwnerKind     = OwnerKind::Player;
    pending.initiatorXuid   = std::string{senderXuid};
    pending.expiresAtMillis = satAddInt64(currentMillis, expireSec * kMillisPerSecond);

    mPendingByTarget.emplace(std::string{targetXuid}, pending);
    return {LandOpError::Ok, pending};
}

LandOpError LandService::acceptPendingTransfer(
    std::string_view targetXuid,
    LandQuota const& targetQuota,
    int64_t          currentMillis
) {
    if (targetXuid.empty()) {
        return LandOpError::InvalidTarget;
    }

    IsPlayerOnlineFn onlineFn;
    {
        std::shared_lock lock(mMutex);
        onlineFn = mIsPlayerOnlineFn;
    }
    if (onlineFn && !onlineFn(targetXuid)) {
        std::unique_lock lock(mMutex);
        mPendingByTarget.erase(targetXuid);
        return LandOpError::TargetOffline;
    }

    int64_t const     nowSec = nowSeconds();
    LandTransferEntry txEntry{};
    {
        std::unique_lock lock(mMutex);
        auto             pendingIt = mPendingByTarget.find(targetXuid);
        if (pendingIt == mPendingByTarget.end()) {
            return LandOpError::TransferNotFound;
        }
        PendingTransfer const pending = pendingIt->second;
        mPendingByTarget.erase(pendingIt);

        if (currentMillis >= pending.expiresAtMillis) {
            return LandOpError::TransferExpired;
        }

        auto landIt = mLandsById.find(pending.landId);
        if (landIt == mLandsById.end()) {
            return LandOpError::NotFound;
        }
        auto& land = landIt->second;
        if (land.ownerId != pending.fromOwnerId || land.ownerKind != pending.fromOwnerKind
            || land.revision != pending.landRevision) {
            erasePendingForLandLocked(pending.landId);
            return LandOpError::TransferExpired;
        }
        if (hasOwnerNameLocked(pending.toOwnerId, land.name)) {
            return LandOpError::TargetNameConflict;
        }
        if (hasConflictWithOriginalOwnerLocked(land, /*allowHigherPriorityServerSubArea=*/false)) {
            return LandOpError::Overlap;
        }
        int64_t const landAreas  = static_cast<int64_t>(getLandAreaCountLocked(land.id));
        int64_t const landBlocks = computeLandBlocksLocked(land.id);
        if (!checkTargetQuotaLocked(pending.toOwnerId, landAreas, landBlocks, targetQuota)) {
            return LandOpError::TargetQuotaExceeded;
        }

        std::string const removedTrust =
            executeOwnerTransferLocked(land, pending.toOwnerId, OwnerKind::Player, land.name, nowSec);
        txEntry = LandTransferEntry{
            .landId              = land.id,
            .newOwnerId          = land.ownerId,
            .newName             = land.name,
            .removeTrustTargetId = removedTrust,
        };
    }

    mRepo.batchTransferOwnerAsync({txEntry}, nowSec);
    publishEvent(txEntry.landId, std::move(txEntry.newOwnerId), LandChangeAction::OwnerChanged);
    return LandOpError::Ok;
}

LandOpError LandService::denyPendingTransfer(std::string_view targetXuid) {
    std::unique_lock lock(mMutex);
    auto const       it = mPendingByTarget.find(targetXuid);
    if (it == mPendingByTarget.end()) {
        return LandOpError::TransferNotFound;
    }
    mPendingByTarget.erase(it);
    return LandOpError::Ok;
}

std::optional<PendingTransfer> LandService::getPendingTransfer(
    std::string_view targetXuid,
    int64_t          currentMillis
) const {
    std::shared_lock lock(mMutex);
    auto const       it = mPendingByTarget.find(targetXuid);
    if (it == mPendingByTarget.end()) {
        return std::nullopt;
    }
    auto const& pending = it->second;
    if (currentMillis >= pending.expiresAtMillis) {
        return std::nullopt;
    }
    auto const landOpt = findLandLocked(pending.landId);
    if (!landOpt.has_value()) {
        return std::nullopt;
    }
    auto const* land = *landOpt;
    if (land->ownerId != pending.fromOwnerId || land->ownerKind != pending.fromOwnerKind
        || land->revision != pending.landRevision) {
        return std::nullopt;
    }
    return pending;
}

size_t LandService::cancelPendingTransferBySender(std::string_view senderXuid, int64_t landId) {
    std::unique_lock lock(mMutex);
    size_t           removed = 0;
    for (auto iter = mPendingByTarget.begin(); iter != mPendingByTarget.end();) {
        bool const matchSender = iter->second.initiatorXuid == senderXuid;
        bool const matchLand   = landId == 0 || iter->second.landId == landId;
        if (matchSender && matchLand) {
            iter = mPendingByTarget.erase(iter);
            ++removed;
            continue;
        }
        ++iter;
    }
    return removed;
}

size_t LandService::cancelPendingTransfersForLand(int64_t landId) {
    std::unique_lock lock(mMutex);
    return erasePendingForLandLocked(landId);
}

size_t LandService::cancelPendingTransfersForPlayer(std::string_view playerXuid) {
    if (playerXuid.empty()) {
        return 0;
    }
    std::unique_lock lock(mMutex);
    size_t           removed = 0;
    for (auto iter = mPendingByTarget.begin(); iter != mPendingByTarget.end();) {
        if (iter->first == playerXuid || iter->second.initiatorXuid == playerXuid) {
            iter = mPendingByTarget.erase(iter);
            ++removed;
            continue;
        }
        ++iter;
    }
    return removed;
}

size_t LandService::purgeExpiredPendingTransfers(int64_t currentMillis) {
    std::unique_lock lock(mMutex);
    return eraseExpiredPendingLocked(currentMillis);
}

// Path 4: Team disband passive transfer (t:<id> -> p:<ownerXuid>), quota-exempt with UTF-8-safe disambiguation.
LandResult<std::vector<DisbandTransferResult>> LandService::transferTeamLandsOnDisband(
    std::string_view teamId,
    std::string_view ownerXuid
) {
    if (sks::core::OwnerId::parse(teamId).kind != OwnerKind::Team) {
        return {LandOpError::InvalidOwner, std::nullopt};
    }
    if (ownerXuid.empty()) {
        return {LandOpError::InvalidTarget, std::nullopt};
    }
    std::string const targetOwnerId = sks::core::OwnerId::player(ownerXuid);
    if (sks::core::OwnerId::parse(targetOwnerId).kind != OwnerKind::Player) {
        return {LandOpError::InvalidTarget, std::nullopt};
    }

    int64_t const                      nowSec = nowSeconds();
    std::vector<LandTransferEntry>     txEntries;
    std::vector<DisbandTransferResult> results;
    std::vector<PendingEvent>          events;
    {
        std::unique_lock lock(mMutex);
        auto             ownerIt = mOwnerToLandIds.find(teamId);
        if (ownerIt == mOwnerToLandIds.end() || ownerIt->second.empty()) {
            return {LandOpError::Ok, results};
        }

        // Copy list because executeOwnerTransferLocked mutates mOwnerToLandIds.
        std::vector<int64_t> const landIds = ownerIt->second;
        txEntries.reserve(landIds.size());
        results.reserve(landIds.size());
        events.reserve(landIds.size() * 2);

        for (int64_t landId : landIds) {
            auto landIt = mLandsById.find(landId);
            if (landIt == mLandsById.end()) {
                continue;
            }
            auto&             land    = landIt->second;
            std::string const oldName = land.name;
            std::string       newName = oldName;
            bool              renamed = false;
            if (hasOwnerNameLocked(targetOwnerId, newName)) {
                newName = makeUniqueDisambiguatedNameLocked(targetOwnerId, oldName, landId);
                renamed = true;
            }

            std::string const removedTrust =
                executeOwnerTransferLocked(land, targetOwnerId, OwnerKind::Player, newName, nowSec);

            txEntries.push_back(
                LandTransferEntry{
                    .landId              = landId,
                    .newOwnerId          = targetOwnerId,
                    .newName             = newName,
                    .removeTrustTargetId = removedTrust,
                }
            );
            results.push_back(
                DisbandTransferResult{
                    .landId  = landId,
                    .oldName = oldName,
                    .newName = newName,
                    .renamed = renamed,
                }
            );
            events.push_back(PendingEvent{landId, targetOwnerId, LandChangeAction::OwnerChanged});
            if (renamed) {
                events.push_back(PendingEvent{landId, targetOwnerId, LandChangeAction::Renamed});
            }
        }
    }

    mRepo.batchTransferOwnerAsync(txEntries, nowSec);
    publishEvents(events);
    return {LandOpError::Ok, std::move(results)};
}

// ===== Private Helpers =====

void LandService::publishEvents(std::vector<PendingEvent> const& events) noexcept {
    if (events.empty()) {
        return;
    }
    try {
        auto& bus = ll::event::EventBus::getInstance();
        for (auto const& ev : events) {
            bus.publish(LandChangedEvent{ev.landId, ev.ownerId, ev.action});
        }
    } catch (...) {}
}

void LandService::publishEvent(int64_t landId, std::string ownerId, LandChangeAction action) noexcept {
    try {
        ll::event::EventBus::getInstance().publish(LandChangedEvent{landId, std::move(ownerId), action});
    } catch (...) {}
}

bool LandService::hasOwnerNameLocked(std::string_view ownerId, std::string_view name) const noexcept {
    return findLandIdByOwnerNameLocked(ownerId, name).has_value();
}

void LandService::insertOwnerIndexLocked(std::string_view ownerId, std::string_view name, int64_t landId) {
    auto ownerIt = mOwnerToLandIds.find(ownerId);
    if (ownerIt == mOwnerToLandIds.end()) {
        mOwnerToLandIds.emplace(std::string{ownerId}, std::vector<int64_t>{landId});
    } else {
        ownerIt->second.push_back(landId);
    }

    auto nameMapIt = mOwnerNameToLandId.find(ownerId);
    if (nameMapIt == mOwnerNameToLandId.end()) {
        phmap::flat_hash_map<std::string, int64_t, StringHash, std::equal_to<>> inner;
        inner.emplace(std::string{name}, landId);
        mOwnerNameToLandId.emplace(std::string{ownerId}, std::move(inner));
    } else {
        nameMapIt->second.insert_or_assign(std::string{name}, landId);
    }
}

void LandService::removeOwnerIndexLocked(std::string_view ownerId, std::string_view name, int64_t landId) {
    if (auto ownerIt = mOwnerToLandIds.find(ownerId); ownerIt != mOwnerToLandIds.end()) {
        auto& ids = ownerIt->second;
        for (size_t i = 0; i < ids.size(); ++i) {
            if (ids[i] == landId) {
                ids[i] = ids.back();
                ids.pop_back();
                break;
            }
        }
        if (ids.empty()) {
            mOwnerToLandIds.erase(ownerIt);
        }
    }

    if (auto nameMapIt = mOwnerNameToLandId.find(ownerId); nameMapIt != mOwnerNameToLandId.end()) {
        auto innerIt = nameMapIt->second.find(name);
        if (innerIt != nameMapIt->second.end() && innerIt->second == landId) {
            nameMapIt->second.erase(innerIt);
        }
        if (nameMapIt->second.empty()) {
            mOwnerNameToLandId.erase(nameMapIt);
        }
    }
}

void LandService::addOwnerBlocksLocked(std::string_view ownerId, int64_t delta) {
    if (delta <= 0) {
        return;
    }
    auto it = mOwnerTotalBlocks.find(ownerId);
    if (it == mOwnerTotalBlocks.end()) {
        mOwnerTotalBlocks.emplace(std::string{ownerId}, delta);
    } else {
        it->second = satAddInt64(it->second, delta);
    }
}

void LandService::subtractOwnerBlocksLocked(std::string_view ownerId, int64_t delta) {
    if (delta <= 0) {
        return;
    }
    auto it = mOwnerTotalBlocks.find(ownerId);
    if (it == mOwnerTotalBlocks.end()) {
        return;
    }
    it->second = it->second > delta ? it->second - delta : 0;
    if (it->second == 0 && !mOwnerToLandIds.contains(ownerId)) {
        mOwnerTotalBlocks.erase(it);
    }
}

int64_t LandService::getOwnerBlocksLocked(std::string_view ownerId) const noexcept {
    auto const it = mOwnerTotalBlocks.find(ownerId);
    return it != mOwnerTotalBlocks.end() ? it->second : 0;
}

size_t LandService::getOwnerLandCountLocked(std::string_view ownerId) const noexcept {
    auto const it = mOwnerToLandIds.find(ownerId);
    return it != mOwnerToLandIds.end() ? it->second.size() : 0;
}

int64_t LandService::computeLandBlocksLocked(int64_t landId) const noexcept {
    auto const* indices = mSpatialIndex.getLandAreaIndices(landId);
    if (indices == nullptr) {
        return 0;
    }
    int64_t total = 0;
    for (uint32_t areaIdx : *indices) {
        auto const* entry = mSpatialIndex.getAreaByIndex(areaIdx);
        if (entry != nullptr && entry->alive != 0) {
            total = satAddInt64(
                total,
                SpatialIndex::horizontalArea64(entry->minX, entry->minZ, entry->maxX, entry->maxZ)
            );
        }
    }
    return total;
}

size_t LandService::getLandAreaCountLocked(int64_t landId) const noexcept {
    auto const* indices = mSpatialIndex.getLandAreaIndices(landId);
    return indices != nullptr ? indices->size() : 0;
}

LandOpError LandService::checkAreaOverlapLocked(
    int64_t                targetLandId,
    AreaBounds const&      norm,
    bool                   allowCrossOwnerNesting,
    std::optional<int64_t> excludeAreaId
) const {
    auto const hits = mSpatialIndex.findOverlappingAreas(
        norm.dimId,
        norm.minX,
        norm.minY,
        norm.minZ,
        norm.maxX,
        norm.maxY,
        norm.maxZ,
        norm.is3d,
        excludeAreaId
    );
    for (uint32_t areaIdx : hits) {
        auto const* entry = mSpatialIndex.getAreaByIndex(areaIdx);
        if (entry == nullptr || entry->alive == 0) {
            continue;
        }
        // Self-overlap within the same Land is ALWAYS forbidden (even for OP).
        if (targetLandId != 0 && entry->landId == targetLandId) {
            return LandOpError::SameLandOverlap;
        }
        if (!allowCrossOwnerNesting) {
            return LandOpError::Overlap;
        }
    }
    return LandOpError::Ok;
}

bool LandService::hasConflictWithOriginalOwnerLocked(
    LandRecord const& land,
    bool              allowHigherPriorityServerSubArea
) const {
    auto const* indices = mSpatialIndex.getLandAreaIndices(land.id);
    if (indices == nullptr) {
        return false;
    }

    for (uint32_t areaIdx : *indices) {
        auto const* area = mSpatialIndex.getAreaByIndex(areaIdx);
        if (area == nullptr || area->alive == 0) {
            continue;
        }
        auto const hits = mSpatialIndex.findOverlappingAreas(
            area->dimId,
            area->minX,
            area->minY,
            area->minZ,
            area->maxX,
            area->maxY,
            area->maxZ,
            area->is3d,
            area->areaId
        );
        for (uint32_t hitIdx : hits) {
            auto const* otherArea = mSpatialIndex.getAreaByIndex(hitIdx);
            if (otherArea == nullptr || otherArea->alive == 0 || otherArea->landId == land.id) {
                continue;
            }
            auto const otherLandOpt = findLandLocked(otherArea->landId);
            if (!otherLandOpt.has_value()) {
                continue;
            }
            auto const* otherLand = *otherLandOpt;
            if (otherLand->ownerId != land.ownerId) {
                continue;
            }
            if (allowHigherPriorityServerSubArea && land.ownerKind == OwnerKind::Server
                && otherLand->ownerKind == OwnerKind::Server && land.priority > otherLand->priority) {
                continue;
            }
            return true;
        }
    }
    return false;
}

bool LandService::checkTargetQuotaLocked(
    std::string_view targetOwnerId,
    int64_t          landAreaCount,
    int64_t          landBlocks,
    LandQuota const& quota
) const noexcept {
    if (quota.unlimited) {
        return true;
    }
    if (quota.maxLands > 0 && getOwnerLandCountLocked(targetOwnerId) >= static_cast<size_t>(quota.maxLands)) {
        return false;
    }
    if (quota.maxAreas > 0 && landAreaCount > quota.maxAreas) {
        return false;
    }
    if (quota.maxBlocks > 0 && satAddInt64(getOwnerBlocksLocked(targetOwnerId), landBlocks) > quota.maxBlocks) {
        return false;
    }
    return true;
}

bool LandService::upsertTrustEntryLocked(LandRecord& land, std::string_view targetId, TrustRole role) {
    if (!land.trusted) {
        land.trusted = std::make_unique<FlatTrustMap>();
    }
    auto it = land.trusted->find(targetId);
    if (it != land.trusted->end()) {
        if (it->second == role) {
            return false;
        }
        if (it->second == TrustRole::Admin && role != TrustRole::Admin) {
            if (land.adminTrustCount > 0) {
                --land.adminTrustCount;
            }
        } else if (it->second != TrustRole::Admin && role == TrustRole::Admin) {
            if (land.adminTrustCount < std::numeric_limits<uint16_t>::max()) {
                ++land.adminTrustCount;
            }
        }
        it->second = role;
        return true;
    }

    land.trusted->emplace(std::string{targetId}, role);
    if (role == TrustRole::Admin && land.adminTrustCount < std::numeric_limits<uint16_t>::max()) {
        ++land.adminTrustCount;
    }
    return true;
}

bool LandService::removeTrustEntryLocked(LandRecord& land, std::string_view targetId) {
    if (!land.trusted) {
        return false;
    }
    auto it = land.trusted->find(targetId);
    if (it == land.trusted->end()) {
        return false;
    }
    if (it->second == TrustRole::Admin && land.adminTrustCount > 0) {
        --land.adminTrustCount;
    }
    land.trusted->erase(it);
    return true;
}

size_t LandService::erasePendingForLandLocked(int64_t landId) {
    size_t removed = 0;
    for (auto iter = mPendingByTarget.begin(); iter != mPendingByTarget.end();) {
        if (iter->second.landId == landId) {
            iter = mPendingByTarget.erase(iter);
            ++removed;
            continue;
        }
        ++iter;
    }
    return removed;
}

size_t LandService::eraseExpiredPendingLocked(int64_t currentMillis) {
    size_t removed = 0;
    for (auto iter = mPendingByTarget.begin(); iter != mPendingByTarget.end();) {
        auto const& pending = iter->second;
        bool        stale   = currentMillis >= pending.expiresAtMillis;
        if (!stale) {
            auto const landOpt = findLandLocked(pending.landId);
            if (!landOpt.has_value()) {
                stale = true;
            } else {
                auto const* land = *landOpt;
                stale = land->ownerId != pending.fromOwnerId || land->ownerKind != pending.fromOwnerKind
                     || land->revision != pending.landRevision;
            }
        }
        if (stale) {
            iter = mPendingByTarget.erase(iter);
            ++removed;
            continue;
        }
        ++iter;
    }
    return removed;
}

std::string LandService::makeUniqueDisambiguatedNameLocked(
    std::string_view targetOwnerId,
    std::string_view baseName,
    int64_t          landId
) const {
    std::string candidate = disambiguateLandName(baseName, landId, kMaxNameChars, kMaxNameBytes);
    if (!hasOwnerNameLocked(targetOwnerId, candidate)) {
        return candidate;
    }

    // Extremely rare fallback if owner already has a land matching "<truncated>_<landId>".
    for (int32_t attempt = 1; attempt <= 999; ++attempt) {
        std::string suffix = "_";
        suffix += std::to_string(landId);
        suffix += "_";
        suffix += std::to_string(attempt);
        if (suffix.size() >= kMaxNameChars || suffix.size() >= kMaxNameBytes) {
            break;
        }
        std::string alt = truncateUtf8(baseName, kMaxNameChars - suffix.size(), kMaxNameBytes - suffix.size());
        alt += suffix;
        if (!hasOwnerNameLocked(targetOwnerId, alt)) {
            return alt;
        }
    }
    return truncateUtf8(std::to_string(landId), kMaxNameChars, kMaxNameBytes);
}

std::string LandService::executeOwnerTransferLocked(
    LandRecord&      land,
    std::string_view newOwnerId,
    OwnerKind        newOwnerKind,
    std::string_view newName,
    int64_t          updatedAt
) {
    std::string const oldOwnerId = land.ownerId;
    std::string const oldName    = land.name;
    int64_t const     landBlocks = computeLandBlocksLocked(land.id);

    removeOwnerIndexLocked(oldOwnerId, oldName, land.id);
    subtractOwnerBlocksLocked(oldOwnerId, landBlocks);

    land.ownerId   = std::string{newOwnerId};
    land.ownerKind = newOwnerKind;
    land.name      = std::string{newName};
    ++land.revision;
    land.updatedAt = updatedAt;

    insertOwnerIndexLocked(land.ownerId, land.name, land.id);
    addOwnerBlocksLocked(land.ownerId, landBlocks);

    std::string removedTrust;
    if (removeTrustEntryLocked(land, newOwnerId)) {
        removedTrust = std::string{newOwnerId};
    }

    erasePendingForLandLocked(land.id);
    return removedTrust;
}

std::optional<LandRecord const*> LandService::findLandLocked(int64_t landId) const noexcept {
    auto const it = mLandsById.find(landId);
    if (it == mLandsById.end()) {
        return std::nullopt;
    }
    return &it->second;
}

std::optional<int64_t> LandService::findLandIdByOwnerNameLocked(
    std::string_view ownerId,
    std::string_view name
) const noexcept {
    auto const ownerIt = mOwnerNameToLandId.find(ownerId);
    if (ownerIt == mOwnerNameToLandId.end()) {
        return std::nullopt;
    }
    auto const nameIt = ownerIt->second.find(name);
    if (nameIt == ownerIt->second.end()) {
        return std::nullopt;
    }
    return nameIt->second;
}

} // namespace sks::lands
