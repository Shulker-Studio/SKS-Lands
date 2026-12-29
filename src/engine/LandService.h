#pragma once

#include "config/LandsConfig.h"
#include "model/LandModels.h"
#include "sks/lands/ILandService.h"
#include "sks/lands/LandChangedEvent.h"
#include "spatial/SpatialIndex.h"
#include "storage/LandRepository.h"

#include "ll/api/Expected.h"
#include "ll/api/io/Logger.h"

#include <parallel_hashmap/phmap.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace sks::lands {

// Lightweight quota injected by caller (decoupled from RankBridge).
struct LandQuota {
    int32_t maxLands    = 5;
    int32_t maxAreas    = 8;
    int64_t maxBlocks   = 16384; // Horizontal projection dx * dz
    int32_t maxAreaSide = 256;
    bool    unlimited   = false;
};

// Mirrors sks::teams::TeamRole without depending on TeamBridge or sks-teams-api.
enum class LandTeamRole : int32_t {
    Invited = 0,
    Member  = 1,
    Officer = 2,
    Owner   = 3,
};

// teamId is always the full prefixed ID ("p:..." / "t:..." / "s:...").
// Returns std::nullopt when the player is not a member or team service is unavailable.
using TeamRoleQueryFn =
    std::function<std::optional<LandTeamRole>(std::string_view teamId, std::string_view playerXuid)>;

// Returns the player's current team ID (full prefixed "t:...") for name lookup fallback.
using PlayerTeamIdQueryFn = std::function<std::optional<std::string>(std::string_view playerXuid)>;

// Returns whether a player XUID is currently online (used for non-OP pending transfer).
using IsPlayerOnlineFn = std::function<bool(std::string_view playerXuid)>;

// Main-thread permission callback wired by L3.1 (PermissionCache).
using PermissionCheckFn = std::function<
    bool(std::string_view playerXuid, int32_t dimId, int32_t x, int32_t y, int32_t z, uint64_t flagBit)>;

template <typename T>
struct LandResult {
    LandOpError      error = LandOpError::Ok;
    std::optional<T> value{};

    [[nodiscard]] explicit operator bool() const noexcept { return error == LandOpError::Ok; }
};

struct LandInfo {
    int64_t     id              = 0;
    std::string ownerId;
    OwnerKind   ownerKind       = OwnerKind::Invalid;
    std::string name;
    int32_t     priority        = 0;
    uint64_t    guestFlags      = 0;
    uint64_t    allyFlags       = 0;
    uint64_t    memberFlags     = 0;
    uint64_t    envFlags        = 0;
    uint16_t    adminTrustCount = 0;
    uint32_t    revision        = 0;
    int64_t     createdAt       = 0;
    int64_t     updatedAt       = 0;
    size_t      areaCount       = 0;
    int64_t     totalBlocks     = 0;
};

struct LandTrustEntry {
    std::string targetId;
    TrustRole   role = TrustRole::Member;
};

struct DisbandTransferResult {
    int64_t     landId = 0;
    std::string oldName;
    std::string newName;
    bool        renamed = false;
};

struct CreateLandParams {
    std::string_view ownerId;
    std::string_view name;
    AreaBounds       bounds{};
    LandQuota        quota{};
    int32_t          priority = 0;
    bool             isOp     = false;
};

class LandService final : public ILandService {
public:
    static constexpr size_t  kMaxNameChars = 24;
    static constexpr size_t  kMaxNameBytes = 64;
    static constexpr int64_t kMinTransferExpireSeconds = 1;

    LandService(LandRepository& repo, ll::io::Logger& logger, LandsConfig const& initialConfig = {});
    ~LandService() override = default;

    LandService(LandService const&)            = delete;
    LandService(LandService&&)                 = delete;
    LandService& operator=(LandService const&) = delete;
    LandService& operator=(LandService&&)      = delete;

    // ===== Lifecycle & Dependency Injection =====
    void           updateConfig(LandsConfig const& config);
    ll::Expected<> loadFromRepository();
    void           clear();

    void setTeamRoleQueryFn(TeamRoleQueryFn fn);
    void setPlayerTeamIdQueryFn(PlayerTeamIdQueryFn fn);
    void setIsPlayerOnlineFn(IsPlayerOnlineFn fn);
    void setPermissionCheckFn(PermissionCheckFn fn);

