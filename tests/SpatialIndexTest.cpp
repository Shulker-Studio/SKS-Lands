#include "model/LandModels.h"
#include "spatial/ChunkEncoder.h"
#include "spatial/SpatialIndex.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace {

int gFailureCount = 0;
int gCheckCount   = 0;

void recordCheckFailure(char const* expr, char const* file, int line) noexcept {
    ++gFailureCount;
    std::fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", expr, file, line);
}

#define CHECK(expr)                                      \
    do {                                                 \
        ++gCheckCount;                                   \
        if (!(expr)) {                                   \
            recordCheckFailure(#expr, __FILE__, __LINE__); \
        }                                                \
    } while (false)

using sks::lands::AreaEntry;
using sks::lands::BucketSlot;
using sks::lands::SpatialIndex;
using sks::lands::blockToChunk;
using sks::lands::decodeChunkX;
using sks::lands::decodeChunkZ;
using sks::lands::encodeBlockChunkKey;
using sks::lands::encodeChunkKey;

[[nodiscard]] AreaEntry makeArea(
    int64_t areaId,
    int64_t landId,
    int32_t dimId,
    int32_t minX,
    int32_t minY,
    int32_t minZ,
    int32_t maxX,
    int32_t maxY,
    int32_t maxZ,
    int32_t priority = 0,
    uint8_t is3d     = 0
) noexcept {
    AreaEntry entry{};
    entry.areaId   = areaId;
    entry.landId   = landId;
    entry.dimId    = dimId;
    entry.minX     = minX;
    entry.minY     = minY;
    entry.minZ     = minZ;
    entry.maxX     = maxX;
    entry.maxY     = maxY;
    entry.maxZ     = maxZ;
    entry.priority = priority;
    entry.is3d     = is3d;
    return entry;
}

[[nodiscard]] bool containsIndex(std::vector<uint32_t> const& indices, uint32_t target) noexcept {
    return std::find(indices.begin(), indices.end(), target) != indices.end();
}

// 1. BucketSlot empty sentinel (mAreas[0] is never returned or hit).
void testBucketSlotSentinel() {
    static_assert(sizeof(BucketSlot) == 4);
    BucketSlot const empty{};
    CHECK(empty.raw == 0);
    CHECK(empty.isEmpty());
    CHECK(!empty.isOverflow());
    CHECK(empty.index() == 0);

    BucketSlot const single = BucketSlot::makeSingle(42);
    CHECK(!single.isEmpty());
    CHECK(!single.isOverflow());
    CHECK(single.index() == 42);

    BucketSlot const overflow = BucketSlot::makeOverflow(7);
    CHECK(!overflow.isEmpty());
    CHECK(overflow.isOverflow());
    CHECK(overflow.index() == 7);

    SpatialIndex index;
    CHECK(index.areaCount() == 0);
    CHECK(index.getAreaByIndex(0) == nullptr);
    CHECK(index.queryAreaIndexAt(0, 0, 64, 0) == 0);
    CHECK(!index.queryAt(0, 0, 64, 0).has_value());
    CHECK(!index.queryLandIdAt(0, 0, 64, 0).has_value());
    CHECK(index.findOverlappingAreas(0, -100, 0, -100, 100, 255, 100, 0).empty());

    uint32_t const idx = index.addArea(makeArea(1, 10, 0, 0, 0, 0, 15, 255, 15));
    CHECK(idx >= 1);
    CHECK(index.getAreaByIndex(0) == nullptr);
    CHECK(index.queryAreaIndexAt(0, 100, 64, 100) == 0);
    CHECK(!index.queryAt(0, 100, 64, 100).has_value());
    CHECK(!index.queryLandIdAt(0, 100, 64, 100).has_value());
    CHECK(index.queryAreaIndexAt(0, 0, 64, 0) == idx);

    auto const hits = index.findOverlappingAreas(0, 0, 0, 0, 15, 255, 15, 0);
    CHECK(hits.size() == 1);
    CHECK(!containsIndex(hits, 0));
    CHECK(containsIndex(hits, idx));

    CHECK(index.removeArea(1));
    CHECK(index.getAreaByIndex(0) == nullptr);
    CHECK(index.getAreaByIndex(idx) == nullptr);
    CHECK(index.queryAreaIndexAt(0, 0, 64, 0) == 0);

    index.clear();
    CHECK(index.areaCount() == 0);
    CHECK(index.getAreaByIndex(0) == nullptr);
    CHECK(index.queryAreaIndexAt(0, 0, 64, 0) == 0);
}

// 2. Bucket 1 -> 2 -> 3 -> 2 -> 1 -> 0 promotion/demotion and mFreeOverflowSlots reuse.
void testBucketPromotionDemotionAndOverflowReuse() {
    SpatialIndex index;

    // 0 -> 1 (single)
    uint32_t const i1 = index.addArea(makeArea(1, 100, 0, 0, 0, 0, 15, 255, 15, 1));
    CHECK(i1 >= 1);
    CHECK(index.chunkBucketCount(0) == 1);
    CHECK(index.overflowPoolSize() == 0);
    CHECK(index.freeOverflowSlotCount() == 0);
    CHECK(index.queryLandIdAt(0, 5, 64, 5) == 100);

    // 1 -> 2 (promote to overflow)
    uint32_t const i2 = index.addArea(makeArea(2, 200, 0, 0, 0, 0, 15, 255, 15, 2));
    CHECK(i2 >= 1);
    CHECK(index.chunkBucketCount(0) == 1);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 0);
    CHECK(index.queryLandIdAt(0, 5, 64, 5) == 200);
    CHECK(index.findOverlappingAreas(0, 0, 0, 0, 15, 255, 15, 0).size() == 2);

    // 2 -> 3 (append in existing overflow slot)
    uint32_t const i3 = index.addArea(makeArea(3, 300, 0, 0, 0, 0, 15, 255, 15, 3));
    CHECK(i3 >= 1);
    CHECK(index.chunkBucketCount(0) == 1);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 0);
    CHECK(index.queryLandIdAt(0, 5, 64, 5) == 300);
    CHECK(index.findOverlappingAreas(0, 0, 0, 0, 15, 255, 15, 0).size() == 3);

    // 3 -> 2 (stay overflow)
    CHECK(index.removeArea(3));
    CHECK(index.chunkBucketCount(0) == 1);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 0);
    CHECK(index.queryLandIdAt(0, 5, 64, 5) == 200);
    CHECK(index.findOverlappingAreas(0, 0, 0, 0, 15, 255, 15, 0).size() == 2);

    // 2 -> 1 (demote to single and recycle overflow slot)
    CHECK(index.removeArea(2));
    CHECK(index.chunkBucketCount(0) == 1);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 1);
    CHECK(index.queryLandIdAt(0, 5, 64, 5) == 100);
    auto const singleHit = index.findOverlappingAreas(0, 0, 0, 0, 15, 255, 15, 0);
    CHECK(singleHit.size() == 1);
    CHECK(singleHit[0] == i1);

    // 1 -> 0 (erase bucket, keep recycled overflow slot available)
    CHECK(index.removeArea(1));
    CHECK(index.chunkBucketCount(0) == 0);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 1);
    CHECK(!index.queryAt(0, 5, 64, 5).has_value());

    // Reuse recycled overflow slot in a completely different chunk (5, 5).
    uint32_t const b1 = index.addArea(makeArea(11, 110, 0, 80, 0, 80, 95, 255, 95, 1));
    uint32_t const b2 = index.addArea(makeArea(12, 120, 0, 80, 0, 80, 95, 255, 95, 2));
    CHECK(b1 >= 1 && b2 >= 1);
    CHECK(index.chunkBucketCount(0) == 1);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 0);
    CHECK(index.queryLandIdAt(0, 85, 64, 85) == 120);

    CHECK(index.removeArea(11));
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 1);
    CHECK(index.queryLandIdAt(0, 85, 64, 85) == 120);
    CHECK(index.removeArea(12));
    CHECK(index.chunkBucketCount(0) == 0);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 1);
}

