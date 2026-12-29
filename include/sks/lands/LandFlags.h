#pragma once

#include <cstdint>

namespace sks::lands::flag {

// Role flags (guest_flags / ally_flags / member_flags, low 32 bits)
inline constexpr uint64_t BlockBreak    = 1ULL << 0;
inline constexpr uint64_t BlockPlace    = 1ULL << 1;
inline constexpr uint64_t Container     = 1ULL << 2;
inline constexpr uint64_t Interact      = 1ULL << 3;
inline constexpr uint64_t ItemFrame     = 1ULL << 4;
inline constexpr uint64_t Pvp           = 1ULL << 5;
inline constexpr uint64_t AttackPassive = 1ULL << 6;
inline constexpr uint64_t AttackHostile = 1ULL << 7;
inline constexpr uint64_t PickupItem    = 1ULL << 8;
inline constexpr uint64_t UseBucket     = 1ULL << 9;
inline constexpr uint64_t UseRedstone   = 1ULL << 10;
inline constexpr uint64_t Farmland      = 1ULL << 11;
inline constexpr uint64_t kRoleMask     = 0x0000'0000'FFFF'FFFFULL;

// Environment flags (env_flags, high 32 bits; 1 = allow, 0 = deny)
inline constexpr uint64_t EnvExplosion      = 1ULL << 32;
inline constexpr uint64_t EnvFireSpread     = 1ULL << 33;
inline constexpr uint64_t EnvPiston         = 1ULL << 34;
inline constexpr uint64_t EnvLiquidFlow     = 1ULL << 35;
inline constexpr uint64_t EnvDispenser      = 1ULL << 36;
inline constexpr uint64_t EnvMobGriefing    = 1ULL << 37;
inline constexpr uint64_t EnvMinecartHopper = 1ULL << 38;
inline constexpr uint64_t EnvFrostWalker    = 1ULL << 39;
inline constexpr uint64_t kEnvMask          = 0xFFFF'FFFF'0000'0000ULL;

// Default bitmask presets
inline constexpr uint64_t kDefaultGuestFlags = AttackHostile | PickupItem;
inline constexpr uint64_t kDefaultAllyFlags  = Interact | UseRedstone | AttackHostile | PickupItem;
inline constexpr uint64_t kDefaultMemberFlags =
    BlockBreak | BlockPlace | Container | Interact | ItemFrame | AttackPassive | AttackHostile | PickupItem | UseBucket
    | UseRedstone | Farmland;
inline constexpr uint64_t kDefaultEnvFlags       = 0ULL;
inline constexpr uint64_t kDefaultSystemEnvFlags = 0ULL;

} // namespace sks::lands::flag