    // ===== Validation Helpers (pure, static) =====
    [[nodiscard]] static bool    validateName(std::string_view name) noexcept;
    [[nodiscard]] static bool    validatePriority(int32_t priority, int32_t minPriority, int32_t maxPriority) noexcept;
    [[nodiscard]] static int32_t clampPriority(int32_t priority, int32_t minPriority, int32_t maxPriority) noexcept;
    [[nodiscard]] static AreaBounds normalizeBounds(AreaBounds bounds) noexcept;
    [[nodiscard]] static std::string disambiguateLandName(
        std::string_view baseName,
        int64_t          landId,
        size_t           maxChars = kMaxNameChars,
        size_t           maxBytes = kMaxNameBytes
    );
    [[nodiscard]] static int64_t nowSeconds() noexcept;
    [[nodiscard]] static int64_t nowMillis() noexcept;

    // ===== ILandService: Spatial queries (@threadsafe, std::shared_lock only) =====
    [[nodiscard]] std::optional<LandSnapshot> getLandAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const override;
    [[nodiscard]] std::optional<int64_t> getLandIdAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const override;
    [[nodiscard]] std::optional<std::string> getOwnerIdAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const override;
    [[nodiscard]] std::optional<std::string> getLandNameAt(
        int32_t dimId,
        int32_t x,
        int32_t y,
        int32_t z
    ) const override;

    // ===== ILandService: Permission checks (@mainthread) =====
    [[nodiscard]] bool canEditBlock(
        std::string_view playerXuid,
        int32_t          dimId,
        int32_t          x,
        int32_t          y,
        int32_t          z
    ) const override;
    [[nodiscard]] bool canInteract(
        std::string_view playerXuid,
        int32_t          dimId,
        int32_t          x,
        int32_t          y,
        int32_t          z
    ) const override;
    [[nodiscard]] bool hasFlagAt(
        std::string_view playerXuid,
        int32_t          dimId,
        int32_t          x,
        int32_t          y,
        int32_t          z,
        uint64_t         flagBit
    ) const override;

    // ===== Read-only Queries (@threadsafe, std::shared_lock only) =====
    [[nodiscard]] std::optional<LandInfo>       getLandInfo(int64_t landId) const;
    [[nodiscard]] std::optional<LandInfo>       getLandInfoAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const;
    [[nodiscard]] std::optional<AreaEntry>      queryBestAreaAt(int32_t dimId, int32_t x, int32_t y, int32_t z) const;
    [[nodiscard]] std::optional<int64_t>        findLandIdByAreaId(int64_t areaId) const;
    [[nodiscard]] std::vector<AreaEntry>        getLandAreas(int64_t landId) const;
    [[nodiscard]] std::vector<LandTrustEntry>   getLandTrustList(int64_t landId) const;
    [[nodiscard]] std::optional<TrustRole>      getTrustRole(int64_t landId, std::string_view targetId) const;
    [[nodiscard]] std::vector<int64_t>          getLandIdsByOwner(std::string_view ownerId) const;
    [[nodiscard]] size_t                        getLandCountByOwner(std::string_view ownerId) const;
    [[nodiscard]] int64_t                       getTotalBlocksByOwner(std::string_view ownerId) const;
    [[nodiscard]] std::vector<int64_t>          getOrphanTeamLandIds() const;
    [[nodiscard]] std::optional<int64_t>        findLandIdByName(
        std::string_view ownerId,
        std::string_view name
    ) const;
    [[nodiscard]] std::optional<int64_t> resolveLandIdForPlayer(
        std::string_view playerXuid,
        int32_t          idOrNumericName
    ) const;
    [[nodiscard]] std::optional<int64_t> resolveLandIdForPlayerByName(
        std::string_view playerXuid,
        std::string_view name
    ) const;
    [[nodiscard]] bool hasEnvFlagAt(int32_t dimId, int32_t x, int32_t y, int32_t z, uint64_t envFlagBit) const;
    [[nodiscard]] std::vector<int64_t> findOverlappingLandIds(
        AreaBounds const&      bounds,
        std::optional<int64_t> excludeAreaId = std::nullopt
    ) const;
    [[nodiscard]] size_t landCount() const noexcept;
    [[nodiscard]] size_t areaCount() const noexcept;
    [[nodiscard]] size_t globalAreaCount(int32_t dimId) const noexcept;
    [[nodiscard]] bool   areInSameLandOrWild(
        int32_t dimId,
        int32_t ax,
        int32_t ay,
        int32_t az,
        int32_t bx,
        int32_t by,
        int32_t bz
    ) const noexcept;

