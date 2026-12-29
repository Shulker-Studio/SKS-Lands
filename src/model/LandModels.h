#pragma once

#include "sks/core/OwnerId.hpp"
#include "sks/lands/LandFlags.h"

#include <parallel_hashmap/phmap.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace sks::lands {

struct StringHash {
    using is_transparent = void;

    [[nodiscard]] size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
    [[nodiscard]] size_t operator()(std::string const& s) const noexcept { return (*this)(std::string_view{s}); }
    [[nodiscard]] size_t operator()(char const* s) const noexcept { return (*this)(std::string_view{s}); }
};

using sks::core::OwnerKind;

enum class TrustRole : uint8_t {
    Member = 0,
    Admin,
};

using FlatTrustMap = phmap::flat_hash_map<std::string, TrustRole, StringHash, std::equal_to<>>;

enum class LandOpError : uint8_t {
    Ok = 0,
    NotFound,
    AreaNotFound,
    PermissionDenied,
    InvalidName,
    DuplicateName,
    InvalidBounds,
    AreaTooLarge,
    Overlap,
    LimitLands,
    LimitAreas,
    LimitBlocks,
    InvalidPriority,
    InvalidOwner,
    InvalidTarget,
    TransferNotFound,
    TransferExpired,
    TransferSelf,
    AlreadyExists,
    SameLandOverlap,
    CrossDimension,
    TargetNameConflict,
    TargetQuotaExceeded,
    PendingTransferExists,
    TargetOffline,
    DbError,
    InternalError,
};

// 56 bytes (51B fields + 5B explicit padding, alignof == 8)
struct AreaEntry {
    int64_t areaId   = 0;
    int64_t landId   = 0;
    int32_t minX     = 0;
    int32_t minY     = 0;
    int32_t minZ     = 0; // Normalized to min <= max before storage
    int32_t maxX     = 0;
    int32_t maxY     = 0;
    int32_t maxZ     = 0;
    int32_t priority = 0; // Denormalized from owning LandRecord
    int32_t dimId    = 0;
    uint8_t is3d     = 0; // 0 = 2D full height, 1 = 3D box
    uint8_t isGlobal = 0; // Persisted at write/update time; unaffected by threshold reload
    uint8_t alive    = 0;
    uint8_t pad[5]{};
};
static_assert(sizeof(AreaEntry) == 56);
static_assert(alignof(AreaEntry) == 8);

struct AreaBounds {
    int32_t dimId = 0;
    int32_t minX  = 0;
    int32_t minY  = 0;
    int32_t minZ  = 0;
    int32_t maxX  = 0;
    int32_t maxY  = 0;
    int32_t maxZ  = 0;
    uint8_t is3d  = 0;
};

struct LandRecord {
    int64_t                       id              = 0;
    std::string                   ownerId;
    OwnerKind                     ownerKind       = OwnerKind::Invalid;
    std::string                   name;
    int32_t                       priority        = 0;
    uint64_t                      guestFlags      = flag::kDefaultGuestFlags;
    uint64_t                      allyFlags       = flag::kDefaultAllyFlags;
    uint64_t                      memberFlags     = flag::kDefaultMemberFlags;
    uint64_t                      envFlags        = flag::kDefaultEnvFlags;
    std::unique_ptr<FlatTrustMap> trusted;
    uint16_t                      adminTrustCount = 0;
    uint32_t                      revision        = 0;
    int64_t                       createdAt       = 0;
    int64_t                       updatedAt       = 0;
};

struct PendingTransfer {
    int64_t     landId          = 0;
    uint32_t    landRevision    = 0;
    std::string fromOwnerId;
    OwnerKind   fromOwnerKind   = OwnerKind::Invalid;
    std::string toOwnerId;
    OwnerKind   toOwnerKind     = OwnerKind::Invalid;
    std::string initiatorXuid;
    int64_t     expiresAtMillis = 0;
};

} // namespace sks::lands