// 3. Idempotent deduplication for duplicate inserts / updates / multi-chunk queries.
void testIdempotentDeduplication() {
    SpatialIndex index;

    uint32_t const i1 = index.addArea(makeArea(10, 1, 0, 0, 0, 0, 15, 255, 15, 1));
    CHECK(i1 >= 1);
    CHECK(index.addArea(makeArea(10, 99, 0, 0, 0, 0, 15, 255, 15, 99)) == 0);
    CHECK(index.areaCount() == 1);
    CHECK(index.chunkBucketCount(0) == 1);
    CHECK(index.overflowPoolSize() == 0);
    CHECK(index.queryLandIdAt(0, 0, 64, 0) == 1);

    // Promote to overflow and retry duplicate areaId.
    uint32_t const i2 = index.addArea(makeArea(20, 2, 0, 0, 0, 0, 15, 255, 15, 2));
    CHECK(i2 >= 1);
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.addArea(makeArea(20, 88, 0, 0, 0, 0, 15, 255, 15, 88)) == 0);
    CHECK(index.areaCount() == 2);
    CHECK(index.findOverlappingAreas(0, 0, 0, 0, 15, 255, 15, 0).size() == 2);

    // Re-applying identical bounds via updateAreaBounds must not duplicate entries in buckets or overflow pool.
    CHECK(index.updateAreaBounds(10, 0, 0, 0, 0, 15, 255, 15, 0));
    CHECK(index.updateAreaBounds(20, 0, 0, 0, 0, 15, 255, 15, 0));
    CHECK(index.overflowPoolSize() == 1);
    CHECK(index.freeOverflowSlotCount() == 0);
    auto const afterUpdate = index.findOverlappingAreas(0, 0, 0, 0, 15, 255, 15, 0);
    CHECK(afterUpdate.size() == 2);
    CHECK(containsIndex(afterUpdate, i1));
    CHECK(containsIndex(afterUpdate, i2));

    // Multi-chunk overlapping areas queried across all shared chunks must be deduplicated.
    uint32_t const m1 = index.addArea(makeArea(30, 3, 0, 16, 0, 16, 63, 255, 63, 1));
    uint32_t const m2 = index.addArea(makeArea(40, 4, 0, 32, 0, 32, 79, 255, 79, 2));
    CHECK(m1 >= 1 && m2 >= 1);
    auto const multiHits = index.findOverlappingAreas(0, 16, 0, 16, 79, 255, 79, 0);
    CHECK(multiHits.size() == 2);
    CHECK(containsIndex(multiHits, m1));
    CHECK(containsIndex(multiHits, m2));

    // Missing area operations return false cleanly.
    CHECK(!index.removeArea(999));
    CHECK(!index.updateAreaBounds(999, 0, 0, 0, 0, 15, 15, 15, 0));
}

