#include "engine/PermissionCache.h"

#include "sks/core/OwnerId.hpp"
#include "sks/lands/LandFlags.h"

#include <utility>

namespace sks::lands {

namespace {

struct LandCheckSnapshot {
    int64_t   id              = 0;
    OwnerKind ownerKind       = OwnerKind::Invalid;
    uint32_t  revision        = 0;
    uint16_t  adminTrustCount = 0;
    uint64_t  guestFlags      = 0;
    uint64_t  allyFlags       = 0;
    uint64_t  memberFlags     = 0;
    bool      isPersonalOwner = false;
};

struct LandComputeSnapshot {
    int64_t     id          = 0;
    OwnerKind   ownerKind   = OwnerKind::Invalid;
    uint32_t    revision    = 0;
    uint64_t    guestFlags  = 0;
    uint64_t    allyFlags   = 0;
    uint64_t    memberFlags = 0;
    bool        hasTrust    = false;
    std::string ownerId;
    std::optional<TrustRole> directPlayerTrust;
};

void applyTrustRoleMask(uint64_t& mask, TrustRole role, uint64_t memberFlags) noexcept {
    if (role == TrustRole::Admin) {
        mask |= flag::kRoleMask;
    } else {
        mask |= (memberFlags & flag::kRoleMask);
    }
}

} // namespace

void PermissionCache::setDeps(PermissionCacheDeps deps) {
    mDeps = std::move(deps);
    invalidateAll();
}

void PermissionCache::clearDeps() {
    mDeps = {};
    invalidateAll();
}

bool PermissionCache::hasFlagAt(
    LandService const& landService,
    std::string_view   playerXuid,
    int32_t            dimId,
    int32_t            x,
    int32_t            y,
    int32_t            z,
    uint64_t           flagBit
) {
    if (flagBit == 0 || (flagBit & ~flag::kRoleMask) != 0) {
        return false;
    }

    // Step 1: Query spatial index without copying strings or calling external services under lock.
    LandCheckSnapshot snap{};
    bool const        found = landService.inspectLandAt(
        dimId,
        x,
        y,
        z,
        [&snap, playerXuid](LandRecord const& land, AreaEntry const&) {
            snap.id              = land.id;
            snap.ownerKind       = land.ownerKind;
            snap.revision        = land.revision;
            snap.adminTrustCount = land.adminTrustCount;
            snap.guestFlags      = land.guestFlags;
            snap.allyFlags       = land.allyFlags;
            snap.memberFlags     = land.memberFlags;
            snap.isPersonalOwner = sks::core::OwnerId::matchesPlayer(land.ownerId, playerXuid);
        }
    );
    if (!found) {
        return true;
    }

    // Step 2: Live OP / sks.lands.admin bypass or personal owner -> allow (NEVER cached!).
    if (snap.isPersonalOwner) {
        return true;
    }
    if (!playerXuid.empty() && mDeps.isAdmin && mDeps.isAdmin(playerXuid)) {
        return true;
    }

    // Step 3: Guest flag open -> short-circuit allow.
    if ((snap.guestFlags & flagBit) != 0) {
        return true;
    }

    // Step 4: Short-circuit deny (includes ownerKind != OwnerKind::Team so team Owner/Officer
    // are never locked out when memberFlags omits this flag!).
    if ((snap.memberFlags & flagBit) == 0 && (snap.allyFlags & flagBit) == 0 && snap.adminTrustCount == 0
        && snap.ownerKind != OwnerKind::Team) {
        return false;
    }

    if (playerXuid.empty()) {
        return false;
    }

    // Step 5: Two-level transparent-hash cache lookup (zero heap allocation via string_view).
    uint64_t const curTeamEpoch = mTeamEpoch.load(std::memory_order_acquire);
    uint64_t const curRankEpoch = mRankEpoch.load(std::memory_order_acquire);

    if (auto const playerIt = mPermCache.find(playerXuid); playerIt != mPermCache.end()) {
        if (auto const landIt = playerIt->second.find(snap.id); landIt != playerIt->second.end()) {
            PermCacheEntry const& entry = landIt->second;
            if (entry.landRevision == snap.revision && entry.teamEpoch == curTeamEpoch
                && entry.rankEpoch == curRankEpoch) {
                return (entry.effectiveFlagsMask & flagBit) != 0;
            }
        }
    }

    // Cache miss: compute effective role flag mask outside LandService lock.
    uint32_t       computedRevision = snap.revision;
    uint64_t const mask             = computeEffectiveFlags(landService, dimId, x, y, z, playerXuid, computedRevision);

    // Only store if no global epoch invalidation occurred during computation.
    if (curTeamEpoch == mTeamEpoch.load(std::memory_order_acquire)
        && curRankEpoch == mRankEpoch.load(std::memory_order_acquire)) {
        PermCacheEntry const entry{
            .effectiveFlagsMask = mask & flag::kRoleMask,
            .landRevision       = computedRevision,
            .teamEpoch          = curTeamEpoch,
            .rankEpoch          = curRankEpoch,
        };
        if (auto playerIt = mPermCache.find(playerXuid); playerIt != mPermCache.end()) {
            playerIt->second.insert_or_assign(snap.id, entry);
        } else {
            auto [newIt, inserted] =
                mPermCache.emplace(std::string{playerXuid}, phmap::flat_hash_map<int64_t, PermCacheEntry>{});
            static_cast<void>(inserted);
            newIt->second.insert_or_assign(snap.id, entry);
        }
    }

    return (mask & flagBit) != 0;
}

uint64_t PermissionCache::computeEffectiveFlags(
    LandService const& landService,
    int32_t            dimId,
    int32_t            x,
    int32_t            y,
    int32_t            z,
    std::string_view   playerXuid,
    uint32_t&          outRevision
) const {
    std::string const   personalOwnerKey = sks::core::OwnerId::player(playerXuid);
    LandComputeSnapshot snap{};

    bool const found = landService.inspectLandAt(
        dimId,
        x,
        y,
        z,
        [&snap, &personalOwnerKey](LandRecord const& land, AreaEntry const&) {
            snap.id          = land.id;
            snap.ownerKind   = land.ownerKind;
            snap.revision    = land.revision;
            snap.guestFlags  = land.guestFlags;
            snap.allyFlags   = land.allyFlags;
            snap.memberFlags = land.memberFlags;
            snap.hasTrust    = land.trusted != nullptr && !land.trusted->empty();
            snap.ownerId     = land.ownerId;
            if (land.trusted != nullptr) {
                if (auto const it = land.trusted->find(personalOwnerKey); it != land.trusted->end()) {
                    snap.directPlayerTrust = it->second;
                }
            }
        }
    );
    if (!found) {
        return flag::kRoleMask;
    }

    outRevision   = snap.revision;
    uint64_t mask = snap.guestFlags & flag::kRoleMask;

    // Direct personal trust ("p:<xuid>")
    if (snap.directPlayerTrust.has_value()) {
        applyTrustRoleMask(mask, *snap.directPlayerTrust, snap.memberFlags);
    }

    // Team ownership, ally, and team trust checks (all external calls outside LandService lock).
    std::optional<std::string> playerTeamId;
    if (mDeps.getPlayerTeamId) {
        playerTeamId = mDeps.getPlayerTeamId(playerXuid);
    }

    // Owning team role check (TeamRole::Invited MUST NOT grant permission).
    if (snap.ownerKind == OwnerKind::Team && mDeps.getTeamMemberRole) {
        auto const role = mDeps.getTeamMemberRole(snap.ownerId, playerXuid);
        if (role.has_value() && *role >= LandTeamRole::Member) {
            if (*role == LandTeamRole::Owner || *role == LandTeamRole::Officer) {
                mask |= flag::kRoleMask;
            } else {
                mask |= (snap.memberFlags & flag::kRoleMask);
            }
        }
    }

    bool const hasValidActiveTeam = playerTeamId.has_value() && !playerTeamId->empty()
                                 && (!playerTeamId->starts_with("t:")
                                     || (mDeps.getTeamMemberRole && [&] {
                                            auto const r = mDeps.getTeamMemberRole(*playerTeamId, playerXuid);
                                            return r.has_value() && *r >= LandTeamRole::Member;
                                        }()));

    // Team trust check ("t:<id>").
    if (snap.hasTrust && hasValidActiveTeam && playerTeamId->starts_with("t:")) {
        if (auto const teamTrust = landService.getTrustRole(snap.id, *playerTeamId); teamTrust.has_value()) {
            applyTrustRoleMask(mask, *teamTrust, snap.memberFlags);
        }
    }

    // Ally check (applies when land owner is Player or Team and player's active team is allied).
    if ((snap.allyFlags & flag::kRoleMask) != 0 && mask != flag::kRoleMask && hasValidActiveTeam
        && (snap.ownerKind == OwnerKind::Player || snap.ownerKind == OwnerKind::Team) && mDeps.isAlly
        && *playerTeamId != snap.ownerId) {
        if (mDeps.isAlly(snap.ownerId, *playerTeamId)) {
            mask |= (snap.allyFlags & flag::kRoleMask);
        }
    }

    return mask & flag::kRoleMask;
}

void PermissionCache::invalidateLand(int64_t landId) {
    for (auto it = mPermCache.begin(); it != mPermCache.end();) {
        it->second.erase(landId);
        if (it->second.empty()) {
            it = mPermCache.erase(it);
            continue;
        }
        ++it;
    }
}

void PermissionCache::invalidatePlayer(std::string_view playerXuid) {
    if (playerXuid.empty()) {
        return;
    }
    mPermCache.erase(playerXuid);
}

void PermissionCache::bumpTeamEpoch() noexcept { mTeamEpoch.fetch_add(1, std::memory_order_release); }

void PermissionCache::bumpRankEpoch() noexcept { mRankEpoch.fetch_add(1, std::memory_order_release); }

void PermissionCache::invalidateAll() {
    mTeamEpoch.fetch_add(1, std::memory_order_release);
    mRankEpoch.fetch_add(1, std::memory_order_release);
    mPermCache.clear();
}

} // namespace sks::lands
