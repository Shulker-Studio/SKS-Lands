#include "spatial/SpatialIndex.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace sks::lands {

namespace {

void normalizeBounds(
    int32_t& minX,
    int32_t& minY,
    int32_t& minZ,
    int32_t& maxX,
    int32_t& maxY,
    int32_t& maxZ
) noexcept {
    if (minX > maxX) std::swap(minX, maxX);
    if (minY > maxY) std::swap(minY, maxY);
    if (minZ > maxZ) std::swap(minZ, maxZ);
}

void insertUnique(std::vector<uint32_t>& vec, uint32_t value) {
    if (std::find(vec.begin(), vec.end(), value) == vec.end()) {
        vec.push_back(value);
    }
}

void eraseSwapPop(std::vector<uint32_t>& vec, uint32_t value) noexcept {
    for (size_t i = 0; i < vec.size(); ++i) {
        if (vec[i] == value) {
            vec[i] = vec.back();
            vec.pop_back();
            return;
        }
    }
}

} // namespace

SpatialIndex::SpatialIndex(int32_t globalAreaChunkThreshold)
: mGlobalAreaChunkThreshold(std::max<int32_t>(0, globalAreaChunkThreshold)) {
    // Permanently reserve mAreas[0] as the invalid sentinel.
    mAreas.emplace_back();
}

void SpatialIndex::setGlobalAreaChunkThreshold(int32_t threshold) noexcept {
    mGlobalAreaChunkThreshold = std::max<int32_t>(0, threshold);
}

int32_t SpatialIndex::globalAreaChunkThreshold() const noexcept { return mGlobalAreaChunkThreshold; }

int64_t SpatialIndex::horizontalArea64(int32_t minX, int32_t minZ, int32_t maxX, int32_t maxZ) noexcept {
    if (minX > maxX || minZ > maxZ) {
        return 0;
    }
    int64_t const     dx   = static_cast<int64_t>(maxX) - static_cast<int64_t>(minX) + 1;
    int64_t const     dz   = static_cast<int64_t>(maxZ) - static_cast<int64_t>(minZ) + 1;
    constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
    if (dx > kMax / dz) {
        return kMax;
    }
    return dx * dz;
}

int64_t SpatialIndex::volume64(AreaEntry const& entry) noexcept {
    int64_t const areaXZ = horizontalArea64(entry.minX, entry.minZ, entry.maxX, entry.maxZ);
    if (entry.is3d == 0) {
        return areaXZ;
    }
    int64_t const dy = static_cast<int64_t>(entry.maxY) - static_cast<int64_t>(entry.minY) + 1;
    if (dy <= 0 || areaXZ <= 0) {
        return 0;
    }
    constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
    if (areaXZ > kMax / dy) {
        return kMax;
    }
    return areaXZ * dy;
}

int64_t SpatialIndex::chunkCount64(int32_t minX, int32_t minZ, int32_t maxX, int32_t maxZ) noexcept {
    int64_t const minCx = static_cast<int64_t>(blockToChunk(minX));
    int64_t const maxCx = static_cast<int64_t>(blockToChunk(maxX));
    int64_t const minCz = static_cast<int64_t>(blockToChunk(minZ));
    int64_t const maxCz = static_cast<int64_t>(blockToChunk(maxZ));
    return (maxCx - minCx + 1) * (maxCz - minCz + 1);
}

bool SpatialIndex::containsPoint(AreaEntry const& entry, int32_t dimId, int32_t x, int32_t y, int32_t z) noexcept {
    if (entry.alive == 0 || entry.dimId != dimId) {
        return false;
    }
    if (x < entry.minX || x > entry.maxX || z < entry.minZ || z > entry.maxZ) {
        return false;
    }
    if (entry.is3d != 0 && (y < entry.minY || y > entry.maxY)) {
        return false;
    }
    return true;
}