    // Zero-allocation read-locked inspection for PermissionCache (L3.1).
    // Callback MUST NOT re-enter LandService or touch BDS Level.
    template <typename Fn>
    bool inspectLandAt(int32_t dimId, int32_t x, int32_t y, int32_t z, Fn&& fn) const {
        std::shared_lock lock(mMutex);
        auto const       areaIdx = mSpatialIndex.queryAreaIndexAt(dimId, x, y, z);
        if (areaIdx == 0) {
            return false;
        }
        auto const* area = mSpatialIndex.getAreaByIndex(areaIdx);
        if (area == nullptr || area->alive == 0) {
            return false;
        }
        auto const landIt = mLandsById.find(area->landId);
        if (landIt == mLandsById.end()) {
            return false;
        }
        fn(landIt->second, *area);
        return true;
    }

    // ===== Land CRUD =====
    [[nodiscard]] LandResult<int64_t> createLand(CreateLandParams const& params);
    [[nodiscard]] LandOpError         deleteLand(int64_t landId);
    [[nodiscard]] LandResult<size_t>  deleteLandsByOwner(std::string_view ownerId);
    [[nodiscard]] LandOpError         renameLand(int64_t landId, std::string_view newName);
    [[nodiscard]] LandOpError         setPriority(int64_t landId, int32_t priority, bool isOp);
    [[nodiscard]] LandOpError         setFlags(
        int64_t  landId,
        uint64_t guestFlags,
        uint64_t allyFlags,
        uint64_t memberFlags,
        uint64_t envFlags
    );

    // ===== Area CRUD =====
    [[nodiscard]] LandResult<int64_t> addArea(
        int64_t           landId,
        AreaBounds const& bounds,
        LandQuota const&  quota,
        bool              isOp
    );
    [[nodiscard]] LandOpError updateAreaBounds(
        int64_t           landId,
        int64_t           areaId,
        AreaBounds const& bounds,
        LandQuota const&  quota,
        bool              isOp
    );
    [[nodiscard]] LandOpError removeArea(int64_t landId, int64_t areaId);

    // ===== Trust Management (keeps adminTrustCount strictly in sync) =====
    [[nodiscard]] LandOpError upsertTrust(int64_t landId, std::string_view targetId, TrustRole role);
    [[nodiscard]] LandOpError removeTrust(int64_t landId, std::string_view targetId);

    // ===== 4 Transfer Paths (§6) =====
    // Path 1: OP transfer (quota-exempt, no popup, checks only original owner's remaining lands for conflict;
    //         OP spawn sub-area transfer with higher priority over remaining server area is allowed).
    [[nodiscard]] LandOpError transferLandByOp(int64_t landId, std::string_view targetOwnerId);

    // Path 2: Personal <-> Team direct transfer (no popup).
    // p:<xuid> -> t:<id>: actor must be personal owner AND Officer/Owner in target team; validates team quota & name.
    // t:<id> -> p:<xuid>: actor must be Owner of original team; validates personal quota & name.
    [[nodiscard]] LandOpError transferPersonalToTeam(
        int64_t          landId,
        std::string_view actorXuid,
        std::string_view targetTeamId,
        LandQuota const& targetTeamQuota
    );
    [[nodiscard]] LandOpError transferTeamToPersonal(
        int64_t          landId,
        std::string_view actorXuid,
        std::string_view targetPlayerXuid,
        LandQuota const& targetPlayerQuota
    );

    // Path 3: Non-OP Player-to-Player 60s PendingTransfer.
    [[nodiscard]] LandResult<PendingTransfer> requestPlayerTransfer(
        int64_t          landId,
        std::string_view senderXuid,
        std::string_view targetXuid,
        int64_t          currentMillis = nowMillis()
    );
    [[nodiscard]] LandOpError acceptPendingTransfer(
        std::string_view targetXuid,
        LandQuota const& targetQuota,
        int64_t          currentMillis = nowMillis()
    );
    [[nodiscard]] LandOpError                    denyPendingTransfer(std::string_view targetXuid);
    [[nodiscard]] std::optional<PendingTransfer> getPendingTransfer(
        std::string_view targetXuid,
        int64_t          currentMillis = nowMillis()
    ) const;
    size_t cancelPendingTransferBySender(std::string_view senderXuid, int64_t landId = 0);
    size_t cancelPendingTransfersForLand(int64_t landId);
    size_t cancelPendingTransfersForPlayer(std::string_view playerXuid);
    size_t purgeExpiredPendingTransfers(int64_t currentMillis = nowMillis());

