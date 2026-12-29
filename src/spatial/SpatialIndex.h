#pragma once

#include "model/LandModels.h"
#include "spatial/ChunkEncoder.h"

#include <parallel_hashmap/phmap.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace sks::lands {

// 4-byte compact bucket slot; mAreas[0] is permanently reserved as invalid sentinel (valid areaIdx >= 1).
// All read-only lookups must use find(), never operator[].
struct BucketSlot {
    static constexpr uint32_t kOverflowBit = 0x8000'0000u;
    uint32_t                  raw          = 0;

    [[nodiscard]] constexpr bool     isEmpty() const noexcept { return raw == 0; }
    [[nodiscard]] constexpr bool     isOverflow() const noexcept { return (raw & kOverflowBit) != 0; }
    [[nodiscard]] constexpr uint32_t index() const noexcept { return raw & ~kOverflowBit; }

    [[nodiscard]] static constexpr BucketSlot makeSingle(uint32_t areaIdx) noexcept { return BucketSlot{areaIdx}; }
    [[nodiscard]] static constexpr BucketSlot makeOverflow(uint32_t poolIdx) noexcept {
        return BucketSlot{kOverflowBit | poolIdx};
    }
};
static_assert(sizeof(BucketSlot) == 4);

struct DimSpatialData {
    phmap::flat_hash_map<uint64_t, BucketSlot> chunks;
    std::vector<uint32_t>                      globalAreas;
};

class SpatialIndex {
public:
    static constexpr size_t kVanillaDimCount = 3;

    explicit SpatialIndex(int32_t globalAreaChunkThreshold = kDefaultGlobalAreaChunkThreshold);

    SpatialIndex(SpatialIndex const&)            = delete;
    SpatialIndex& operator=(SpatialIndex const&) = delete;
    SpatialIndex(SpatialIndex&&)                 = default;
    SpatialIndex& operator=(SpatialIndex&&)      = default;

    void                  setGlobalAreaChunkThreshold(int32_t threshold) noexcept;
    [[nodiscard]] int32_t globalAreaChunkThreshold() const noexcept;

    // Inserts a new area (normalizes min <= max, computes and persists isGlobal from current threshold).
    // Returns allocated areaIdx (>= 1), or 0 if areaId already exists.
    uint32_t addArea(AreaEntry entry);

    // Removes an area using its persisted entry.isGlobal to locate the owning container.
    bool removeArea(int64_t areaId);

    // Single mutation entry point for area bounds: removes from old container using old dimId/isGlobal,
    // updates bounds, recomputes and persists isGlobal, then inserts into new container.
    bool updateAreaBounds(
        int64_t areaId,
        int32_t dimId,
        int32_t minX,
        int32_t minY,
        int32_t minZ,
        int32_t maxX,
        int32_t maxY,
        int32_t maxZ,
        uint8_t is3d
    );
    bool updateAreaBounds(int64_t areaId, AreaBounds const& bounds);

    // Updates denormalized priority across all areas belonging to landId.
    void updateLandPriority(int64_t landId, int32_t priority);

    [[nodiscard]] uint32_t queryAreaIndexAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const noexcept;
    [[nodiscard]] std::optional<AreaEntry> queryAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const noexcept;
    [[nodiscard]] std::optional<int64_t>   queryLandIdAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const noexcept;

    // Returns deduplicated indices of live areas overlapping the given region.
    // Falls back to linear scan of live mAreas when the region is oversized relative to threshold or dim.chunks.
    [[nodiscard]] std::vector<uint32_t> findOverlappingAreas(
        int32_t                dimId,
        int32_t                minX,
        int32_t                minY,
        int32_t                minZ,
        int32_t                maxX,
        int32_t                maxY,
        int32_t                maxZ,
        uint8_t                is3d,
        std::optional<int64_t> excludeAreaId = std::nullopt
    ) const;

    [[nodiscard]] AreaEntry const*             getAreaByIndex(uint32_t areaIdx) const noexcept;
    [[nodiscard]] std::optional<uint32_t>      findAreaIndex(int64_t areaId) const noexcept;
    [[nodiscard]] std::optional<AreaEntry>     getAreaById(int64_t areaId) const noexcept;
    [[nodiscard]] std::vector<uint32_t> const* getLandAreaIndices(int64_t landId) const noexcept;

