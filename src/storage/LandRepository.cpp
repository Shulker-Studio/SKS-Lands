#include "storage/LandRepository.h"

#include "sks/core/Core.h"
#include "sks/core/DbService.h"
#include "sks/core/OwnerId.hpp"
#include "sks/core/Types.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>
#include <variant>

namespace sks::lands {

namespace {

constexpr int64_t kDbTrustRoleMember = 1;
constexpr int64_t kDbTrustRoleAdmin  = 2;

constexpr std::string_view kSchemaV1Sql = R"sql(
CREATE TABLE IF NOT EXISTS sks_lands (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    owner_id     TEXT    NOT NULL,
    name         TEXT    NOT NULL,
    priority     INTEGER NOT NULL DEFAULT 0,
    guest_flags  INTEGER NOT NULL DEFAULT 0,
    ally_flags   INTEGER NOT NULL DEFAULT 0,
    member_flags INTEGER NOT NULL DEFAULT 0,
    env_flags    INTEGER NOT NULL DEFAULT 0,
    created_at   INTEGER NOT NULL,
    updated_at   INTEGER NOT NULL,
    UNIQUE(owner_id, name)
);
CREATE INDEX IF NOT EXISTS idx_sks_lands_owner ON sks_lands(owner_id);

CREATE TABLE IF NOT EXISTS sks_lands_areas (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    land_id    INTEGER NOT NULL,
    dim_id     INTEGER NOT NULL,
    min_x      INTEGER NOT NULL,
    min_y      INTEGER NOT NULL,
    min_z      INTEGER NOT NULL,
    max_x      INTEGER NOT NULL,
    max_y      INTEGER NOT NULL,
    max_z      INTEGER NOT NULL,
    is_3d      INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL,
    FOREIGN KEY (land_id) REFERENCES sks_lands(id) ON DELETE CASCADE
);
CREATE INDEX IF NOT EXISTS idx_sks_lands_areas_land ON sks_lands_areas(land_id);
CREATE INDEX IF NOT EXISTS idx_sks_lands_areas_dim  ON sks_lands_areas(dim_id);

CREATE TABLE IF NOT EXISTS sks_lands_trust (
    land_id    INTEGER NOT NULL,
    target_id  TEXT    NOT NULL,
    role       INTEGER NOT NULL,
    created_at INTEGER NOT NULL,
    PRIMARY KEY (land_id, target_id),
    FOREIGN KEY (land_id) REFERENCES sks_lands(id) ON DELETE CASCADE
);
)sql";

constexpr std::string_view kHasSqliteSequenceSql =
    "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'sqlite_sequence';";
constexpr std::string_view kSelectSequenceSql  = "SELECT seq FROM sqlite_sequence WHERE name = ?1;";
constexpr std::string_view kMaxSystemLandIdSql = "SELECT MAX(id) FROM sks_lands WHERE id >= 1 AND id <= 999;";
constexpr std::string_view kMaxPlayerLandIdSql = "SELECT MAX(id) FROM sks_lands WHERE id >= 1000;";
constexpr std::string_view kMaxAreaIdSql       = "SELECT MAX(id) FROM sks_lands_areas;";

constexpr std::string_view kSelectLandsPageSql =
    "SELECT id, owner_id, name, priority, guest_flags, ally_flags, member_flags, env_flags, created_at, updated_at "
    "FROM sks_lands WHERE id > ?1 ORDER BY id ASC LIMIT ?2;";
constexpr std::string_view kSelectAreasPageSql =
    "SELECT id, land_id, dim_id, min_x, min_y, min_z, max_x, max_y, max_z, is_3d, created_at "
    "FROM sks_lands_areas WHERE id > ?1 ORDER BY id ASC LIMIT ?2;";
constexpr std::string_view kSelectTrustPageSql =
    "SELECT land_id, target_id, role, created_at FROM sks_lands_trust "
    "WHERE (land_id > ?1) OR (land_id = ?2 AND target_id > ?3) "
    "ORDER BY land_id ASC, target_id ASC LIMIT ?4;";

constexpr std::string_view kInsertLandSql =
    "INSERT INTO sks_lands "
    "(id, owner_id, name, priority, guest_flags, ally_flags, member_flags, env_flags, created_at, updated_at) "
    "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10);";
constexpr std::string_view kInsertAreaSql =
    "INSERT INTO sks_lands_areas "
    "(id, land_id, dim_id, min_x, min_y, min_z, max_x, max_y, max_z, is_3d, created_at) "
    "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11);";
constexpr std::string_view kUpdateAreaBoundsSql =
    "UPDATE sks_lands_areas "
    "SET dim_id = ?1, min_x = ?2, min_y = ?3, min_z = ?4, max_x = ?5, max_y = ?6, max_z = ?7, is_3d = ?8 "
    "WHERE id = ?9 AND land_id = ?10;";
constexpr std::string_view kDeleteAreaSql = "DELETE FROM sks_lands_areas WHERE id = ?1 AND land_id = ?2;";
constexpr std::string_view kDeleteAreasByLandSql = "DELETE FROM sks_lands_areas WHERE land_id = ?1;";

constexpr std::string_view kUpsertTrustSql =
    "INSERT INTO sks_lands_trust (land_id, target_id, role, created_at) VALUES (?1, ?2, ?3, ?4) "
    "ON CONFLICT(land_id, target_id) DO UPDATE SET role = excluded.role;";
constexpr std::string_view kDeleteTrustSql       = "DELETE FROM sks_lands_trust WHERE land_id = ?1 AND target_id = ?2;";
constexpr std::string_view kDeleteTrustByLandSql = "DELETE FROM sks_lands_trust WHERE land_id = ?1;";

constexpr std::string_view kDeleteLandSql        = "DELETE FROM sks_lands WHERE id = ?1;";
constexpr std::string_view kUpdateLandOwnerSql   =
    "UPDATE sks_lands SET owner_id = ?1, name = ?2, updated_at = ?3 WHERE id = ?4;";
constexpr std::string_view kUpdateLandNameSql     = "UPDATE sks_lands SET name = ?1, updated_at = ?2 WHERE id = ?3;";
constexpr std::string_view kUpdateLandPrioritySql = "UPDATE sks_lands SET priority = ?1, updated_at = ?2 WHERE id = ?3;";
constexpr std::string_view kUpdateLandFlagsSql    =
    "UPDATE sks_lands "
    "SET guest_flags = ?1, ally_flags = ?2, member_flags = ?3, env_flags = ?4, updated_at = ?5 "
    "WHERE id = ?6;";
constexpr std::string_view kTouchLandUpdatedAtSql = "UPDATE sks_lands SET updated_at = ?1 WHERE id = ?2;";

[[nodiscard]] std::string const* getText(sks::core::DbRow const& row, size_t idx) noexcept {
    if (idx >= row.size()) {
        return nullptr;
    }
    return std::get_if<std::string>(&row[idx]);
}

[[nodiscard]] int64_t const* getInt(sks::core::DbRow const& row, size_t idx) noexcept {
    if (idx >= row.size()) {
        return nullptr;
    }
    return std::get_if<int64_t>(&row[idx]);
}

[[nodiscard]] constexpr bool fitsInt32(int64_t value) noexcept {
    return value >= std::numeric_limits<int32_t>::min() && value <= std::numeric_limits<int32_t>::max();
}

[[nodiscard]] constexpr int64_t satAddOne(int64_t value) noexcept {
    if (value >= std::numeric_limits<int64_t>::max()) {
        return std::numeric_limits<int64_t>::max();
    }
    return value + 1;
}

[[nodiscard]] constexpr AreaBounds normalizeBounds(AreaBounds bounds) noexcept {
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

[[nodiscard]] constexpr int64_t trustRoleToDb(TrustRole role) noexcept {
    return role == TrustRole::Admin ? kDbTrustRoleAdmin : kDbTrustRoleMember;
}

[[nodiscard]] constexpr std::optional<TrustRole> parseTrustRole(int64_t raw) noexcept {
    switch (raw) {
    case kDbTrustRoleMember:
        return TrustRole::Member;
    case kDbTrustRoleAdmin:
        return TrustRole::Admin;
    default:
        return std::nullopt;
    }
}

[[nodiscard]] ll::Expected<int64_t> querySingleInt(
    sks::core::DbService&              database,
    std::string_view                   sql,
    std::vector<sks::core::DbValue> const& params = {}
) {
    auto res = database.query(sql, params);
    if (!res) {
        return ll::forwardError(res.error());
    }
    if (res.value().empty()) {
        return int64_t{0};
    }
    auto const* valuePtr = getInt(res.value().front(), 0);
    return valuePtr != nullptr ? *valuePtr : int64_t{0};
}

[[nodiscard]] sks::core::DbStatement makeInsertAreaStatement(AreaRecord const& area) {
    AreaBounds const norm = normalizeBounds(area.bounds);
    return {
        std::string{kInsertAreaSql},
        {area.id,
         area.landId,
         static_cast<int64_t>(norm.dimId),
         static_cast<int64_t>(norm.minX),
         static_cast<int64_t>(norm.minY),
         static_cast<int64_t>(norm.minZ),
         static_cast<int64_t>(norm.maxX),
         static_cast<int64_t>(norm.maxY),
         static_cast<int64_t>(norm.maxZ),
         static_cast<int64_t>(norm.is3d),
         area.createdAt}
    };
}

} // namespace

LandRepository::LandRepository(ll::io::Logger& logger)
: mLogger(logger),
  mAlive(std::make_shared<std::atomic_bool>(true)) {}

LandRepository::~LandRepository() {
    mAlive->store(false, std::memory_order_release);
    sks::core::db().cancelByOwner(kOwnerMod);
}

ll::Expected<> LandRepository::migrate() {
    auto res = sks::core::db().runMigration("sks-lands", 1, kSchemaV1Sql);
    if (!res) {
        mLogger.error("Failed to migrate SKS-Lands database schema: {}", res.error().message());
        return ll::forwardError(res.error());
    }
    return {};
}

ll::Expected<> LandRepository::initIdGenerators() {
    auto& database = sks::core::db();

    auto seqTableRes = database.query(kHasSqliteSequenceSql);
    if (!seqTableRes) {
        mLogger.error("Failed to check sqlite_sequence existence: {}", seqTableRes.error().message());
        return ll::forwardError(seqTableRes.error());
    }
    bool const hasSqliteSequence = !seqTableRes.value().empty();

    int64_t landsSeq = 0;
    int64_t areasSeq = 0;
    if (hasSqliteSequence) {
        auto landsSeqRes = querySingleInt(database, kSelectSequenceSql, {std::string{"sks_lands"}});
        if (!landsSeqRes) {
            mLogger.error("Failed to read sqlite_sequence for sks_lands: {}", landsSeqRes.error().message());
            return ll::forwardError(landsSeqRes.error());
        }
        landsSeq = std::max<int64_t>(0, landsSeqRes.value());

        auto areasSeqRes = querySingleInt(database, kSelectSequenceSql, {std::string{"sks_lands_areas"}});
        if (!areasSeqRes) {
            mLogger.error("Failed to read sqlite_sequence for sks_lands_areas: {}", areasSeqRes.error().message());
            return ll::forwardError(areasSeqRes.error());
        }
        areasSeq = std::max<int64_t>(0, areasSeqRes.value());
    }

    auto maxSystemRes = querySingleInt(database, kMaxSystemLandIdSql);
    if (!maxSystemRes) {
        mLogger.error("Failed to query max system land id: {}", maxSystemRes.error().message());
        return ll::forwardError(maxSystemRes.error());
    }
    auto maxPlayerRes = querySingleInt(database, kMaxPlayerLandIdSql);
    if (!maxPlayerRes) {
        mLogger.error("Failed to query max player land id: {}", maxPlayerRes.error().message());
        return ll::forwardError(maxPlayerRes.error());
    }
    auto maxAreaRes = querySingleInt(database, kMaxAreaIdSql);
    if (!maxAreaRes) {
        mLogger.error("Failed to query max area id: {}", maxAreaRes.error().message());
        return ll::forwardError(maxAreaRes.error());
    }

    int64_t const nextSystem = std::max(kMinSystemLandId, satAddOne(std::max<int64_t>(0, maxSystemRes.value())));
    int64_t const nextPlayer = std::max(
        {kMinPlayerLandId, satAddOne(std::max<int64_t>(0, maxPlayerRes.value())), satAddOne(landsSeq)}
    );
    int64_t const nextArea =
        std::max({kMinAreaId, satAddOne(std::max<int64_t>(0, maxAreaRes.value())), satAddOne(areasSeq)});

    {
        std::lock_guard lock(mIdMutex);
        mNextSystemLandId = nextSystem;
        mNextPlayerLandId = nextPlayer;
        mNextAreaId       = nextArea;
        mIdsInitialized   = true;
    }

    mLogger.debug(
        "Initialized land ID generators: nextSystem={}, nextPlayer={}, nextArea={}, sqliteSequence={}",
        nextSystem,
        nextPlayer,
        nextArea,
        hasSqliteSequence
    );
    return {};
}

int64_t LandRepository::allocateSystemLandId() {
    std::lock_guard lock(mIdMutex);
    if (!mIdsInitialized) {
        mLogger.warn("allocateSystemLandId called before initIdGenerators; using fallback counter.");
    }
    if (mNextSystemLandId <= kMaxSystemLandId) {
        return mNextSystemLandId++;
    }
    mLogger.warn(
        "System land ID range [1, {}] exhausted; overflowing to player ID range at {}.",
        kMaxSystemLandId,
        mNextPlayerLandId
    );
    return mNextPlayerLandId++;
}

int64_t LandRepository::allocatePlayerLandId() {
    std::lock_guard lock(mIdMutex);
    if (!mIdsInitialized) {
        mLogger.warn("allocatePlayerLandId called before initIdGenerators; using fallback counter.");
    }
    return mNextPlayerLandId++;
}

int64_t LandRepository::allocateAreaId() {
    std::lock_guard lock(mIdMutex);
    if (!mIdsInitialized) {
        mLogger.warn("allocateAreaId called before initIdGenerators; using fallback counter.");
    }
    return mNextAreaId++;
}

ll::Expected<LandsPage> LandRepository::loadLandsPage(int64_t afterId, int64_t limit) const {
    int64_t const safeLimit = limit < 1 ? kLoadBatchSize : limit;
    auto          res       = sks::core::db().query(kSelectLandsPageSql, {afterId, safeLimit});
    if (!res) {
        mLogger.error("Failed to load sks_lands page after id {}: {}", afterId, res.error().message());
        return ll::forwardError(res.error());
    }

    auto const& rawRows = res.value();
    LandsPage   page{};
    page.nextAfterId = afterId;
    page.hasMore     = rawRows.size() >= static_cast<size_t>(safeLimit);
    page.rows.reserve(rawRows.size());

    for (auto const& row : rawRows) {
        auto const* idPtr = getInt(row, 0);
        if (idPtr == nullptr) {
            mLogger.warn("Skipping malformed sks_lands row with missing id.");
            continue;
        }
        page.nextAfterId = *idPtr;

        auto const* ownerPtr       = getText(row, 1);
        auto const* namePtr        = getText(row, 2);
        auto const* priorityPtr    = getInt(row, 3);
        auto const* guestFlagsPtr  = getInt(row, 4);
        auto const* allyFlagsPtr   = getInt(row, 5);
        auto const* memberFlagsPtr = getInt(row, 6);
        auto const* envFlagsPtr    = getInt(row, 7);
        auto const* createdAtPtr   = getInt(row, 8);
        auto const* updatedAtPtr   = getInt(row, 9);

        if (ownerPtr == nullptr || namePtr == nullptr || priorityPtr == nullptr || guestFlagsPtr == nullptr
            || allyFlagsPtr == nullptr || memberFlagsPtr == nullptr || envFlagsPtr == nullptr
            || createdAtPtr == nullptr || updatedAtPtr == nullptr || !fitsInt32(*priorityPtr)) {
            mLogger.warn("Skipping malformed sks_lands row id={}.", *idPtr);
            continue;
        }

        auto const ownerView = sks::core::OwnerId::parse(*ownerPtr);
        if (ownerView.kind == OwnerKind::Invalid) {
            mLogger.warn("Skipping sks_lands row id={} with invalid owner_id='{}'.", *idPtr, *ownerPtr);
            continue;
        }

        LandRecord record{};
        record.id          = *idPtr;
        record.ownerId     = *ownerPtr;
        record.ownerKind   = ownerView.kind;
        record.name        = *namePtr;
        record.priority    = static_cast<int32_t>(*priorityPtr);
        record.guestFlags  = static_cast<uint64_t>(*guestFlagsPtr);
        record.allyFlags   = static_cast<uint64_t>(*allyFlagsPtr);
        record.memberFlags = static_cast<uint64_t>(*memberFlagsPtr);
        record.envFlags    = static_cast<uint64_t>(*envFlagsPtr);
        record.createdAt   = *createdAtPtr;
        record.updatedAt   = *updatedAtPtr;
        page.rows.push_back(std::move(record));
    }

    return page;
}

ll::Expected<AreasPage> LandRepository::loadAreasPage(int64_t afterId, int64_t limit) const {
    int64_t const safeLimit = limit < 1 ? kLoadBatchSize : limit;
    auto          res       = sks::core::db().query(kSelectAreasPageSql, {afterId, safeLimit});
    if (!res) {
        mLogger.error("Failed to load sks_lands_areas page after id {}: {}", afterId, res.error().message());
        return ll::forwardError(res.error());
    }

    auto const& rawRows = res.value();
    AreasPage   page{};
    page.nextAfterId = afterId;
    page.hasMore     = rawRows.size() >= static_cast<size_t>(safeLimit);
    page.rows.reserve(rawRows.size());

    for (auto const& row : rawRows) {
        auto const* idPtr = getInt(row, 0);
        if (idPtr == nullptr) {
            mLogger.warn("Skipping malformed sks_lands_areas row with missing id.");
            continue;
        }
        page.nextAfterId = *idPtr;

        auto const* landIdPtr    = getInt(row, 1);
        auto const* dimIdPtr     = getInt(row, 2);
        auto const* minXPtr      = getInt(row, 3);
        auto const* minYPtr      = getInt(row, 4);
        auto const* minZPtr      = getInt(row, 5);
        auto const* maxXPtr      = getInt(row, 6);
        auto const* maxYPtr      = getInt(row, 7);
        auto const* maxZPtr      = getInt(row, 8);
        auto const* is3dPtr      = getInt(row, 9);
        auto const* createdAtPtr = getInt(row, 10);

        if (landIdPtr == nullptr || dimIdPtr == nullptr || minXPtr == nullptr || minYPtr == nullptr
            || minZPtr == nullptr || maxXPtr == nullptr || maxYPtr == nullptr || maxZPtr == nullptr
            || is3dPtr == nullptr || createdAtPtr == nullptr || !fitsInt32(*dimIdPtr) || !fitsInt32(*minXPtr)
            || !fitsInt32(*minYPtr) || !fitsInt32(*minZPtr) || !fitsInt32(*maxXPtr) || !fitsInt32(*maxYPtr)
            || !fitsInt32(*maxZPtr)) {
            mLogger.warn("Skipping malformed sks_lands_areas row id={}.", *idPtr);
            continue;
        }

        AreaRecord area{};
        area.id     = *idPtr;
        area.landId = *landIdPtr;
        area.bounds = normalizeBounds(
            AreaBounds{
                .dimId = static_cast<int32_t>(*dimIdPtr),
                .minX  = static_cast<int32_t>(*minXPtr),
                .minY  = static_cast<int32_t>(*minYPtr),
                .minZ  = static_cast<int32_t>(*minZPtr),
                .maxX  = static_cast<int32_t>(*maxXPtr),
                .maxY  = static_cast<int32_t>(*maxYPtr),
                .maxZ  = static_cast<int32_t>(*maxZPtr),
                .is3d  = *is3dPtr != 0 ? uint8_t{1} : uint8_t{0},
            }
        );
        area.createdAt = *createdAtPtr;
        page.rows.push_back(area);
    }

    return page;
}

ll::Expected<TrustPage> LandRepository::loadTrustPage(TrustCursor const& cursor, int64_t limit) const {
    int64_t const safeLimit = limit < 1 ? kLoadBatchSize : limit;
    auto          res =
        sks::core::db().query(kSelectTrustPageSql, {cursor.landId, cursor.landId, cursor.targetId, safeLimit});
    if (!res) {
        mLogger.error(
            "Failed to load sks_lands_trust page after ({}, '{}'): {}",
            cursor.landId,
            cursor.targetId,
            res.error().message()
        );
        return ll::forwardError(res.error());
    }

    auto const& rawRows = res.value();
    TrustPage   page{};
    page.nextCursor = cursor;
    page.hasMore    = rawRows.size() >= static_cast<size_t>(safeLimit);
    page.rows.reserve(rawRows.size());

    for (auto const& row : rawRows) {
        auto const* landIdPtr   = getInt(row, 0);
        auto const* targetIdPtr = getText(row, 1);
        if (landIdPtr == nullptr || targetIdPtr == nullptr) {
            mLogger.warn("Skipping malformed sks_lands_trust row with missing composite key.");
            continue;
        }
        page.nextCursor.landId   = *landIdPtr;
        page.nextCursor.targetId = *targetIdPtr;

        auto const* rolePtr      = getInt(row, 2);
        auto const* createdAtPtr = getInt(row, 3);
        if (rolePtr == nullptr || createdAtPtr == nullptr) {
            mLogger.warn("Skipping malformed sks_lands_trust row ({}, '{}').", *landIdPtr, *targetIdPtr);
            continue;
        }

        auto const role = parseTrustRole(*rolePtr);
        if (!role.has_value()) {
            mLogger.warn(
                "Skipping sks_lands_trust row ({}, '{}') with invalid role={}.",
                *landIdPtr,
                *targetIdPtr,
                *rolePtr
            );
            continue;
        }

        TrustRecord trust{};
        trust.landId    = *landIdPtr;
        trust.targetId  = *targetIdPtr;
        trust.role      = *role;
        trust.createdAt = *createdAtPtr;
        page.rows.push_back(std::move(trust));
    }

    return page;
}

ll::Expected<LoadedLandData> LandRepository::loadAll() const {
    LoadedLandData data{};

    int64_t landCursor = 0;
    for (;;) {
        auto pageRes = loadLandsPage(landCursor, kLoadBatchSize);
        if (!pageRes) {
            return ll::forwardError(pageRes.error());
        }
        auto& page = pageRes.value();
        for (auto& row : page.rows) {
            data.lands.push_back(std::move(row));
        }
        if (!page.hasMore || page.nextAfterId <= landCursor) {
            break;
        }
        landCursor = page.nextAfterId;
    }

    int64_t areaCursor = 0;
    for (;;) {
        auto pageRes = loadAreasPage(areaCursor, kLoadBatchSize);
        if (!pageRes) {
            return ll::forwardError(pageRes.error());
        }
        auto& page = pageRes.value();
        for (auto& row : page.rows) {
            data.areas.push_back(row);
        }
        if (!page.hasMore || page.nextAfterId <= areaCursor) {
            break;
        }
        areaCursor = page.nextAfterId;
    }

    TrustCursor trustCursor{};
    for (;;) {
        auto pageRes = loadTrustPage(trustCursor, kLoadBatchSize);
        if (!pageRes) {
            return ll::forwardError(pageRes.error());
        }
        auto& page = pageRes.value();
        for (auto& row : page.rows) {
            data.trusts.push_back(std::move(row));
        }
        bool const advanced = page.nextCursor.landId > trustCursor.landId
                           || (page.nextCursor.landId == trustCursor.landId
                               && page.nextCursor.targetId > trustCursor.targetId);
        if (!page.hasMore || !advanced) {
            break;
        }
        trustCursor = std::move(page.nextCursor);
    }

    return data;
}

void LandRepository::createLandWithAreaAsync(LandRecord const& land, AreaRecord const& area, DbCallback onDone) {
    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(2);
    stmts.push_back(
        {std::string{kInsertLandSql},
         {land.id,
          land.ownerId,
          land.name,
          static_cast<int64_t>(land.priority),
          static_cast<int64_t>(land.guestFlags),
          static_cast<int64_t>(land.allyFlags),
          static_cast<int64_t>(land.memberFlags),
          static_cast<int64_t>(land.envFlags),
          land.createdAt,
          land.updatedAt}}
    );
    stmts.push_back(makeInsertAreaStatement(area));

    sks::core::db().executeTransactionAsync(
        kOwnerMod,
        std::move(stmts),
        wrapCallback("createLandWithArea", std::move(onDone))
    );
}

void LandRepository::deleteLandAsync(int64_t landId, DbCallback onDone) {
    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(3);
    stmts.push_back({std::string{kDeleteTrustByLandSql}, {landId}});
    stmts.push_back({std::string{kDeleteAreasByLandSql}, {landId}});
    stmts.push_back({std::string{kDeleteLandSql}, {landId}});

    sks::core::db().executeTransactionAsync(kOwnerMod, std::move(stmts), wrapCallback("deleteLand", std::move(onDone)));
}

void LandRepository::deleteLandsBatchAsync(std::vector<int64_t> const& landIds, DbCallback onDone) {
    if (landIds.empty()) {
        if (onDone) {
            onDone(int64_t{0});
        }
        return;
    }

    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(landIds.size() * 3);
    for (int64_t landId : landIds) {
        stmts.push_back({std::string{kDeleteTrustByLandSql}, {landId}});
        stmts.push_back({std::string{kDeleteAreasByLandSql}, {landId}});
        stmts.push_back({std::string{kDeleteLandSql}, {landId}});
    }

    sks::core::db().executeTransactionAsync(
        kOwnerMod,
        std::move(stmts),
        wrapCallback("deleteLandsBatch", std::move(onDone))
    );
}

void LandRepository::batchTransferOwnerAsync(
    std::vector<LandTransferEntry> const& entries,
    int64_t                               updatedAt,
    DbCallback                            onDone
) {
    if (entries.empty()) {
        if (onDone) {
            onDone(int64_t{0});
        }
        return;
    }

    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(entries.size() * 2);
    for (auto const& entry : entries) {
        stmts.push_back(
            {std::string{kUpdateLandOwnerSql}, {entry.newOwnerId, entry.newName, updatedAt, entry.landId}}
        );
        if (!entry.removeTrustTargetId.empty()) {
            stmts.push_back({std::string{kDeleteTrustSql}, {entry.landId, entry.removeTrustTargetId}});
        }
    }

    sks::core::db().executeTransactionAsync(
        kOwnerMod,
        std::move(stmts),
        wrapCallback("batchTransferOwner", std::move(onDone))
    );
}

void LandRepository::insertAreaAsync(AreaRecord const& area, DbCallback onDone) {
    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(2);
    stmts.push_back(makeInsertAreaStatement(area));
    stmts.push_back({std::string{kTouchLandUpdatedAtSql}, {area.createdAt, area.landId}});

    sks::core::db().executeTransactionAsync(kOwnerMod, std::move(stmts), wrapCallback("insertArea", std::move(onDone)));
}

void LandRepository::updateAreaBoundsAsync(
    int64_t           landId,
    int64_t           areaId,
    AreaBounds const& bounds,
    int64_t           updatedAt,
    DbCallback        onDone
) {
    AreaBounds const norm = normalizeBounds(bounds);

    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(2);
    stmts.push_back(
        {std::string{kUpdateAreaBoundsSql},
         {static_cast<int64_t>(norm.dimId),
          static_cast<int64_t>(norm.minX),
          static_cast<int64_t>(norm.minY),
          static_cast<int64_t>(norm.minZ),
          static_cast<int64_t>(norm.maxX),
          static_cast<int64_t>(norm.maxY),
          static_cast<int64_t>(norm.maxZ),
          static_cast<int64_t>(norm.is3d),
          areaId,
          landId}}
    );
    stmts.push_back({std::string{kTouchLandUpdatedAtSql}, {updatedAt, landId}});

    sks::core::db().executeTransactionAsync(
        kOwnerMod,
        std::move(stmts),
        wrapCallback("updateAreaBounds", std::move(onDone))
    );
}

void LandRepository::deleteAreaAsync(int64_t landId, int64_t areaId, int64_t updatedAt, DbCallback onDone) {
    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(2);
    stmts.push_back({std::string{kDeleteAreaSql}, {areaId, landId}});
    stmts.push_back({std::string{kTouchLandUpdatedAtSql}, {updatedAt, landId}});

    sks::core::db().executeTransactionAsync(kOwnerMod, std::move(stmts), wrapCallback("deleteArea", std::move(onDone)));
}

void LandRepository::upsertTrustAsync(
    int64_t          landId,
    std::string_view targetId,
    TrustRole        role,
    int64_t          timestamp,
    DbCallback       onDone
) {
    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(2);
    stmts.push_back({std::string{kUpsertTrustSql}, {landId, std::string{targetId}, trustRoleToDb(role), timestamp}});
    stmts.push_back({std::string{kTouchLandUpdatedAtSql}, {timestamp, landId}});

    sks::core::db().executeTransactionAsync(
        kOwnerMod,
        std::move(stmts),
        wrapCallback("upsertTrust", std::move(onDone))
    );
}

void LandRepository::removeTrustAsync(int64_t landId, std::string_view targetId, int64_t updatedAt, DbCallback onDone) {
    std::vector<sks::core::DbStatement> stmts;
    stmts.reserve(2);
    stmts.push_back({std::string{kDeleteTrustSql}, {landId, std::string{targetId}}});
    stmts.push_back({std::string{kTouchLandUpdatedAtSql}, {updatedAt, landId}});

    sks::core::db().executeTransactionAsync(
        kOwnerMod,
        std::move(stmts),
        wrapCallback("removeTrust", std::move(onDone))
    );
}

void LandRepository::renameLandAsync(int64_t landId, std::string_view newName, int64_t updatedAt, DbCallback onDone) {
    sks::core::db().executeAsync(
        kOwnerMod,
        std::string{kUpdateLandNameSql},
        {std::string{newName}, updatedAt, landId},
        wrapCallback("renameLand", std::move(onDone))
    );
}

void LandRepository::updatePriorityAsync(int64_t landId, int32_t priority, int64_t updatedAt, DbCallback onDone) {
    sks::core::db().executeAsync(
        kOwnerMod,
        std::string{kUpdateLandPrioritySql},
        {static_cast<int64_t>(priority), updatedAt, landId},
        wrapCallback("updatePriority", std::move(onDone))
    );
}

void LandRepository::updateFlagsAsync(
    int64_t    landId,
    uint64_t   guestFlags,
    uint64_t   allyFlags,
    uint64_t   memberFlags,
    uint64_t   envFlags,
    int64_t    updatedAt,
    DbCallback onDone
) {
    sks::core::db().executeAsync(
        kOwnerMod,
        std::string{kUpdateLandFlagsSql},
        {static_cast<int64_t>(guestFlags),
         static_cast<int64_t>(allyFlags),
         static_cast<int64_t>(memberFlags),
         static_cast<int64_t>(envFlags),
         updatedAt,
         landId},
        wrapCallback("updateFlags", std::move(onDone))
    );
}

void LandRepository::cancelPendingCallbacks() { sks::core::db().cancelByOwner(kOwnerMod); }

LandRepository::DbCallback LandRepository::wrapCallback(std::string_view operation, DbCallback onDone) const {
    auto alive  = mAlive;
    auto logger = &mLogger;
    std::string opName{operation};

    return [alive = std::move(alive), logger, opName = std::move(opName), onDone = std::move(onDone)](
               ll::Expected<int64_t> const& res
           ) {
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        if (!res) {
            logger->error("Database operation '{}' failed: {}", opName, res.error().message());
        }
        if (onDone) {
            onDone(res);
        }
    };
}

} // namespace sks::lands