bool SpatialIndex::intersects(AreaEntry const& a, AreaEntry const& b) noexcept {
    if (a.dimId != b.dimId) {
        return false;
    }
    if (a.minX > b.maxX || a.maxX < b.minX || a.minZ > b.maxZ || a.maxZ < b.minZ) {
        return false;
    }
    if (a.is3d == 1 && b.is3d == 1) {
        if (a.minY > b.maxY || a.maxY < b.minY) {
            return false;
        }
    }
    return true;
}

bool SpatialIndex::isBetterCandidate(AreaEntry const& cand, AreaEntry const& best) noexcept {
    if (cand.priority != best.priority) {
        return cand.priority > best.priority;
    }
    int64_t const candAreaXZ = horizontalArea64(cand.minX, cand.minZ, cand.maxX, cand.maxZ);
    int64_t const bestAreaXZ = horizontalArea64(best.minX, best.minZ, best.maxX, best.maxZ);
    if (candAreaXZ != bestAreaXZ) {
        return candAreaXZ < bestAreaXZ;
    }
    if (cand.is3d != best.is3d) {
        return cand.is3d > best.is3d;
    }
    int64_t const candVol = volume64(cand);
    int64_t const bestVol = volume64(best);
    if (candVol != bestVol) {
        return candVol < bestVol;
    }
    // Same areaXZ and equal saturated volume on extreme 3D boxes: break ties by exact height.
    if (cand.is3d == 1) {
        int64_t const candDy = static_cast<int64_t>(cand.maxY) - static_cast<int64_t>(cand.minY) + 1;
        int64_t const bestDy = static_cast<int64_t>(best.maxY) - static_cast<int64_t>(best.minY) + 1;
        if (candDy != bestDy) {
            return candDy < bestDy;
        }
    }
    if (cand.landId != best.landId) {
        return cand.landId > best.landId;
    }
    return cand.areaId > best.areaId;
}

bool SpatialIndex::isGlobalForBounds(int32_t minX, int32_t minZ, int32_t maxX, int32_t maxZ) const noexcept {
    return chunkCount64(minX, minZ, maxX, maxZ) > static_cast<int64_t>(mGlobalAreaChunkThreshold);
}

DimSpatialData const* SpatialIndex::findDim(int32_t dimId) const noexcept {
    if (isVanillaDim(dimId)) {
        return &mVanillaDims[static_cast<size_t>(dimId)];
    }
    auto const iter = mCustomDims.find(dimId);
    return iter != mCustomDims.end() ? &iter->second : nullptr;
}

DimSpatialData* SpatialIndex::findDimMut(int32_t dimId) noexcept {
    if (isVanillaDim(dimId)) {
        return &mVanillaDims[static_cast<size_t>(dimId)];
    }
    auto const iter = mCustomDims.find(dimId);
    return iter != mCustomDims.end() ? &iter->second : nullptr;
}

DimSpatialData& SpatialIndex::getOrCreateDim(int32_t dimId) {
    if (isVanillaDim(dimId)) {
        return mVanillaDims[static_cast<size_t>(dimId)];
    }
    return mCustomDims[dimId];
}

uint32_t SpatialIndex::allocateAreaSlot() {
    if (!mFreeAreaSlots.empty()) {
        uint32_t const idx = mFreeAreaSlots.back();
        mFreeAreaSlots.pop_back();
        return idx;
    }
    auto const idx = static_cast<uint32_t>(mAreas.size());
    mAreas.emplace_back();
    return idx;
}

void SpatialIndex::releaseAreaSlot(uint32_t areaIdx) noexcept {
    if (areaIdx == 0 || areaIdx >= mAreas.size()) {
        return;
    }
    mAreas[areaIdx] = AreaEntry{};
    mFreeAreaSlots.push_back(areaIdx);
}

uint32_t SpatialIndex::allocateOverflowSlot() {
    if (!mFreeOverflowSlots.empty()) {
        uint32_t const poolIdx = mFreeOverflowSlots.back();
        mFreeOverflowSlots.pop_back();
        return poolIdx;
    }
    auto const poolIdx = static_cast<uint32_t>(mOverflowPool.size());
    mOverflowPool.emplace_back();
    return poolIdx;
}