// 4. mFreeAreaSlots reuse leaves zero stale state.
void testFreeAreaSlotsReuseZeroResidue() {
    SpatialIndex index(4);

    uint32_t const idx1 = index.addArea(makeArea(1, 100, 0, 0, 10, 0, 15, 20, 15, 50, 1));
    CHECK(idx1 >= 1);
    CHECK(index.freeAreaSlotCount() == 0);

    CHECK(index.removeArea(1));
    CHECK(index.freeAreaSlotCount() == 1);
    CHECK(index.areaCount() == 0);
    CHECK(index.getAreaByIndex(idx1) == nullptr);
    CHECK(!index.getAreaById(1).has_value());
    CHECK(!index.findAreaIndex(1).has_value());
    CHECK(index.getLandAreaIndices(100) == nullptr);

    // Reuse slot with completely different dim, land, priority, and 2D flag.
    uint32_t const idx2 = index.addArea(makeArea(2, 200, 1, 100, 0, 100, 111, 128, 111, 1, 0));
    CHECK(idx2 == idx1);
    CHECK(index.freeAreaSlotCount() == 0);

    CHECK(!index.queryAt(0, 5, 15, 5).has_value());
    auto const hit = index.queryAt(1, 105, -60, 105);
    CHECK(hit.has_value());
    if (hit.has_value()) {
        CHECK(hit->areaId == 2);
        CHECK(hit->landId == 200);
        CHECK(hit->dimId == 1);
        CHECK(hit->priority == 1);
        CHECK(hit->is3d == 0);
        CHECK(hit->isGlobal == 0);
        CHECK(hit->alive == 1);
        for (uint8_t const b : hit->pad) {
            CHECK(b == 0);
        }
    }

    CHECK(index.getLandAreaIndices(100) == nullptr);
    auto const* land200 = index.getLandAreaIndices(200);
    CHECK(land200 != nullptr);
    if (land200 != nullptr) {
        CHECK(land200->size() == 1);
        CHECK((*land200)[0] == idx2);
    }

    // Old land priority update must not leak into reused slot.
    index.updateLandPriority(100, 999);
    auto const afterPrio = index.getAreaByIndex(idx2);
    CHECK(afterPrio != nullptr && afterPrio->priority == 1);

    // Reuse slot across global -> non-global transition.
    uint32_t const gIdx = index.addArea(makeArea(3, 300, 0, 0, 0, 0, 47, 255, 47, 5, 0)); // 3x3 = 9 > 4
    CHECK(index.globalAreaCount(0) == 1);
    CHECK(index.removeArea(3));
    CHECK(index.globalAreaCount(0) == 0);
    CHECK(index.freeAreaSlotCount() == 1);

    uint32_t const lIdx = index.addArea(makeArea(4, 400, 0, 0, 0, 0, 15, 255, 15, 7, 0)); // 1x1 <= 4
    CHECK(lIdx == gIdx);
    CHECK(index.globalAreaCount(0) == 0);
    CHECK(index.chunkBucketCount(0) == 1);
    auto const lEntry = index.getAreaById(4);
    CHECK(lEntry.has_value() && lEntry->isGlobal == 0);
}