    [[nodiscard]] size_t areaCount() const noexcept { return mAreasById.size(); }
    [[nodiscard]] size_t overflowPoolSize() const noexcept { return mOverflowPool.size(); }
    [[nodiscard]] size_t freeOverflowSlotCount() const noexcept { return mFreeOverflowSlots.size(); }
    [[nodiscard]] size_t freeAreaSlotCount() const noexcept { return mFreeAreaSlots.size(); }
    [[nodiscard]] size_t chunkBucketCount(int32_t dimId) const noexcept;
    [[nodiscard]] size_t globalAreaCount(int32_t dimId) const noexcept;

    void clear();

    [[nodiscard]] static int64_t horizontalArea64(int32_t minX, int32_t minZ, int32_t maxX, int32_t maxZ) noexcept;
    [[nodiscard]] static int64_t volume64(AreaEntry const& entry) noexcept;
    [[nodiscard]] static int64_t chunkCount64(int32_t minX, int32_t minZ, int32_t maxX, int32_t maxZ) noexcept;
    [[nodiscard]] static bool containsPoint(
        AreaEntry const& entry,
        int32_t          dimId,
        int32_t          x,
        int32_t          y,
        int32_t          z
    ) noexcept;
    [[nodiscard]] static bool    intersects(AreaEntry const& a, AreaEntry const& b) noexcept;
    [[nodiscard]] static bool    isBetterCandidate(AreaEntry const& cand, AreaEntry const& best) noexcept;

private:
    [[nodiscard]] static constexpr bool isVanillaDim(int32_t dimId) noexcept {
        return dimId >= 0 && dimId < static_cast<int32_t>(kVanillaDimCount);
    }

    [[nodiscard]] bool isGlobalForBounds(int32_t minX, int32_t minZ, int32_t maxX, int32_t maxZ) const noexcept;

    [[nodiscard]] DimSpatialData const* findDim(int32_t dimId) const noexcept;
    [[nodiscard]] DimSpatialData*       findDimMut(int32_t dimId) noexcept;
    [[nodiscard]] DimSpatialData&       getOrCreateDim(int32_t dimId);

    [[nodiscard]] uint32_t allocateAreaSlot();
    void                   releaseAreaSlot(uint32_t areaIdx) noexcept;
    [[nodiscard]] uint32_t allocateOverflowSlot();
    void                   releaseOverflowSlot(uint32_t poolIdx) noexcept;

    void insertIntoBucket(DimSpatialData& dim, uint64_t chunkKey, uint32_t areaIdx);
    void removeFromBucket(DimSpatialData& dim, uint64_t chunkKey, uint32_t areaIdx) noexcept;
    void insertIntoContainer(uint32_t areaIdx, AreaEntry const& entry);
    void removeFromContainer(
        uint32_t areaIdx,
        int32_t  dimId,
        int32_t  minX,
        int32_t  minZ,
        int32_t  maxX,
        int32_t  maxZ,
        uint8_t  isGlobal
    ) noexcept;

    void tryConsiderCandidate(
        uint32_t  areaIdx,
        int32_t   dimId,
        int32_t   x,
        int32_t   y,
        int32_t   z,
        uint32_t& bestIdx
    ) const noexcept;

    int32_t                                           mGlobalAreaChunkThreshold = kDefaultGlobalAreaChunkThreshold;
    std::array<DimSpatialData, kVanillaDimCount>      mVanillaDims{};
    phmap::flat_hash_map<int32_t, DimSpatialData>     mCustomDims;
    std::vector<AreaEntry>                            mAreas;
    std::vector<uint32_t>                             mFreeAreaSlots;
    std::vector<std::vector<uint32_t>>                mOverflowPool;
    std::vector<uint32_t>                             mFreeOverflowSlots;
    phmap::flat_hash_map<int64_t, uint32_t>           mAreasById;
    phmap::flat_hash_map<int64_t, std::vector<uint32_t>> mLandToAreaIndices;
};

} // namespace sks::lands
