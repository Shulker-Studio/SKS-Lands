#pragma once

#include "engine/LandService.h"

#include <parallel_hashmap/phmap.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace sks::lands {

struct TransparentStrHash {
    using is_transparent = void;

    [[nodiscard]] size_t operator()(std::string_view sv) const noexcept {
        return phmap::Hash<std::string_view>{}(sv);
    }
    [[nodiscard]] size_t operator()(std::string const& s) const noexcept {
        return phmap::Hash<std::string_view>{}(s);
    }
    [[nodiscard]] size_t operator()(char const* s) const noexcept { return phmap::Hash<std::string_view>{}(s); }
};

struct TransparentStrEqual {
    using is_transparent = void;

    [[nodiscard]] bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};

struct PermCacheEntry {
    uint64_t effectiveFlagsMask = 0; // Low 32-bit role flags only
    uint32_t landRevision       = 0;
    uint64_t teamEpoch          = 0;
    uint64_t rankEpoch          = 0;
};

// Outer key is player XUID (avoids heap allocation on lookup via string_view and O(1) disconnect purge).
using PermCacheMap = phmap::flat_hash_map<
    std::string,
    phmap::flat_hash_map<int64_t, PermCacheEntry>,
    TransparentStrHash,
    TransparentStrEqual>;

struct PermissionCacheDeps {
    // Live OP / sks.lands.admin bypass check. Result is NEVER cached!
    std::function<bool(std::string_view playerXuid)> isAdmin;
    // Returns already-prefixed active team ID ("t:<id>" or "p:<xuid>") or std::nullopt.
    std::function<std::optional<std::string>(std::string_view playerXuid)> getPlayerTeamId;
    // Returns active team role (>= Member) or std::nullopt.
    std::function<std::optional<LandTeamRole>(std::string_view teamId, std::string_view playerXuid)> getTeamMemberRole;
    // Full prefixed team IDs.
    std::function<bool(std::string_view teamIdA, std::string_view teamIdB)> isAlly;
};

// Strictly main-thread-only permission cache implementing §7.1 / §7.2.
// NEVER access from cross-thread ILandService::getLand* methods.
class PermissionCache {
public:
    PermissionCache()  = default;
    ~PermissionCache() = default;

    PermissionCache(PermissionCache const&)            = delete;
    PermissionCache(PermissionCache&&)                 = delete;
    PermissionCache& operator=(PermissionCache const&) = delete;
    PermissionCache& operator=(PermissionCache&&)      = delete;

    void setDeps(PermissionCacheDeps deps);
    void clearDeps();

    // Main-thread 5-step permission short-circuit & cached evaluation.
    // flagBit must be a non-zero low-32-bit role flag.
    [[nodiscard]] bool hasFlagAt(
        LandService const& landService,
        std::string_view   playerXuid,
        int32_t            dimId,
        int32_t            x,
        int32_t            y,
        int32_t            z,
        uint64_t           flagBit
    );

    // ===== 5 Invalidation Sources (§7.1) =====
    // 1. land.revision++ is checked on every cache lookup; call invalidateLand on deletion to reclaim memory.
    void invalidateLand(int64_t landId);
    // 2. & 3. Player-scoped TeamChangedEvent / RankChangedEvent & PlayerDisconnectEvent (O(1) erase).
    void invalidatePlayer(std::string_view playerXuid);
    // Thread-safe atomic epoch bumps (global TeamChangedEvent/RankChangedEvent & subscribeService hot-plug).
    void bumpTeamEpoch() noexcept;
    void bumpRankEpoch() noexcept;
    // 4. CoreReloadEvent / full reset (bumps both epochs and clears map).
    void invalidateAll();

    [[nodiscard]] uint64_t teamEpoch() const noexcept { return mTeamEpoch.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t rankEpoch() const noexcept { return mRankEpoch.load(std::memory_order_acquire); }
    [[nodiscard]] size_t   cachedPlayerCount() const noexcept { return mPermCache.size(); }

private:
    [[nodiscard]] uint64_t computeEffectiveFlags(
        LandService const& landService,
        int32_t            dimId,
        int32_t            x,
        int32_t            y,
        int32_t            z,
        std::string_view   playerXuid,
        uint32_t&          outRevision
    ) const;

    PermissionCacheDeps   mDeps;
    PermCacheMap          mPermCache;
    std::atomic<uint64_t> mTeamEpoch{0};
    std::atomic<uint64_t> mRankEpoch{0};
};

} // namespace sks::lands
