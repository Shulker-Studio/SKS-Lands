#pragma once

#include "config/LandsConfig.h"
#include "model/LandModels.h"

#include "ll/api/event/ListenerBase.h"
#include "ll/api/io/Logger.h"

#include <parallel_hashmap/phmap.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

class Player;

namespace sks::lands {

class LandService;

// On-demand BDS 26.60 protection engine covering all 18 independent switches in ProtectionsConfig.
// Disabled switches mount ZERO EventBus listeners and ZERO memory hooks.
// Strictly main-thread only (matches BDS world event & hook execution model).
class ProtectionEngine {
public:
    ProtectionEngine(
        std::shared_ptr<LandService> landService,
        LandsConfigManager&          config,
        ll::io::Logger&              logger
    );
    ~ProtectionEngine();

    ProtectionEngine(ProtectionEngine const&)            = delete;
    ProtectionEngine(ProtectionEngine&&)                 = delete;
    ProtectionEngine& operator=(ProtectionEngine const&) = delete;
    ProtectionEngine& operator=(ProtectionEngine&&)      = delete;

    // Diffs desired config against currently mounted listeners/hooks without double-hooking.
    void syncConfig(ProtectionsConfig const& cfg);

    // Unhooks all mounted hooks, removes all EventBus listeners, and clears per-player feedback state.
    void shutdown();

    void handlePlayerDisconnect(std::string_view playerXuid);

    [[nodiscard]] ProtectionsConfig activeConfig() const noexcept { return mActiveCfg; }

    // Internal dispatch helpers invoked by dynamic hook detours (main thread).
    [[nodiscard]] bool checkItemFrameAccess(Player* player, int32_t dimId, int32_t x, int32_t y, int32_t z);
    [[nodiscard]] bool checkEntityInteract(Player& player, int32_t dimId, int32_t x, int32_t y, int32_t z);
    [[nodiscard]] bool isFireSpreadAllowed(int32_t dimId, int32_t x, int32_t y, int32_t z) const noexcept;
    [[nodiscard]] bool isLiquidFlowAllowed(
        int32_t dimId,
        int32_t fromX,
        int32_t fromY,
        int32_t fromZ,
        int32_t toX,
        int32_t toY,
        int32_t toZ
    ) const noexcept;
    [[nodiscard]] bool isDispenserAllowed(
        int32_t dimId,
        int32_t srcX,
        int32_t srcY,
        int32_t srcZ,
        int32_t dstX,
        int32_t dstY,
        int32_t dstZ
    ) const noexcept;
    [[nodiscard]] bool isEnvFlagAllowed(
        int32_t  dimId,
        int32_t  x,
        int32_t  y,
        int32_t  z,
        uint64_t envFlagBit
    ) const noexcept;
    [[nodiscard]] bool isEnvFlagAllowedInBox(
        int32_t  dimId,
        int32_t  minX,
        int32_t  minY,
        int32_t  minZ,
        int32_t  maxX,
        int32_t  maxY,
        int32_t  maxZ,
        uint64_t envFlagBit
    ) const;
    [[nodiscard]] LandService* service() const noexcept { return mLandService.get(); }
    void                       notifyDenied(Player const& player);

private:
    using DenyCooldownMap = phmap::flat_hash_map<std::string, int64_t, StringHash, std::equal_to<>>;

    static constexpr int64_t kDenyCooldownMs = 1500;

    void setHookState(bool want, bool& mounted, char const* name, int (*hookFn)(bool), bool (*unhookFn)(bool));

    void syncEventListeners(ProtectionsConfig const& cfg);
    void syncHooks(ProtectionsConfig const& cfg);

    [[nodiscard]] bool isPlayerFlagAllowed(
        Player const& player,
        int32_t       dimId,
        int32_t       x,
        int32_t       y,
        int32_t       z,
        uint64_t      flagBit
    );

    std::shared_ptr<LandService> mLandService;
    LandsConfigManager&          mConfig;
    ll::io::Logger&              mLogger;
    ProtectionsConfig            mActiveCfg{};
    DenyCooldownMap              mLastDenyMs;

    // EventBus listeners (nullptr when disabled)
    ll::event::ListenerPtr mBlockBreakListener;
    ll::event::ListenerPtr mBlockPlaceListener;
    ll::event::ListenerPtr mInteractBlockListener;
    ll::event::ListenerPtr mActorHurtListener;
    ll::event::ListenerPtr mPlayerAttackListener;
    ll::event::ListenerPtr mPickupItemListener;
    ll::event::ListenerPtr mFireSpreadListener;

    // Dynamic hook mount flags (false when disabled; never auto-registered)
    bool mHookGameModeInteract        = false;
    bool mHookItemFrameAttack         = false;
    bool mHookItemFrameUse            = false;
    bool mHookExplosionEvent          = false;
    bool mHookExplosionExplode        = false;
    bool mHookFireCheckBurn           = false;
    bool mHookPistonCheckAttached     = false;
    bool mHookLiquidTrySpread         = false;
    bool mHookDispenserDispense       = false;
    bool mHookDropperDispense         = false;
    bool mHookMobTakeBlock            = false;
    bool mHookMobPlaceBlock           = false;
    bool mHookMobBreakDoor            = false;
    bool mHookMobEatBlock             = false;
    bool mHookMobRaidGarden           = false;
    bool mHookMobHarvestFarm          = false;
    bool mHookWitherDestroyBlocks     = false;
    bool mHookFarmTransformOnFall     = false;
    bool mHookFrostWalkerSetBlock     = false;
    bool mHookHopperPullAbove         = false;
    bool mHookHopperPullWorld         = false;
};

} // namespace sks::lands
