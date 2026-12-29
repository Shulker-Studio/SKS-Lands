#pragma once

#include "model/LandModels.h"

#include "ll/api/Expected.h"
#include "ll/api/io/Logger.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace sks::lands {

struct AreaRecord {
    int64_t    id        = 0;
    int64_t    landId    = 0;
    AreaBounds bounds{};
    int64_t    createdAt = 0;
};

struct TrustRecord {
    int64_t     landId    = 0;
    std::string targetId;
    TrustRole   role      = TrustRole::Member;
    int64_t     createdAt = 0;
};

struct TrustCursor {
    int64_t     landId = 0;
    std::string targetId;
};

struct LandsPage {
    std::vector<LandRecord> rows;
    int64_t                 nextAfterId = 0;
    bool                    hasMore     = false;
};

struct AreasPage {
    std::vector<AreaRecord> rows;
    int64_t                 nextAfterId = 0;
    bool                    hasMore     = false;
};

struct TrustPage {
    std::vector<TrustRecord> rows;
    TrustCursor              nextCursor{};
    bool                     hasMore = false;
};

struct LoadedLandData {
    std::vector<LandRecord>  lands;
    std::vector<AreaRecord>  areas;
    std::vector<TrustRecord> trusts;
};

struct LandTransferEntry {
    int64_t     landId = 0;
    std::string newOwnerId;
    std::string newName;
    std::string removeTrustTargetId;
};

class LandRepository {
public:
    using DbCallback = std::function<void(ll::Expected<int64_t> const&)>;

    static constexpr std::string_view kOwnerMod      = "SKS-Lands";
    static constexpr int64_t          kLoadBatchSize = 10000;

    static constexpr int64_t kMinSystemLandId = 1;
    static constexpr int64_t kMaxSystemLandId = 999;
    static constexpr int64_t kMinPlayerLandId = 1000;
    static constexpr int64_t kMinAreaId       = 1;

    explicit LandRepository(ll::io::Logger& logger);
    ~LandRepository();

    LandRepository(LandRepository const&)            = delete;
    LandRepository(LandRepository&&)                 = delete;
    LandRepository& operator=(LandRepository const&) = delete;
    LandRepository& operator=(LandRepository&&)      = delete;

    ll::Expected<> migrate();
    ll::Expected<> initIdGenerators();

    [[nodiscard]] int64_t allocateSystemLandId();
    [[nodiscard]] int64_t allocatePlayerLandId();
    [[nodiscard]] int64_t allocateAreaId();

    [[nodiscard]] ll::Expected<LandsPage> loadLandsPage(int64_t afterId = 0, int64_t limit = kLoadBatchSize) const;
    [[nodiscard]] ll::Expected<AreasPage> loadAreasPage(int64_t afterId = 0, int64_t limit = kLoadBatchSize) const;
    [[nodiscard]] ll::Expected<TrustPage>
    loadTrustPage(TrustCursor const& cursor = {}, int64_t limit = kLoadBatchSize) const;
    [[nodiscard]] ll::Expected<LoadedLandData> loadAll() const;

    // Atomic multi-table / multi-row writes (executeTransactionAsync)
    void createLandWithAreaAsync(LandRecord const& land, AreaRecord const& area, DbCallback onDone = {});
    void deleteLandAsync(int64_t landId, DbCallback onDone = {});
    void deleteLandsBatchAsync(std::vector<int64_t> const& landIds, DbCallback onDone = {});
    void
    batchTransferOwnerAsync(std::vector<LandTransferEntry> const& entries, int64_t updatedAt, DbCallback onDone = {});

    // Area & trust writes (atomic with sks_lands.updated_at)
    void insertAreaAsync(AreaRecord const& area, DbCallback onDone = {});
    void updateAreaBoundsAsync(
        int64_t           landId,
        int64_t           areaId,
        AreaBounds const& bounds,
        int64_t           updatedAt,
        DbCallback        onDone = {}
    );
    void deleteAreaAsync(int64_t landId, int64_t areaId, int64_t updatedAt, DbCallback onDone = {});

    void upsertTrustAsync(
        int64_t          landId,
        std::string_view targetId,
        TrustRole        role,
        int64_t          timestamp,
        DbCallback       onDone = {}
    );
    void removeTrustAsync(int64_t landId, std::string_view targetId, int64_t updatedAt, DbCallback onDone = {});

    // Single-row land attribute updates (executeAsync)
    void renameLandAsync(int64_t landId, std::string_view newName, int64_t updatedAt, DbCallback onDone = {});
    void updatePriorityAsync(int64_t landId, int32_t priority, int64_t updatedAt, DbCallback onDone = {});
    void updateFlagsAsync(
        int64_t    landId,
        uint64_t   guestFlags,
        uint64_t   allyFlags,
        uint64_t   memberFlags,
        uint64_t   envFlags,
        int64_t    updatedAt,
        DbCallback onDone = {}
    );

    void cancelPendingCallbacks();

private:
    [[nodiscard]] DbCallback wrapCallback(std::string_view operation, DbCallback onDone) const;

    ll::io::Logger&                   mLogger;
    std::shared_ptr<std::atomic_bool> mAlive;
    mutable std::mutex                mIdMutex;
    int64_t                           mNextSystemLandId = kMinSystemLandId;
    int64_t                           mNextPlayerLandId = kMinPlayerLandId;
    int64_t                           mNextAreaId       = kMinAreaId;
    bool                              mIdsInitialized   = false;
};

} // namespace sks::lands