void SpatialIndex::releaseOverflowSlot(uint32_t poolIdx) noexcept {
    if (poolIdx >= mOverflowPool.size()) {
        return;
    }
    mOverflowPool[poolIdx].clear(); // Retain capacity for reuse
    mFreeOverflowSlots.push_back(poolIdx);
}

void SpatialIndex::insertIntoBucket(DimSpatialData& dim, uint64_t chunkKey, uint32_t areaIdx) {
    auto const iter = dim.chunks.find(chunkKey);
    if (iter == dim.chunks.end()) {
        dim.chunks.emplace(chunkKey, BucketSlot::makeSingle(areaIdx));
        return;
    }

    BucketSlot& slot = iter->second;
    if (slot.isEmpty()) {
        slot = BucketSlot::makeSingle(areaIdx);
        return;
    }

    if (!slot.isOverflow()) {
        uint32_t const existing = slot.index();
        if (existing == areaIdx) {
            return; // Idempotent dedup
        }
        uint32_t const poolIdx = allocateOverflowSlot();
        auto&          vec     = mOverflowPool[poolIdx];
        vec.push_back(existing);
        vec.push_back(areaIdx);
        slot = BucketSlot::makeOverflow(poolIdx);
        return;
    }

    insertUnique(mOverflowPool[slot.index()], areaIdx);
}

void SpatialIndex::removeFromBucket(DimSpatialData& dim, uint64_t chunkKey, uint32_t areaIdx) noexcept {
    auto const iter = dim.chunks.find(chunkKey);
    if (iter == dim.chunks.end()) {
        return;
    }

    BucketSlot& slot = iter->second;
    if (slot.isEmpty()) {
        dim.chunks.erase(iter);
        return;
    }

    if (!slot.isOverflow()) {
        if (slot.index() == areaIdx) {
            dim.chunks.erase(iter);
        }
        return;
    }

    uint32_t const poolIdx = slot.index();
    auto&          vec     = mOverflowPool[poolIdx];
    eraseSwapPop(vec, areaIdx);

    if (vec.empty()) {
        releaseOverflowSlot(poolIdx);
        dim.chunks.erase(iter);
    } else if (vec.size() == 1) {
        // 2 -> 1 downgrade: preserve survivor and recycle overflow slot.
        uint32_t const survivor = vec.front();
        releaseOverflowSlot(poolIdx);
        slot = BucketSlot::makeSingle(survivor);
    }
}

void SpatialIndex::insertIntoContainer(uint32_t areaIdx, AreaEntry const& entry) {
    DimSpatialData& dim = getOrCreateDim(entry.dimId);
    if (entry.isGlobal != 0) {
        insertUnique(dim.globalAreas, areaIdx);
        return;
    }

    int32_t const minCx = blockToChunk(entry.minX);
    int32_t const maxCx = blockToChunk(entry.maxX);
    int32_t const minCz = blockToChunk(entry.minZ);
    int32_t const maxCz = blockToChunk(entry.maxZ);
    for (int32_t cx = minCx; cx <= maxCx; ++cx) {
        for (int32_t cz = minCz; cz <= maxCz; ++cz) {
            insertIntoBucket(dim, encodeChunkKey(cx, cz), areaIdx);
        }
    }
}

void SpatialIndex::removeFromContainer(
    uint32_t areaIdx,
    int32_t  dimId,
    int32_t  minX,
    int32_t  minZ,
    int32_t  maxX,
    int32_t  maxZ,
    uint8_t  isGlobal
) noexcept {
    DimSpatialData* dim = findDimMut(dimId);
    if (dim == nullptr) {
        return;
    }

    if (isGlobal != 0) {
        eraseSwapPop(dim->globalAreas, areaIdx);
    } else {
        int32_t const minCx = blockToChunk(minX);
        int32_t const maxCx = blockToChunk(maxX);
        int32_t const minCz = blockToChunk(minZ);
        int32_t const maxCz = blockToChunk(maxZ);
        for (int32_t cx = minCx; cx <= maxCx; ++cx) {
            for (int32_t cz = minCz; cz <= maxCz; ++cz) {
                removeFromBucket(*dim, encodeChunkKey(cx, cz), areaIdx);
            }
        }
    }

    if (!isVanillaDim(dimId) && dim->chunks.empty() && dim->globalAreas.empty()) {
        mCustomDims.erase(dimId);
    }
}