// 5. Persisted isGlobal resists threshold hot-reload.
void testIsGlobalPersistedAcrossThresholdReload() {
    SpatialIndex index(4);

    // 3x3 chunks = 9 > 4 -> global.
    CHECK(index.addArea(makeArea(1, 10, 0, 0, 0, 0, 47, 255, 47, 1, 0)) >= 1);
    // 2x2 chunks = 4 <= 4 -> chunk-indexed (chunks 6..7 in X and Z).
    CHECK(index.addArea(makeArea(2, 20, 0, 96, 0, 96, 127, 255, 127, 1, 0)) >= 1);
    CHECK(index.globalAreaCount(0) == 1);
    CHECK(index.chunkBucketCount(0) == 4);
    CHECK(index.getAreaById(1)->isGlobal == 1);
    CHECK(index.getAreaById(2)->isGlobal == 0);

    // Hot-reload threshold UP: existing global area remains in globalAreas and removes cleanly.
    index.setGlobalAreaChunkThreshold(100);
    CHECK(index.globalAreaChunkThreshold() == 100);
    CHECK(index.globalAreaCount(0) == 1);
    CHECK(index.chunkBucketCount(0) == 4);
    CHECK(index.getAreaById(1)->isGlobal == 1);
    CHECK(index.queryLandIdAt(0, 10, 64, 10) == 10);
    CHECK(index.removeArea(1));
    CHECK(index.globalAreaCount(0) == 0);
    CHECK(index.chunkBucketCount(0) == 4);

    // Hot-reload threshold DOWN: existing local area remains chunk-indexed and removes cleanly.
    index.setGlobalAreaChunkThreshold(1);
    CHECK(index.globalAreaChunkThreshold() == 1);
    CHECK(index.globalAreaCount(0) == 0);
    CHECK(index.chunkBucketCount(0) == 4);
    CHECK(index.getAreaById(2)->isGlobal == 0);
    CHECK(index.queryLandIdAt(0, 100, 64, 100) == 20);
    CHECK(index.removeArea(2));
    CHECK(index.globalAreaCount(0) == 0);
    CHECK(index.chunkBucketCount(0) == 0);

    // updateAreaBounds must remove using old persisted isGlobal, then recompute and persist new isGlobal.
    index.setGlobalAreaChunkThreshold(4);
    CHECK(index.addArea(makeArea(3, 30, 0, 0, 0, 0, 47, 255, 47, 1, 0)) >= 1); // 9 > 4 -> global
    CHECK(index.globalAreaCount(0) == 1);
    CHECK(index.chunkBucketCount(0) == 0);

    index.setGlobalAreaChunkThreshold(100);
    CHECK(index.updateAreaBounds(3, 0, 16, 0, 16, 63, 255, 63, 0)); // 9 <= 100 -> chunk-indexed
    CHECK(index.globalAreaCount(0) == 0);
    CHECK(index.chunkBucketCount(0) == 9);
    CHECK(index.getAreaById(3)->isGlobal == 0);
    CHECK(!index.queryAt(0, 0, 64, 0).has_value());
    CHECK(index.queryLandIdAt(0, 20, 64, 20) == 30);

    index.setGlobalAreaChunkThreshold(1);
    CHECK(index.updateAreaBounds(3, 0, 0, 0, 0, 31, 255, 31, 0)); // 4 > 1 -> global
    CHECK(index.globalAreaCount(0) == 1);
    CHECK(index.chunkBucketCount(0) == 0);
    CHECK(index.getAreaById(3)->isGlobal == 1);
    CHECK(index.queryLandIdAt(0, 0, 64, 0) == 30);

    // Negative threshold clamps to 0.
    index.setGlobalAreaChunkThreshold(-5);
    CHECK(index.globalAreaChunkThreshold() == 0);
}