    // Path 4: Team disband passive transfer (t:<id> -> p:<ownerXuid>).
    // Quota-exempt; UTF-8-safe name disambiguation on collision.
    [[nodiscard]] LandResult<std::vector<DisbandTransferResult>> transferTeamLandsOnDisband(
        std::string_view teamId,
        std::string_view ownerXuid
    );

private:
    struct PendingEvent {
        int64_t          landId = 0;
        std::string      ownerId;
        LandChangeAction action = LandChangeAction::Created;
    };

    using OwnerNameMap = phmap::flat_hash_map<
        std::string,
        phmap::flat_hash_map<std::string, int64_t, StringHash, std::equal_to<>>,
        StringHash,
        std::equal_to<>>;
    using OwnerLandsMap  = phmap::flat_hash_map<std::string, std::vector<int64_t>, StringHash, std::equal_to<>>;
    using OwnerBlocksMap = phmap::flat_hash_map<std::string, int64_t, StringHash, std::equal_to<>>;
    using PendingMap     = phmap::flat_hash_map<std::string, PendingTransfer, StringHash, std::equal_to<>>;

    static void publishEvents(std::vector<PendingEvent> const& events) noexcept;
    static void publishEvent(int64_t landId, std::string ownerId, LandChangeAction action) noexcept;

    [[nodiscard]] bool        hasOwnerNameLocked(std::string_view ownerId, std::string_view name) const noexcept;
    void                      insertOwnerIndexLocked(std::string_view ownerId, std::string_view name, int64_t landId);
    void                      removeOwnerIndexLocked(std::string_view ownerId, std::string_view name, int64_t landId);
    void                      addOwnerBlocksLocked(std::string_view ownerId, int64_t delta);
    void                      subtractOwnerBlocksLocked(std::string_view ownerId, int64_t delta);
    [[nodiscard]] int64_t     getOwnerBlocksLocked(std::string_view ownerId) const noexcept;
    [[nodiscard]] size_t      getOwnerLandCountLocked(std::string_view ownerId) const noexcept;
    [[nodiscard]] int64_t     computeLandBlocksLocked(int64_t landId) const noexcept;
    [[nodiscard]] size_t      getLandAreaCountLocked(int64_t landId) const noexcept;

    [[nodiscard]] LandOpError checkAreaOverlapLocked(
        int64_t                targetLandId,
        AreaBounds const&      norm,
        bool                   allowCrossOwnerNesting,
        std::optional<int64_t> excludeAreaId
    ) const;
    [[nodiscard]] bool hasConflictWithOriginalOwnerLocked(
        LandRecord const& land,
        bool              allowHigherPriorityServerSubArea
    ) const;
    [[nodiscard]] bool checkTargetQuotaLocked(
        std::string_view targetOwnerId,
        int64_t          landAreaCount,
        int64_t          landBlocks,
        LandQuota const& quota
    ) const noexcept;

    // Single mutating helpers so adminTrustCount can never drift.
    static bool upsertTrustEntryLocked(LandRecord& land, std::string_view targetId, TrustRole role);
    static bool removeTrustEntryLocked(LandRecord& land, std::string_view targetId);

    size_t      erasePendingForLandLocked(int64_t landId);
    size_t      eraseExpiredPendingLocked(int64_t currentMillis);
    std::string makeUniqueDisambiguatedNameLocked(
        std::string_view targetOwnerId,
        std::string_view baseName,
        int64_t          landId
    ) const;
    std::string executeOwnerTransferLocked(
        LandRecord&      land,
        std::string_view newOwnerId,
        OwnerKind        newOwnerKind,
        std::string_view newName,
        int64_t          updatedAt
    );

    [[nodiscard]] std::optional<LandRecord const*> findLandLocked(int64_t landId) const noexcept;
    [[nodiscard]] std::optional<int64_t>           findLandIdByOwnerNameLocked(
        std::string_view ownerId,
        std::string_view name
    ) const noexcept;

    LandRepository&                     mRepo;
    ll::io::Logger&                     mLogger;
    mutable std::shared_mutex           mMutex;
    LandsConfig                         mConfig;
    SpatialIndex                        mSpatialIndex;
    phmap::flat_hash_map<int64_t, LandRecord> mLandsById;
    OwnerLandsMap                       mOwnerToLandIds;
    OwnerNameMap                        mOwnerNameToLandId;
    OwnerBlocksMap                      mOwnerTotalBlocks;
    PendingMap                          mPendingByTarget;

    TeamRoleQueryFn     mTeamRoleQueryFn;
    PlayerTeamIdQueryFn mPlayerTeamIdQueryFn;
    IsPlayerOnlineFn    mIsPlayerOnlineFn;
    PermissionCheckFn   mPermissionCheckFn;
};

} // namespace sks::lands