uint32_t SpatialIndex::addArea(AreaEntry entry) {
    if (mAreasById.find(entry.areaId) != mAreasById.end()) {
        return 0;
    }

    normalizeBounds(entry.minX, entry.minY, entry.minZ, entry.maxX, entry.maxY, entry.maxZ);
    entry.is3d     = entry.is3d != 0 ? uint8_t{1} : uint8_t{0};
    entry.isGlobal = isGlobalForBounds(entry.minX, entry.minZ, entry.maxX, entry.maxZ) ? uint8_t{1} : uint8_t{0};
    entry.alive    = 1;
    std::fill(std::begin(entry.pad), std::end(entry.pad), uint8_t{0});

    uint32_t const areaIdx = allocateAreaSlot();
    mAreas[areaIdx]        = entry;

    insertIntoContainer(areaIdx, mAreas[areaIdx]);
    mAreasById.emplace(entry.areaId, areaIdx);
    mLandToAreaIndices[entry.landId].push_back(areaIdx);
    return areaIdx;
}

bool SpatialIndex::removeArea(int64_t areaId) {
    auto const iter = mAreasById.find(areaId);
    if (iter == mAreasById.end()) {
        return false;
    }

    uint32_t const  areaIdx = iter->second;
    AreaEntry const entry   = mAreas[areaIdx];

    removeFromContainer(areaIdx, entry.dimId, entry.minX, entry.minZ, entry.maxX, entry.maxZ, entry.isGlobal);

    mAreasById.erase(iter);
    auto const landIter = mLandToAreaIndices.find(entry.landId);
    if (landIter != mLandToAreaIndices.end()) {
        eraseSwapPop(landIter->second, areaIdx);
        if (landIter->second.empty()) {
            mLandToAreaIndices.erase(landIter);
        }
    }

    releaseAreaSlot(areaIdx);
    return true;
}

bool SpatialIndex::updateAreaBounds(
    int64_t areaId,
    int32_t dimId,
    int32_t minX,
    int32_t minY,
    int32_t minZ,
    int32_t maxX,
    int32_t maxY,
    int32_t maxZ,
    uint8_t is3d
) {
    auto const iter = mAreasById.find(areaId);
    if (iter == mAreasById.end()) {
        return false;
    }

    uint32_t const  areaIdx  = iter->second;
    AreaEntry const oldEntry = mAreas[areaIdx];

    // Remove using the old dimId and persisted old isGlobal.
    removeFromContainer(
        areaIdx,
        oldEntry.dimId,
        oldEntry.minX,
        oldEntry.minZ,
        oldEntry.maxX,
        oldEntry.maxZ,
        oldEntry.isGlobal
    );

    normalizeBounds(minX, minY, minZ, maxX, maxY, maxZ);

    AreaEntry updated = oldEntry;
    updated.dimId     = dimId;
    updated.minX      = minX;
    updated.minY      = minY;
    updated.minZ      = minZ;
    updated.maxX      = maxX;
    updated.maxY      = maxY;
    updated.maxZ      = maxZ;
    updated.is3d      = is3d != 0 ? uint8_t{1} : uint8_t{0};
    updated.isGlobal  = isGlobalForBounds(minX, minZ, maxX, maxZ) ? uint8_t{1} : uint8_t{0};
    mAreas[areaIdx]   = updated;

    insertIntoContainer(areaIdx, mAreas[areaIdx]);
    return true;
}

bool SpatialIndex::updateAreaBounds(int64_t areaId, AreaBounds const& bounds) {
    return updateAreaBounds(
        areaId,
        bounds.dimId,
        bounds.minX,
        bounds.minY,
        bounds.minZ,
        bounds.maxX,
        bounds.maxY,
        bounds.maxZ,
        bounds.is3d
    );
}