// 6. 2D/3D intersection + globalAreas + oversized region linear scan fallback.
void testIntersectionGlobalAndOversizedScan() {
    AreaEntry const a2dHigh = makeArea(1, 1, 0, 0, 60, 0, 10, 70, 10, 0, 0);
    AreaEntry const a2dLow  = makeArea(2, 2, 0, 5, -50, 5, 15, -40, 15, 0, 0);
    AreaEntry const a3dLow  = makeArea(3, 3, 0, 0, 0, 0, 10, 10, 10, 0, 1);
    AreaEntry const a3dHigh = makeArea(4, 4, 0, 0, 11, 0, 10, 20, 10, 0, 1);
    AreaEntry const a3dTch  = makeArea(5, 5, 0, 0, 10, 0, 10, 20, 10, 0, 1);
    AreaEntry const aDim1   = makeArea(6, 6, 1, 0, 0, 0, 10, 10, 10, 0, 1);

    CHECK(SpatialIndex::intersects(a2dHigh, a2dLow));
    CHECK(!SpatialIndex::intersects(a3dLow, a3dHigh));
    CHECK(SpatialIndex::intersects(a3dLow, a3dTch));
    CHECK(SpatialIndex::intersects(a2dHigh, a3dLow));
    CHECK(!SpatialIndex::intersects(a3dLow, aDim1));

    SpatialIndex index(4);

    // Reversed bounds are normalized on insertion.
    uint32_t const normIdx = index.addArea(makeArea(10, 10, 0, 10, 20, 10, 0, 10, 0, 5, 1));
    CHECK(normIdx >= 1);
    CHECK(!index.queryAt(0, 5, 9, 5).has_value());
    CHECK(index.queryLandIdAt(0, 5, 10, 5) == 10);
    CHECK(index.queryLandIdAt(0, 5, 20, 5) == 10);
    CHECK(!index.queryAt(0, 5, 21, 5).has_value());

    // Custom/negative dimension cleanup.
    CHECK(index.addArea(makeArea(11, 11, -1, 0, 0, 0, 15, 255, 15, 1, 0)) >= 1);
    CHECK(index.queryLandIdAt(-1, 5, -60, 5) == 11);
    CHECK(!index.queryAt(0, 5, 64, 5).has_value());
    CHECK(index.removeArea(11));
    CHECK(index.chunkBucketCount(-1) == 0);
    CHECK(index.globalAreaCount(-1) == 0);

    // Global area + local area inside + far local area.
    uint32_t const gIdx   = index.addArea(makeArea(20, 20, 0, 0, 0, 0, 159, 255, 159, 1, 0)); // 10x10 = 100 > 4
    uint32_t const inIdx  = index.addArea(makeArea(21, 21, 0, 16, 0, 16, 31, 255, 31, 1, 0));
    uint32_t const farIdx = index.addArea(makeArea(22, 22, 0, 1000, 0, 1000, 1015, 255, 1015, 1, 0));
    CHECK(index.globalAreaCount(0) == 1);
    CHECK(index.queryLandIdAt(0, 120, 64, 120) == 20);
    CHECK(index.queryLandIdAt(0, 20, 64, 20) == 21); // smaller horizontalArea64 beats global

    auto const subHits = index.findOverlappingAreas(0, 16, 0, 16, 31, 255, 31, 0);
    CHECK(subHits.size() == 2);
    CHECK(containsIndex(subHits, gIdx));
    CHECK(containsIndex(subHits, inIdx));
    CHECK(!containsIndex(subHits, farIdx));

    auto const excludedHits = index.findOverlappingAreas(0, 16, 0, 16, 31, 255, 31, 0, 20);
    CHECK(excludedHits.size() == 1);
    CHECK(excludedHits[0] == inIdx);

    // Oversized query triggers linear scan fallback instead of probing billions of chunks.
    auto const hugeHits = index.findOverlappingAreas(0, -1'000'000, 0, -1'000'000, 1'000'000, 255, 1'000'000, 0);
    CHECK(hugeHits.size() == 4);
    CHECK(containsIndex(hugeHits, normIdx));
    CHECK(containsIndex(hugeHits, gIdx));
    CHECK(containsIndex(hugeHits, inIdx));
    CHECK(containsIndex(hugeHits, farIdx));

    auto const hugeExcluded = index.findOverlappingAreas(0, -1'000'000, 0, -1'000'000, 1'000'000, 255, 1'000'000, 0, 20);
    CHECK(hugeExcluded.size() == 3);
    CHECK(!containsIndex(hugeExcluded, gIdx));

    // Oversized 3D query respects Y bounds (skips disjoint 3D normIdx[10..20], matches 2D areas).
    auto const huge3dHits = index.findOverlappingAreas(0, -1'000'000, 50, -1'000'000, 1'000'000, 100, 1'000'000, 1);
    CHECK(huge3dHits.size() == 3);
    CHECK(!containsIndex(huge3dHits, normIdx));
    CHECK(containsIndex(huge3dHits, gIdx));
    CHECK(containsIndex(huge3dHits, inIdx));
    CHECK(containsIndex(huge3dHits, farIdx));

    // Fallback when targetChunks <= threshold but targetChunks > dim.chunks.size().
    SpatialIndex smallDimIndex(100);
    uint32_t const sIdx = smallDimIndex.addArea(makeArea(30, 30, 0, 0, 0, 0, 15, 255, 15, 1, 0));
    CHECK(smallDimIndex.chunkBucketCount(0) == 1);
    auto const fallbackHits = smallDimIndex.findOverlappingAreas(0, 0, 0, 0, 63, 255, 63, 0); // 16 chunks > 1 bucket
    CHECK(fallbackHits.size() == 1);
    CHECK(fallbackHits[0] == sIdx);
}