void SpatialIndex::updateLandPriority(int64_t landId, int32_t priority) {
    auto const iter = mLandToAreaIndices.find(landId);
    if (iter == mLandToAreaIndices.end()) {
        return;
    }
    for (uint32_t const areaIdx : iter->second) {
        if (areaIdx != 0 && areaIdx < mAreas.size() && mAreas[areaIdx].alive != 0) {
            mAreas[areaIdx].priority = priority;
        }
    }
}

void SpatialIndex::tryConsiderCandidate(
    uint32_t  areaIdx,
    int32_t   dimId,
    int32_t   x,
    int32_t   y,
    int32_t   z,
    uint32_t& bestIdx
) const noexcept {
    if (areaIdx == 0 || areaIdx >= mAreas.size()) {
        return;
    }
    AreaEntry const& cand = mAreas[areaIdx];
    if (!containsPoint(cand, dimId, x, y, z)) {
        return;
    }
    if (bestIdx == 0 || isBetterCandidate(cand, mAreas[bestIdx])) {
        bestIdx = areaIdx;
    }
}

uint32_t SpatialIndex::queryAreaIndexAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const noexcept {
    DimSpatialData const* dim = findDim(dimId);
    if (dim == nullptr) {
        return 0;
    }

    uint32_t bestIdx = 0;

    uint64_t const chunkKey = encodeBlockChunkKey(x, z);
    auto const     iter     = dim->chunks.find(chunkKey);
    if (iter != dim->chunks.end()) {
        BucketSlot const slot = iter->second;
        if (!slot.isEmpty()) {
            if (!slot.isOverflow()) {
                tryConsiderCandidate(slot.index(), dimId, x, y, z, bestIdx);
            } else {
                auto const& vec = mOverflowPool[slot.index()];
                for (uint32_t const areaIdx : vec) {
                    tryConsiderCandidate(areaIdx, dimId, x, y, z, bestIdx);
                }
            }
        }
    }

    for (uint32_t const areaIdx : dim->globalAreas) {
        tryConsiderCandidate(areaIdx, dimId, x, y, z, bestIdx);
    }

    return bestIdx;
}

std::optional<AreaEntry> SpatialIndex::queryAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const noexcept {
    uint32_t const idx = queryAreaIndexAt(dimId, x, y, z);
    if (idx == 0) {
        return std::nullopt;
    }
    return mAreas[idx];
}

std::optional<int64_t> SpatialIndex::queryLandIdAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const noexcept {
    uint32_t const idx = queryAreaIndexAt(dimId, x, y, z);
    if (idx == 0) {
        return std::nullopt;
    }
    return mAreas[idx].landId;
}