void checkPairTieBreak(AreaEntry const& winner, AreaEntry const& loser, int32_t qx, int32_t qy, int32_t qz) {
    CHECK(SpatialIndex::isBetterCandidate(winner, loser));
    CHECK(!SpatialIndex::isBetterCandidate(loser, winner));

    SpatialIndex orderA;
    CHECK(orderA.addArea(winner) >= 1);
    CHECK(orderA.addArea(loser) >= 1);
    auto const hitA = orderA.queryAt(winner.dimId, qx, qy, qz);
    CHECK(hitA.has_value() && hitA->areaId == winner.areaId);

    SpatialIndex orderB;
    CHECK(orderB.addArea(loser) >= 1);
    CHECK(orderB.addArea(winner) >= 1);
    auto const hitB = orderB.queryAt(winner.dimId, qx, qy, qz);
    CHECK(hitB.has_value() && hitB->areaId == winner.areaId);
}

// 7. Deterministic arbitration: priority -> horizontalArea64 -> is3d -> volume64 -> landId (-> areaId).
void testDeterministicArbitration() {
    // priority (higher wins even with larger horizontal area and 2D).
    checkPairTieBreak(
        makeArea(1, 1, 0, 0, 0, 0, 15, 255, 15, 10, 0),
        makeArea(2, 2, 0, 0, 0, 0, 3, 10, 3, 5, 1),
        1,
        5,
        1
    );

    // horizontalArea64 (smaller wins even if 2D vs 3D).
    checkPairTieBreak(
        makeArea(3, 3, 0, 0, 0, 0, 3, 255, 3, 5, 0),
        makeArea(4, 4, 0, 0, 0, 0, 7, 10, 7, 5, 1),
        1,
        5,
        1
    );

    // is3d (3D beats 2D when priority and horizontalArea64 tie).
    checkPairTieBreak(
        makeArea(5, 5, 0, 0, 0, 0, 7, 100, 7, 5, 1),
        makeArea(6, 6, 0, 0, 0, 0, 7, 10, 7, 5, 0),
        1,
        50,
        1
    );

    // volume64 (smaller Y height wins when priority, horizontalArea64, and is3d tie).
    checkPairTieBreak(
        makeArea(7, 7, 0, 0, 40, 0, 7, 60, 7, 5, 1),
        makeArea(8, 8, 0, 0, 0, 0, 7, 100, 7, 5, 1),
        1,
        50,
        1
    );

    // landId (larger landId wins when priority, horizontalArea64, is3d, and volume64 tie).
    checkPairTieBreak(
        makeArea(9, 200, 0, 0, 0, 0, 7, 50, 7, 5, 1),
        makeArea(10, 100, 0, 0, 0, 0, 7, 50, 7, 5, 1),
        1,
        25,
        1
    );

    // areaId final tie-break (larger areaId wins when everything else ties).
    checkPairTieBreak(
        makeArea(20, 100, 0, 0, 0, 0, 7, 50, 7, 5, 1),
        makeArea(10, 100, 0, 0, 0, 0, 7, 50, 7, 5, 1),
        1,
        25,
        1
    );

    // Saturated volume64 extreme 3D tie-break (same areaXZ, volume saturates to INT64_MAX): smaller dy wins.
    constexpr int32_t kMin = std::numeric_limits<int32_t>::min();
    constexpr int32_t kMax = std::numeric_limits<int32_t>::max();
    AreaEntry const satShort = makeArea(30, 1, 0, kMin, 0, kMin, kMax, 1'000'000'000, kMax, 5, 1);
    AreaEntry const satTall  = makeArea(31, 2, 0, kMin, 0, kMin, kMax, 2'000'000'000, kMax, 5, 1);
    CHECK(SpatialIndex::volume64(satShort) == std::numeric_limits<int64_t>::max());
    CHECK(SpatialIndex::volume64(satTall) == std::numeric_limits<int64_t>::max());
    CHECK(SpatialIndex::isBetterCandidate(satShort, satTall));
    CHECK(!SpatialIndex::isBetterCandidate(satTall, satShort));

    // Dynamic priority update flips the winner.
    SpatialIndex index;
    CHECK(index.addArea(makeArea(40, 400, 0, 0, 0, 0, 15, 255, 15, 1, 0)) >= 1);
    CHECK(index.addArea(makeArea(41, 410, 0, 0, 0, 0, 15, 255, 15, 5, 0)) >= 1);
    CHECK(index.queryLandIdAt(0, 5, 64, 5) == 410);
    index.updateLandPriority(400, 20);
    CHECK(index.queryLandIdAt(0, 5, 64, 5) == 400);
}

// 8. Negative coordinates (blockToChunk(-1) == -1) and +/-29,000,000 overflow prevention.
void testNegativeAndLargeCoordinates() {
    static_assert(blockToChunk(0) == 0);
    static_assert(blockToChunk(-1) == -1);
    static_assert(blockToChunk(-16) == -1);
    static_assert(blockToChunk(-17) == -2);

    CHECK(blockToChunk(0) == 0);
    CHECK(blockToChunk(15) == 0);
    CHECK(blockToChunk(16) == 1);
    CHECK(blockToChunk(-1) == -1);
    CHECK(blockToChunk(-16) == -1);
    CHECK(blockToChunk(-17) == -2);
    CHECK(blockToChunk(-32) == -2);
    CHECK(blockToChunk(-33) == -3);
    CHECK(blockToChunk(29'000'000) == 1'812'500);
    CHECK(blockToChunk(-29'000'000) == -1'812'500);
    CHECK(blockToChunk(-29'000'001) == -1'812'501);

    auto const checkRoundTrip = [](int32_t cx, int32_t cz) {
        uint64_t const key = encodeChunkKey(cx, cz);
        CHECK(decodeChunkX(key) == cx);
        CHECK(decodeChunkZ(key) == cz);
    };
    checkRoundTrip(0, 0);
    checkRoundTrip(-1, -1);
    checkRoundTrip(-1, 0);
    checkRoundTrip(0, -1);
    checkRoundTrip(1'812'500, -1'812'500);
    checkRoundTrip(-1'812'500, 1'812'500);
    checkRoundTrip(std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max());
    checkRoundTrip(std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::min());

    CHECK(encodeBlockChunkKey(-1, -1) == encodeChunkKey(-1, -1));
    CHECK(encodeBlockChunkKey(-1, 0) != encodeBlockChunkKey(0, 0));

    constexpr int32_t kBound = 29'000'000;
    constexpr int64_t kSpan  = 58'000'001LL;
    CHECK(SpatialIndex::horizontalArea64(-kBound, -kBound, kBound, kBound) == kSpan * kSpan);

    AreaEntry const worldBox = makeArea(1, 1, 0, -kBound, -64, -kBound, kBound, 319, kBound, 0, 1);
    CHECK(SpatialIndex::volume64(worldBox) == kSpan * kSpan * 384LL);

    constexpr int64_t kChunkSpan = 3'625'001LL;
    CHECK(SpatialIndex::chunkCount64(-kBound, -kBound, kBound, kBound) == kChunkSpan * kChunkSpan);

    // Extreme int32 saturation without signed overflow.
    constexpr int32_t kMin = std::numeric_limits<int32_t>::min();
    constexpr int32_t kMax = std::numeric_limits<int32_t>::max();
    CHECK(SpatialIndex::horizontalArea64(kMin, kMin, kMax, kMax) == std::numeric_limits<int64_t>::max());
    AreaEntry const extreme3d = makeArea(2, 2, 0, kMin, kMin, kMin, kMax, kMax, kMax, 0, 1);
    CHECK(SpatialIndex::volume64(extreme3d) == std::numeric_limits<int64_t>::max());

    SpatialIndex index;

    // Area straddling origin [-1, 0] x [-1, 0] spans 4 chunks.
    CHECK(index.addArea(makeArea(100, 100, 0, -1, 0, -1, 0, 255, 0, 1, 0)) >= 1);
    CHECK(index.chunkBucketCount(0) == 4);
    CHECK(index.queryLandIdAt(0, -1, 64, -1) == 100);
    CHECK(index.queryLandIdAt(0, -1, 64, 0) == 100);
    CHECK(index.queryLandIdAt(0, 0, 64, -1) == 100);
    CHECK(index.queryLandIdAt(0, 0, 64, 0) == 100);
    CHECK(!index.queryAt(0, -2, 64, 0).has_value());
    CHECK(!index.queryAt(0, 1, 64, 0).has_value());
    CHECK(index.removeArea(100));
    CHECK(index.chunkBucketCount(0) == 0);

    // Small area at +/-29,000,000 corner (1 chunk in X, 2 chunks in Z).
    uint32_t const edgeIdx =
        index.addArea(makeArea(200, 200, 0, -kBound, 0, kBound - 16, -kBound + 15, 255, kBound, 2, 0));
    CHECK(edgeIdx >= 1);
    CHECK(index.chunkBucketCount(0) == 2);
    CHECK(index.queryLandIdAt(0, -kBound, 64, kBound) == 200);
    CHECK(index.queryLandIdAt(0, -kBound + 15, 64, kBound - 16) == 200);
    CHECK(!index.queryAt(0, -kBound - 1, 64, kBound).has_value());
    CHECK(!index.queryAt(0, -kBound, 64, kBound + 1).has_value());
    auto const edgeOverlap = index.findOverlappingAreas(0, -kBound, 0, kBound - 16, -kBound + 15, 255, kBound, 0);
    CHECK(edgeOverlap.size() == 1);
    CHECK(edgeOverlap[0] == edgeIdx);
    CHECK(index.removeArea(200));
    CHECK(index.chunkBucketCount(0) == 0);

    // Giant +/-29,000,000 area classifies as global with zero overflow.
    CHECK(index.addArea(makeArea(300, 300, 0, -kBound, -64, -kBound, kBound, 319, kBound, 1, 1)) >= 1);
    CHECK(index.globalAreaCount(0) == 1);
    CHECK(index.chunkBucketCount(0) == 0);
    CHECK(index.getAreaById(300)->isGlobal == 1);
    CHECK(index.queryLandIdAt(0, -kBound, 64, kBound) == 300);
    CHECK(index.queryLandIdAt(0, kBound, 64, -kBound) == 300);

    // Smaller area at opposite corner beats giant global area.
    CHECK(index.addArea(makeArea(301, 301, 0, kBound - 15, 0, -kBound, kBound, 128, -kBound + 15, 1, 1)) >= 1);
    CHECK(index.queryLandIdAt(0, kBound - 1, 64, -kBound + 1) == 301);
    CHECK(index.queryLandIdAt(0, kBound - 16, 64, -kBound + 1) == 300);
}

} // namespace

int main() {
    testBucketSlotSentinel();
    testBucketPromotionDemotionAndOverflowReuse();
    testIdempotentDeduplication();
    testFreeAreaSlotsReuseZeroResidue();
    testIsGlobalPersistedAcrossThresholdReload();
    testIntersectionGlobalAndOversizedScan();
    testDeterministicArbitration();
    testNegativeAndLargeCoordinates();

    std::printf(
        "SpatialIndexTest: 8/8 test groups executed, %d checks, %d failures.\n",
        gCheckCount,
        gFailureCount
    );
    return gFailureCount == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