std::vector<uint32_t> SpatialIndex::findOverlappingAreas(
    int32_t                dimId,
    int32_t                minX,
    int32_t                minY,
    int32_t                minZ,
    int32_t                maxX,
    int32_t                maxY,
    int32_t                maxZ,
    uint8_t                is3d,
    std::optional<int64_t> excludeAreaId
) const {
    std::vector<uint32_t> results;

    DimSpatialData const* dim = findDim(dimId);
    if (dim == nullptr) {
        return results;
    }

    normalizeBounds(minX, minY, minZ, maxX, maxY, maxZ);

    AreaEntry probe{};
    probe.dimId = dimId;
    probe.minX  = minX;
    probe.minY  = minY;
    probe.minZ  = minZ;
    probe.maxX  = maxX;
    probe.maxY  = maxY;
    probe.maxZ  = maxZ;
    probe.is3d  = is3d != 0 ? uint8_t{1} : uint8_t{0};

    auto const matches = [&](uint32_t areaIdx) noexcept -> bool {
        if (areaIdx == 0 || areaIdx >= mAreas.size()) {
            return false;
        }
        AreaEntry const& entry = mAreas[areaIdx];
        if (entry.alive == 0 || entry.dimId != dimId) {
            return false;
        }
        if (excludeAreaId.has_value() && entry.areaId == *excludeAreaId) {
            return false;
        }
        return intersects(probe, entry);
    };

    int64_t const targetChunks = chunkCount64(minX, minZ, maxX, maxZ);
    if (targetChunks > static_cast<int64_t>(mGlobalAreaChunkThreshold)
        || targetChunks > static_cast<int64_t>(dim->chunks.size())) {
        // Oversized query: skip per-chunk probing and linearly scan live mAreas.
        for (uint32_t areaIdx = 1; areaIdx < static_cast<uint32_t>(mAreas.size()); ++areaIdx) {
            if (matches(areaIdx)) {
                results.push_back(areaIdx);
            }
        }
        return results;
    }

    int32_t const minCx = blockToChunk(minX);
    int32_t const maxCx = blockToChunk(maxX);
    int32_t const minCz = blockToChunk(minZ);
    int32_t const maxCz = blockToChunk(maxZ);
    for (int32_t cx = minCx; cx <= maxCx; ++cx) {
        for (int32_t cz = minCz; cz <= maxCz; ++cz) {
            auto const iter = dim->chunks.find(encodeChunkKey(cx, cz));
            if (iter == dim->chunks.end()) {
                continue;
            }
            BucketSlot const slot = iter->second;
            if (slot.isEmpty()) {
                continue;
            }
            if (!slot.isOverflow()) {
                uint32_t const areaIdx = slot.index();
                if (matches(areaIdx)) {
                    results.push_back(areaIdx);
                }
            } else {
                for (uint32_t const areaIdx : mOverflowPool[slot.index()]) {
                    if (matches(areaIdx)) {
                        results.push_back(areaIdx);
                    }
                }
            }
        }
    }

    for (uint32_t const areaIdx : dim->globalAreas) {
        if (matches(areaIdx)) {
            results.push_back(areaIdx);
        }
    }

    std::sort(results.begin(), results.end());
    results.erase(std::unique(results.begin(), results.end()), results.end());
    return results;
}

AreaEntry const* SpatialIndex::getAreaByIndex(uint32_t areaIdx) const noexcept {
    if (areaIdx == 0 || areaIdx >= mAreas.size()) {
        return nullptr;
    }
    AreaEntry const& entry = mAreas[areaIdx];
    return entry.alive != 0 ? &entry : nullptr;
}

std::optional<uint32_t> SpatialIndex::findAreaIndex(int64_t areaId) const noexcept {
    auto const iter = mAreasById.find(areaId);
    if (iter == mAreasById.end()) {
        return std::nullopt;
    }
    return iter->second;
}

std::optional<AreaEntry> SpatialIndex::getAreaById(int64_t areaId) const noexcept {
    auto const idxOpt = findAreaIndex(areaId);
    if (!idxOpt.has_value()) {
        return std::nullopt;
    }
    AreaEntry const* entry = getAreaByIndex(*idxOpt);
    if (entry == nullptr) {
        return std::nullopt;
    }
    return *entry;
}

std::vector<uint32_t> const* SpatialIndex::getLandAreaIndices(int64_t landId) const noexcept {
    auto const iter = mLandToAreaIndices.find(landId);
    return iter != mLandToAreaIndices.end() ? &iter->second : nullptr;
}

size_t SpatialIndex::chunkBucketCount(int32_t dimId) const noexcept {
    DimSpatialData const* dim = findDim(dimId);
    return dim != nullptr ? dim->chunks.size() : 0;
}

size_t SpatialIndex::globalAreaCount(int32_t dimId) const noexcept {
    DimSpatialData const* dim = findDim(dimId);
    return dim != nullptr ? dim->globalAreas.size() : 0;
}

void SpatialIndex::clear() {
    for (DimSpatialData& dim : mVanillaDims) {
        dim.chunks.clear();
        dim.globalAreas.clear();
    }
    mCustomDims.clear();
    mAreas.clear();
    mAreas.emplace_back(); // Re-establish mAreas[0] sentinel
    mFreeAreaSlots.clear();
    mOverflowPool.clear();
    mFreeOverflowSlots.clear();
    mAreasById.clear();
    mLandToAreaIndices.clear();
}

} // namespace sks::lands
