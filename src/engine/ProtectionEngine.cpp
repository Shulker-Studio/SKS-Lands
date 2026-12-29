#include "engine/ProtectionEngine.h"

#include "engine/LandService.h"
#include "sks/lands/LandFlags.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/entity/ActorHurtEvent.h"
#include "ll/api/event/player/PlayerAttackEvent.h"
#include "ll/api/event/player/PlayerDestroyBlockEvent.h"
#include "ll/api/event/player/PlayerInteractBlockEvent.h"
#include "ll/api/event/player/PlayerPickUpItemEvent.h"
#include "ll/api/event/player/PlayerPlaceBlockEvent.h"
#include "ll/api/event/world/FireSpreadEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/Bedrock.h"

#include "mc/deps/shared_types/legacy/actor/ActorDamageCause.h"
#include "mc/network/packet/SetTitlePacket.h"
#include "mc/network/packet/SetTitlePacketPayload.h"
#include "mc/util/IntRange.h"
#include "mc/world/Container.h"
#include "mc/world/Facing.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorCategory.h"
#include "mc/world/actor/ActorDamageSource.h"
#include "mc/world/actor/Hopper.h"
#include "mc/world/actor/Mob.h"
#include "mc/world/actor/ai/goal/BreakDoorGoal.h"
#include "mc/world/actor/ai/goal/EatBlockGoal.h"
#include "mc/world/actor/ai/goal/HarvestFarmBlockGoal.h"
#include "mc/world/actor/ai/goal/PlaceBlockGoal.h"
#include "mc/world/actor/ai/goal/RaidGardenGoal.h"
#include "mc/world/actor/ai/goal/TakeBlockGoal.h"
#include "mc/world/actor/boss/WitherBoss.h"
#include "mc/world/actor/item/ItemActor.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/events/BlockEventCoordinator.h"
#include "mc/world/events/EventRef.h"
#include "mc/world/events/ExplosionStartedEvent.h"
#include "mc/world/events/MutableBlockGameplayEvent.h"
#include "mc/world/gamemode/GameMode.h"
#include "mc/world/item/HandSlot.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Explosion.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockChangeContext.h"
#include "mc/world/level/block/BlockType.h"
#include "mc/world/level/block/DispenserBlock.h"
#include "mc/world/level/block/DropperBlock.h"
#include "mc/world/level/block/FarmBlock.h"
#include "mc/world/level/block/FireBlock.h"
#include "mc/world/level/block/ItemFrameBlock.h"
#include "mc/world/level/block/LiquidBlock.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/actor/PistonBlockActor.h"
#include "mc/world/level/block/actor/PistonState.h"
#include "mc/world/level/block/block_events/BlockPlayerInteractEvent.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/phys/AABB.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace sks::lands {

namespace {

// Active engine pointer (strictly main-thread only; cleared in shutdown()).
ProtectionEngine* gActiveEngine = nullptr;

constexpr std::string_view kFrostedIceId = "minecraft:frosted_ice";
constexpr std::string_view kHopperId     = "minecraft:hopper";
constexpr std::string_view kItemFrameId  = "minecraft:frame";
constexpr std::string_view kGlowFrameId  = "minecraft:glow_frame";

[[nodiscard]] int32_t floorToBlock(float v) noexcept { return static_cast<int32_t>(std::floor(v)); }

[[nodiscard]] bool isItemFrameBlockName(std::string_view name) noexcept {
    return name == kItemFrameId || name == kGlowFrameId;
}

[[nodiscard]] bool isBucketItemName(std::string_view name) noexcept {
    return name == "minecraft:bucket" || name == "minecraft:water_bucket" || name == "minecraft:lava_bucket"
        || name == "minecraft:powder_snow_bucket" || name == "minecraft:milk_bucket"
        || name == "minecraft:cod_bucket" || name == "minecraft:salmon_bucket"
        || name == "minecraft:tropical_fish_bucket" || name == "minecraft:pufferfish_bucket"
        || name == "minecraft:axolotl_bucket" || name == "minecraft:tadpole_bucket";
}

[[nodiscard]] bool isContainerBlock(Block const& block, std::string_view name) noexcept {
    if (block.getBlockType().isContainerBlock()) {
        return true;
    }
    return name.find("chest") != std::string_view::npos || name.find("shulker_box") != std::string_view::npos
        || name.find("furnace") != std::string_view::npos || name.find("barrel") != std::string_view::npos
        || name.find("hopper") != std::string_view::npos || name.find("dispenser") != std::string_view::npos
        || name.find("dropper") != std::string_view::npos || name.find("crafter") != std::string_view::npos
        || name == "minecraft:smoker" || name == "minecraft:brewing_stand" || name == "minecraft:beacon"
        || name == "minecraft:ender_chest" || name == "minecraft:shelf";
}

[[nodiscard]] bool isRedstoneOrDoorBlock(Block const& block, std::string_view name) noexcept {
    if (block.getBlockType().isLeverBlock()) {
        return true;
    }
    return name.find("_door") != std::string_view::npos || name.find("trapdoor") != std::string_view::npos
        || name.find("fence_gate") != std::string_view::npos || name.find("_button") != std::string_view::npos
        || name.find("pressure_plate") != std::string_view::npos || name.find("repeater") != std::string_view::npos
        || name.find("comparator") != std::string_view::npos || name == "minecraft:lever"
        || name == "minecraft:noteblock" || name == "minecraft:bell"
        || name == "minecraft:daylight_detector" || name == "minecraft:daylight_detector_inverted"
        || name == "minecraft:target" || name == "minecraft:tripwire_hook"
        || name == "minecraft:redstone_wire" || name == "minecraft:copper_bulb";
}

[[nodiscard]] bool isMobGriefingAllowedNear(
    ProtectionEngine const& engine,
    Mob const&              mob,
    int32_t                 xzRange = 1,
    int32_t                 yRange  = 1
) {
    auto const    pos   = mob.getPosition();
    int32_t const dimId = static_cast<int32_t>(mob.getDimensionId());
    int32_t const bx    = floorToBlock(pos.x);
    int32_t const by    = floorToBlock(pos.y);
    int32_t const bz    = floorToBlock(pos.z);
    int32_t const rXZ   = std::clamp(xzRange, 0, 8);
    int32_t const rY    = std::clamp(yRange, 0, 8);
    if (rXZ == 0 && rY == 0) {
        return engine.isEnvFlagAllowed(dimId, bx, by, bz, flag::EnvMobGriefing);
    }
    return engine.isEnvFlagAllowedInBox(dimId, bx - rXZ, by - rY, bz - rXZ, bx + rXZ, by + rY, bz + rXZ,
                                        flag::EnvMobGriefing);
}

[[nodiscard]] Player* resolvePlayerFromActorChain(Actor* actor) noexcept {
    Actor* curr = actor;
    for (int depth = 0; depth < 3 && curr != nullptr; ++depth) {
        if (curr->isPlayer()) {
            return static_cast<Player*>(curr);
        }
        curr = curr->getOwner();
    }
    return nullptr;
}

[[nodiscard]] Player* resolveAttackerPlayer(Level& level, ActorDamageSource const& src) {
    if (src.isChildEntitySource()) {
        // ActorDamageByChildActorSource::getEntityUniqueID() is the parent/shooter;
        // getDamagingEntityUniqueID() is the child/projectile (arrow, trident, potion, firework, wind charge).
        if (auto* shooter = level.fetchEntity(src.getEntityUniqueID(), false); shooter != nullptr) {
            if (auto* player = resolvePlayerFromActorChain(shooter); player != nullptr) {
                return player;
            }
        }
        if (auto* child = level.fetchEntity(src.getDamagingEntityUniqueID(), false); child != nullptr) {
            if (auto* player = resolvePlayerFromActorChain(child); player != nullptr) {
                return player;
            }
        }
        return nullptr;
    }

    if (src.isEntitySource()) {
        if (auto* attacker = level.fetchEntity(src.getEntityUniqueID(), false); attacker != nullptr) {
            return resolvePlayerFromActorChain(attacker);
        }
    }
    return nullptr;
}

[[nodiscard]] bool isHostileMob(Actor const& victim) noexcept {
    // Tamed entities (e.g. wolves) are protected under AttackPassive even if otherwise categorized.
    if (victim.getOwner() != nullptr) {
        return false;
    }
    return victim.hasCategory(ActorCategory::Monster);
}

[[nodiscard]] bool isDispenserOrDropperTargetBlocked(
    ProtectionEngine const& engine,
    BlockSource&            region,
    BlockPos const&         pos
) {
    auto const& block  = region.getBlock(pos);
    auto const  facing = block.getState<int>(VanillaStates::FacingDirection());
    if (!facing.has_value() || *facing < 0 || *facing >= 6) {
        return false;
    }
    auto const&    dirs   = Facing::DIRECTION();
    BlockPos const target = pos + dirs[static_cast<size_t>(*facing)];
    int32_t const  dimId  = static_cast<int32_t>(region.getDimensionId());
    return !engine.isDispenserAllowed(dimId, pos.x, pos.y, pos.z, target.x, target.y, target.z);
}

// ===== Dynamic Hook Definitions (NO auto-registration; mounted strictly on demand) =====

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#endif

LL_TYPE_INSTANCE_HOOK(
    GameModeInteractHook,
    ll::memory::HookPriority::Normal,
    GameMode,
    &GameMode::$interact,
    bool,
    Actor&      entity,
    Vec3 const& location,
    HandSlot    handSlot
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().interact) {
        auto const    pos   = entity.getPosition();
        int32_t const dimId = static_cast<int32_t>(entity.getDimensionId());
        if (!gActiveEngine->checkEntityInteract(
                this->mPlayer,
                dimId,
                floorToBlock(pos.x),
                floorToBlock(pos.y),
                floorToBlock(pos.z)
            )) {
            return false;
        }
    }
    return origin(entity, location, handSlot);
}

LL_TYPE_INSTANCE_HOOK(
    ItemFrameAttackHook,
    ll::memory::HookPriority::Normal,
    ItemFrameBlock,
    &ItemFrameBlock::$attack,
    bool,
    Player*         player,
    BlockPos const& pos
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().itemFrame && player != nullptr) {
        int32_t const dimId = static_cast<int32_t>(player->getDimensionId());
        if (!gActiveEngine->checkItemFrameAccess(player, dimId, pos.x, pos.y, pos.z)) {
            return false;
        }
    }
    return origin(player, pos);
}

LL_TYPE_INSTANCE_HOOK(
    ItemFrameUseHook,
    ll::memory::HookPriority::Normal,
    ItemFrameBlock,
    &ItemFrameBlock::use,
    void,
    BlockEvents::BlockPlayerInteractEvent& eventData
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().itemFrame) {
        Player&         player = eventData.mPlayer;
        BlockPos const& pos    = eventData.mPos.get();
        int32_t const   dimId  = static_cast<int32_t>(eventData.getBlockSource().getDimensionId());
        if (!gActiveEngine->checkItemFrameAccess(&player, dimId, pos.x, pos.y, pos.z)) {
            eventData.mSuccessful.get() = false;
            return;
        }
    }
    origin(eventData);
}

LL_TYPE_INSTANCE_HOOK(
    ExplosionStartedEventHook,
    ll::memory::HookPriority::Normal,
    BlockEventCoordinator,
    static_cast<CoordinatorResult (BlockEventCoordinator::*)(
        EventRef<MutableBlockGameplayEvent<CoordinatorResult>>
    )>(&BlockEventCoordinator::sendEvent),
    CoordinatorResult,
    EventRef<MutableBlockGameplayEvent<CoordinatorResult>> event
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().explosion) {
        auto* svc = gActiveEngine->service();
        if (svc != nullptr) {
            event.get().visit([svc](auto&& arg) {
                using T = std::decay_t<decltype(arg.value())>;
                if constexpr (std::is_same_v<T, ExplosionStartedEvent>) {
                    auto&         exp    = arg.value();
                    int32_t const dimId  = static_cast<int32_t>(exp.mDimension.getDimensionId());
                    auto&         blocks = exp.mBlocks.get();
                    for (auto it = blocks.begin(); it != blocks.end();) {
                        if (!svc->hasEnvFlagAt(dimId, it->x, it->y, it->z, flag::EnvExplosion)) {
                            it = blocks.erase(it);
                            continue;
                        }
                        ++it;
                    }
                }
            });
        }
    }
    return origin(event);
}

LL_TYPE_INSTANCE_HOOK(
    ExplosionExplodeHook,
    ll::memory::HookPriority::Normal,
    Explosion,
    &Explosion::explode,
    bool,
    IRandom& random
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().explosion && this->mFire) {
        auto const&   pos   = this->mPos.get();
        float const   rad   = std::max(0.0f, this->mRadius);
        int32_t const r     = std::min<int32_t>(64, static_cast<int32_t>(std::ceil(rad)) + 1);
        int32_t const cx    = floorToBlock(pos.x);
        int32_t const cy    = floorToBlock(pos.y);
        int32_t const cz    = floorToBlock(pos.z);
        int32_t const dimId = static_cast<int32_t>(this->mRegion.getDimensionId());
        if (!gActiveEngine->isEnvFlagAllowedInBox(dimId, cx - r, cy - r, cz - r, cx + r, cy + r, cz + r,
                                                  flag::EnvExplosion)) {
            bool const savedFire = this->mFire;
            this->mFire          = false;
            bool const res       = origin(random);
            this->mFire          = savedFire;
            return res;
        }
    }
    return origin(random);
}

LL_TYPE_INSTANCE_HOOK(
    FireCheckBurnHook,
    ll::memory::HookPriority::Normal,
    FireBlock,
    &FireBlock::checkBurn,
    void,
    BlockSource&    region,
    BlockPos const& pos,
    int             chance,
    IRandom&        random,
    int             age,
    BlockPos const& firePos
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().fireSpread) {
        int32_t const dimId = static_cast<int32_t>(region.getDimensionId());
        // NEVER take dual-coord fast path for fire spread: even inside the same land, block if !EnvFireSpread.
        if (!gActiveEngine->isFireSpreadAllowed(dimId, pos.x, pos.y, pos.z)) {
            return;
        }
    }
    origin(region, pos, chance, random, age, firePos);
}

LL_TYPE_INSTANCE_HOOK(
    PistonCheckAttachedHook,
    ll::memory::HookPriority::Normal,
    PistonBlockActor,
    &PistonBlockActor::_checkAttachedBlocks,
    bool,
    BlockSource& region
) {
    bool const ok = origin(region);
    if (!ok || gActiveEngine == nullptr || !gActiveEngine->activeConfig().piston) {
        return ok;
    }
    auto* svc = gActiveEngine->service();
    if (svc == nullptr) {
        return ok;
    }

    int32_t const   dimId     = static_cast<int32_t>(region.getDimensionId());
    BlockPos const& pistonPos = this->getPosition();
    BlockPos const& facingDir = this->getFacingDir(region);
    auto const      state     = this->mState;
    bool const      retract   = (state == PistonState::Expanded || state == PistonState::Retracting);
    BlockPos const  moveDelta = retract ? BlockPos{-facingDir.x, -facingDir.y, -facingDir.z} : facingDir;
    BlockPos const  headPos   = pistonPos + facingDir;

    auto const& attached = this->mAttachedBlocks.get();
    auto const& broken   = this->mBreakBlocks.get();

    // Dual-coord fast path: ONLY valid when there are zero global areas in this dimension
    // AND the piston base, head, every attached block (orig & moved), and every break block
    // all resolve to the exact same landId (or all wilderness).
    if (svc->globalAreaCount(dimId) == 0) {
        auto const baseLand = svc->getLandIdAt(dimId, pistonPos.x, pistonPos.y, pistonPos.z);
        bool       allSame  = (svc->getLandIdAt(dimId, headPos.x, headPos.y, headPos.z) == baseLand);
        if (allSame) {
            for (auto const& b : attached) {
                if (svc->getLandIdAt(dimId, b.x, b.y, b.z) != baseLand) {
                    allSame = false;
                    break;
                }
                BlockPos const moved = b + moveDelta;
                if (svc->getLandIdAt(dimId, moved.x, moved.y, moved.z) != baseLand) {
                    allSame = false;
                    break;
                }
            }
        }
        if (allSame) {
            for (auto const& br : broken) {
                if (svc->getLandIdAt(dimId, br.x, br.y, br.z) != baseLand) {
                    allSame = false;
                    break;
                }
            }
        }
        if (allSame) {
            return true;
        }
    }

    auto const pistonLand = svc->getLandIdAt(dimId, pistonPos.x, pistonPos.y, pistonPos.z);
    auto const isBlocked  = [svc, dimId, &pistonLand](BlockPos const& p) -> bool {
        auto const land = svc->getLandIdAt(dimId, p.x, p.y, p.z);
        if (!land.has_value() || land == pistonLand) {
            return false;
        }
        return !svc->hasEnvFlagAt(dimId, p.x, p.y, p.z, flag::EnvPiston);
    };

    if (isBlocked(headPos)) {
        return false;
    }
    for (auto const& b : attached) {
        if (isBlocked(b) || isBlocked(b + moveDelta)) {
            return false;
        }
    }
    for (auto const& br : broken) {
        if (isBlocked(br)) {
            return false;
        }
    }
    return true;
}

LL_TYPE_INSTANCE_HOOK(
    LiquidTrySpreadHook,
    ll::memory::HookPriority::Normal,
    LiquidBlock,
    &LiquidBlock::_trySpreadTo,
    void,
    BlockSource&    region,
    BlockPos const& pos,
    int             neighbor,
    BlockPos const& flowFromPos,
    uchar           flowFromDirection
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().liquidFlow) {
        int32_t const dimId = static_cast<int32_t>(region.getDimensionId());
        if (!gActiveEngine->isLiquidFlowAllowed(
                dimId,
                flowFromPos.x,
                flowFromPos.y,
                flowFromPos.z,
                pos.x,
                pos.y,
                pos.z
            )) {
            return;
        }
    }
    origin(region, pos, neighbor, flowFromPos, flowFromDirection);
}

LL_TYPE_INSTANCE_HOOK(
    DispenserDispenseHook,
    ll::memory::HookPriority::Normal,
    DispenserBlock,
    &DispenserBlock::$dispenseFrom,
    void,
    BlockSource&    region,
    BlockPos const& pos
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().dispenser) {
        if (isDispenserOrDropperTargetBlocked(*gActiveEngine, region, pos)) {
            return;
        }
    }
    origin(region, pos);
}

LL_TYPE_INSTANCE_HOOK(
    DropperDispenseHook,
    ll::memory::HookPriority::Normal,
    DropperBlock,
    &DropperBlock::$dispenseFrom,
    void,
    BlockSource&    region,
    BlockPos const& pos
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().dispenser) {
        if (isDispenserOrDropperTargetBlocked(*gActiveEngine, region, pos)) {
            return;
        }
    }
    origin(region, pos);
}

LL_TYPE_INSTANCE_HOOK(
    TakeBlockGoalCanUseHook,
    ll::memory::HookPriority::Normal,
    TakeBlockGoal,
    &TakeBlockGoal::$canUse,
    bool
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().mobGriefing) {
        int32_t const xz = std::max(1, this->mXZRange.get().rangeMax);
        int32_t const y  = std::max(1, this->mYRange.get().rangeMax);
        if (!isMobGriefingAllowedNear(*gActiveEngine, this->mMob, xz, y)) {
            return false;
        }
    }
    return origin();
}

LL_TYPE_INSTANCE_HOOK(
    PlaceBlockGoalCanUseHook,
    ll::memory::HookPriority::Normal,
    PlaceBlockGoal,
    &PlaceBlockGoal::$canUse,
    bool
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().mobGriefing) {
        int32_t const xz = std::max(1, this->mXZRange.get().rangeMax);
        int32_t const y  = std::max(1, this->mYRange.get().rangeMax);
        if (!isMobGriefingAllowedNear(*gActiveEngine, this->mMob, xz, y)) {
            return false;
        }
    }
    return origin();
}

LL_TYPE_INSTANCE_HOOK(
    BreakDoorGoalCanUseHook,
    ll::memory::HookPriority::Normal,
    BreakDoorGoal,
    &BreakDoorGoal::$canUse,
    bool
) {
    bool const ok = origin();
    if (!ok || gActiveEngine == nullptr || !gActiveEngine->activeConfig().mobGriefing) {
        return ok;
    }
    int32_t const   dimId   = static_cast<int32_t>(this->mMob.getDimensionId());
    BlockPos const& doorPos = this->mDoorPos.get();
    return gActiveEngine->isEnvFlagAllowed(dimId, doorPos.x, doorPos.y, doorPos.z, flag::EnvMobGriefing);
}

LL_TYPE_INSTANCE_HOOK(
    EatBlockGoalCanUseHook,
    ll::memory::HookPriority::Normal,
    EatBlockGoal,
    &EatBlockGoal::$canUse,
    bool
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().mobGriefing) {
        if (!isMobGriefingAllowedNear(*gActiveEngine, this->mMob, 0, 1)) {
            return false;
        }
    }
    return origin();
}

LL_TYPE_INSTANCE_HOOK(
    RaidGardenGoalCanUseHook,
    ll::memory::HookPriority::Normal,
    RaidGardenGoal,
    &RaidGardenGoal::$canUse,
    bool
) {
    bool const ok = origin();
    if (!ok || gActiveEngine == nullptr || !gActiveEngine->activeConfig().mobGriefing) {
        return ok;
    }
    int32_t const dimId  = static_cast<int32_t>(this->mMob.getDimensionId());
    auto const&   target = this->mBlockPos.get();
    return gActiveEngine->isEnvFlagAllowed(
               dimId,
               floorToBlock(target.x),
               floorToBlock(target.y),
               floorToBlock(target.z),
               flag::EnvMobGriefing
           )
        && isMobGriefingAllowedNear(*gActiveEngine, this->mMob, 1, 1);
}

LL_TYPE_INSTANCE_HOOK(
    HarvestFarmBlockGoalTickHook,
    ll::memory::HookPriority::Normal,
    HarvestFarmBlockGoal,
    &HarvestFarmBlockGoal::$tick,
    void
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().mobGriefing) {
        int32_t const dimId  = static_cast<int32_t>(this->mMob.getDimensionId());
        auto const&   target = this->mBlockPos.get();
        if (!gActiveEngine->isEnvFlagAllowed(
                dimId,
                floorToBlock(target.x),
                floorToBlock(target.y),
                floorToBlock(target.z),
                flag::EnvMobGriefing
            )) {
            return;
        }
    }
    origin();
}

LL_TYPE_INSTANCE_HOOK(
    WitherDestroyBlocksHook,
    ll::memory::HookPriority::Normal,
    WitherBoss,
    &WitherBoss::_destroyBlocks,
    void,
    Level&                       level,
    AABB const&                  bb,
    BlockSource&                 region,
    int                          range,
    WitherBoss::WitherAttackType attackType
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().mobGriefing) {
        int32_t const dimId = static_cast<int32_t>(region.getDimensionId());
        if (!gActiveEngine->isEnvFlagAllowedInBox(
                dimId,
                floorToBlock(bb.min.x),
                floorToBlock(bb.min.y),
                floorToBlock(bb.min.z),
                floorToBlock(bb.max.x),
                floorToBlock(bb.max.y),
                floorToBlock(bb.max.z),
                flag::EnvMobGriefing
            )) {
            return;
        }
    }
    origin(level, bb, region, range, attackType);
}

LL_TYPE_INSTANCE_HOOK(
    FarmTransformOnFallHook,
    ll::memory::HookPriority::Normal,
    FarmBlock,
    &FarmBlock::$transformOnFall,
    void,
    BlockSource&    region,
    BlockPos const& pos,
    Actor*          actor,
    float           fallDistance
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().farmlandTrample) {
        int32_t const dimId = static_cast<int32_t>(region.getDimensionId());
        if (actor != nullptr && actor->isPlayer()) {
            auto* player = static_cast<Player*>(actor);
            auto* svc    = gActiveEngine->service();
            if (svc == nullptr
                || !svc->hasFlagAt(player->getXuid(), dimId, pos.x, pos.y, pos.z, flag::Farmland)) {
                gActiveEngine->notifyDenied(*player);
                return;
            }
        } else {
            // Non-player entities trampling farmland inside protected land require EnvMobGriefing.
            if (!gActiveEngine->isEnvFlagAllowed(dimId, pos.x, pos.y, pos.z, flag::EnvMobGriefing)) {
                return;
            }
        }
    }
    origin(region, pos, actor, fallDistance);
}

LL_TYPE_INSTANCE_HOOK(
    FrostWalkerSetBlockHook,
    ll::memory::HookPriority::Normal,
    BlockSource,
    &BlockSource::$setBlock,
    bool,
    BlockPos const&              pos,
    Block const&                 block,
    int                          updateFlags,
    ActorBlockSyncMessage const* syncMsg,
    BlockChangeContext const&    changeSourceContext
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().frostWalker) {
        if (block.getTypeName() == kFrostedIceId && this->getBlock(pos).getTypeName() != kFrostedIceId) {
            int32_t const dimId = static_cast<int32_t>(this->getDimensionId());
            if (!gActiveEngine->isEnvFlagAllowed(dimId, pos.x, pos.y, pos.z, flag::EnvFrostWalker)) {
                return false;
            }
        }
    }
    return origin(pos, block, updateFlags, syncMsg, changeSourceContext);
}

LL_TYPE_INSTANCE_HOOK(
    HopperPullAboveHook,
    ll::memory::HookPriority::Normal,
    Hopper,
    &Hopper::_tryPullInItemsFromAboveContainer,
    bool,
    BlockSource& region,
    Container&   toContainer,
    Vec3 const&  pos
) {
    // Normal block hoppers are NOT checked here (handled at placement time via hopperEdgePlace).
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().minecartHopper && this->mIsEntity) {
        int32_t const dimId = static_cast<int32_t>(region.getDimensionId());
        int32_t const bx    = floorToBlock(pos.x);
        int32_t const by    = floorToBlock(pos.y);
        int32_t const bz    = floorToBlock(pos.z);
        if (!gActiveEngine->isEnvFlagAllowed(dimId, bx, by + 1, bz, flag::EnvMinecartHopper)
            || !gActiveEngine->isEnvFlagAllowed(dimId, bx, by, bz, flag::EnvMinecartHopper)) {
            return false;
        }
    }
    return origin(region, toContainer, pos);
}

LL_TYPE_INSTANCE_HOOK(
    HopperPullWorldHook,
    ll::memory::HookPriority::Normal,
    Hopper,
    &Hopper::_tryPullInItemsFromWorld,
    bool,
    BlockSource& region,
    Container&   toContainer,
    Vec3 const&  pos
) {
    if (gActiveEngine != nullptr && gActiveEngine->activeConfig().minecartHopper && this->mIsEntity) {
        int32_t const dimId = static_cast<int32_t>(region.getDimensionId());
        int32_t const bx    = floorToBlock(pos.x);
        int32_t const by    = floorToBlock(pos.y);
        int32_t const bz    = floorToBlock(pos.z);
        if (!gActiveEngine->isEnvFlagAllowed(dimId, bx, by + 1, bz, flag::EnvMinecartHopper)
            || !gActiveEngine->isEnvFlagAllowed(dimId, bx, by, bz, flag::EnvMinecartHopper)) {
            return false;
        }
    }
    return origin(region, toContainer, pos);
}

#if defined(__clang__)
#pragma clang diagnostic pop
#endif

[[nodiscard]] constexpr ProtectionsConfig makeAllDisabledConfig() noexcept {
    return ProtectionsConfig{
        .blockBreak      = false,
        .blockPlace      = false,
        .container       = false,
        .interact        = false,
        .itemFrame       = false,
        .pvp             = false,
        .entityDamage    = false,
        .pickupItem      = false,
        .explosion       = false,
        .fireSpread      = false,
        .piston          = false,
        .liquidFlow      = false,
        .dispenser       = false,
        .mobGriefing     = false,
        .farmlandTrample = false,
        .frostWalker     = false,
        .hopperEdgePlace = false,
        .minecartHopper  = false,
    };
}

} // namespace

ProtectionEngine::ProtectionEngine(
    std::shared_ptr<LandService> landService,
    LandsConfigManager&          config,
    ll::io::Logger&              logger
)
: mLandService(std::move(landService)),
  mConfig(config),
  mLogger(logger),
  mActiveCfg(makeAllDisabledConfig()) {
    gActiveEngine = this;
}

ProtectionEngine::~ProtectionEngine() { shutdown(); }

void ProtectionEngine::setHookState(
    bool        want,
    bool&       mounted,
    char const* name,
    int (*hookFn)(bool),
    bool (*unhookFn)(bool)
) {
    if (want == mounted) {
        return;
    }
    if (want) {
        int const rc = hookFn(true);
        if (rc == 0) {
            mounted = true;
        } else {
            mLogger.warn("ProtectionEngine failed to mount hook '{}' (code={}).", name, rc);
        }
    } else {
        static_cast<void>(unhookFn(true));
        mounted = false;
    }
}

void ProtectionEngine::syncConfig(ProtectionsConfig const& cfg) {
    gActiveEngine = this;
    mActiveCfg    = cfg;
    syncEventListeners(cfg);
    syncHooks(cfg);
}

void ProtectionEngine::shutdown() {
    ProtectionsConfig const allOff = makeAllDisabledConfig();
    mActiveCfg                     = allOff;
    syncEventListeners(allOff);
    syncHooks(allOff);
    mLastDenyMs.clear();
    if (gActiveEngine == this) {
        gActiveEngine = nullptr;
    }
}

void ProtectionEngine::handlePlayerDisconnect(std::string_view playerXuid) {
    if (playerXuid.empty()) {
        return;
    }
    if (auto it = mLastDenyMs.find(playerXuid); it != mLastDenyMs.end()) {
        mLastDenyMs.erase(it);
    }
}

void ProtectionEngine::notifyDenied(Player const& player) {
    if (player.isSimulated()) {
        return;
    }
    auto const xuid = player.getXuid();
    if (xuid.empty()) {
        return;
    }
    int64_t const nowMs = LandService::nowMillis();
    if (auto it = mLastDenyMs.find(xuid); it != mLastDenyMs.end()) {
        if ((nowMs - it->second) < kDenyCooldownMs) {
            return;
        }
        it->second = nowMs;
    } else {
        mLastDenyMs.emplace(xuid, nowMs);
    }

    auto const locale = player.getLocaleCode();
    auto       text   = mConfig.translate("sks.lands.protect.denied", locale);
    if (text.empty() || text == "sks.lands.protect.denied") {
        text = "你没有此领地的操作权限。";
    }
    SetTitlePacket pkt{SetTitlePacketPayload::TitleType::Actionbar, text, std::nullopt};
    pkt.sendTo(player);
}

bool ProtectionEngine::isPlayerFlagAllowed(
    Player const& player,
    int32_t       dimId,
    int32_t       x,
    int32_t       y,
    int32_t       z,
    uint64_t      flagBit
) {
    if (!mLandService) {
        return true;
    }
    if (mLandService->hasFlagAt(player.getXuid(), dimId, x, y, z, flagBit)) {
        return true;
    }
    notifyDenied(player);
    return false;
}

bool ProtectionEngine::checkItemFrameAccess(Player* player, int32_t dimId, int32_t x, int32_t y, int32_t z) {
    if (player == nullptr) {
        return true;
    }
    return isPlayerFlagAllowed(*player, dimId, x, y, z, flag::ItemFrame);
}

bool ProtectionEngine::checkEntityInteract(Player& player, int32_t dimId, int32_t x, int32_t y, int32_t z) {
    return isPlayerFlagAllowed(player, dimId, x, y, z, flag::Interact);
}

bool ProtectionEngine::isFireSpreadAllowed(int32_t dimId, int32_t x, int32_t y, int32_t z) const noexcept {
    if (!mLandService) {
        return true;
    }
    // Strictly NEVER use dual-coord fast path for fire spread.
    return mLandService->hasEnvFlagAt(dimId, x, y, z, flag::EnvFireSpread);
}

bool ProtectionEngine::isLiquidFlowAllowed(
    int32_t dimId,
    int32_t fromX,
    int32_t fromY,
    int32_t fromZ,
    int32_t toX,
    int32_t toY,
    int32_t toZ
) const noexcept {
    if (!mLandService) {
        return true;
    }
    // Dual-coord fast path: ONLY when globalAreas is empty for this dimension.
    if (mLandService->globalAreaCount(dimId) == 0
        && mLandService->areInSameLandOrWild(dimId, fromX, fromY, fromZ, toX, toY, toZ)) {
        return true;
    }
    auto const srcLand = mLandService->getLandIdAt(dimId, fromX, fromY, fromZ);
    auto const dstLand = mLandService->getLandIdAt(dimId, toX, toY, toZ);
    if (srcLand == dstLand) {
        return true;
    }
    if (dstLand.has_value() && !mLandService->hasEnvFlagAt(dimId, toX, toY, toZ, flag::EnvLiquidFlow)) {
        return false;
    }
    return true;
}

bool ProtectionEngine::isDispenserAllowed(
    int32_t dimId,
    int32_t srcX,
    int32_t srcY,
    int32_t srcZ,
    int32_t dstX,
    int32_t dstY,
    int32_t dstZ
) const noexcept {
    if (!mLandService) {
        return true;
    }
    if (mLandService->globalAreaCount(dimId) == 0
        && mLandService->areInSameLandOrWild(dimId, srcX, srcY, srcZ, dstX, dstY, dstZ)) {
        return true;
    }
    auto const srcLand = mLandService->getLandIdAt(dimId, srcX, srcY, srcZ);
    auto const dstLand = mLandService->getLandIdAt(dimId, dstX, dstY, dstZ);
    if (srcLand == dstLand) {
        return true;
    }
    if (dstLand.has_value() && !mLandService->hasEnvFlagAt(dimId, dstX, dstY, dstZ, flag::EnvDispenser)) {
        return false;
    }
    return true;
}

bool ProtectionEngine::isEnvFlagAllowed(
    int32_t  dimId,
    int32_t  x,
    int32_t  y,
    int32_t  z,
    uint64_t envFlagBit
) const noexcept {
    if (!mLandService) {
        return true;
    }
    return mLandService->hasEnvFlagAt(dimId, x, y, z, envFlagBit);
}

bool ProtectionEngine::isEnvFlagAllowedInBox(
    int32_t  dimId,
    int32_t  minX,
    int32_t  minY,
    int32_t  minZ,
    int32_t  maxX,
    int32_t  maxY,
    int32_t  maxZ,
    uint64_t envFlagBit
) const {
    if (!mLandService) {
        return true;
    }
    AreaBounds const box{
        .dimId = dimId,
        .minX  = minX,
        .minY  = minY,
        .minZ  = minZ,
        .maxX  = maxX,
        .maxY  = maxY,
        .maxZ  = maxZ,
        .is3d  = 1,
    };
    auto const landIds = mLandService->findOverlappingLandIds(box);
    for (int64_t const landId : landIds) {
        auto const info = mLandService->getLandInfo(landId);
        if (info.has_value() && (info->envFlags & envFlagBit) == 0) {
            return false;
        }
    }
    return true;
}

void ProtectionEngine::syncEventListeners(ProtectionsConfig const& cfg) {
    auto& bus = ll::event::EventBus::getInstance();

    // 1. blockBreak -> PlayerDestroyBlockEvent
    if (cfg.blockBreak && !mBlockBreakListener) {
        mBlockBreakListener =
            bus.emplaceListener<ll::event::PlayerDestroyBlockEvent>([this](ll::event::PlayerDestroyBlockEvent& ev) {
                if (!mActiveCfg.blockBreak || !mLandService) {
                    return;
                }
                auto&       player = ev.self();
                auto const& pos    = ev.pos();
                int32_t const dimId = static_cast<int32_t>(player.getDimensionId());
                if (!isPlayerFlagAllowed(player, dimId, pos.x, pos.y, pos.z, flag::BlockBreak)) {
                    ev.cancel();
                }
            });
    } else if (!cfg.blockBreak && mBlockBreakListener) {
        bus.removeListener(mBlockBreakListener);
        mBlockBreakListener.reset();
    }

    // 2. blockPlace / hopperEdgePlace -> PlayerPlacingBlockEvent
    bool const wantPlace = cfg.blockPlace || cfg.hopperEdgePlace;
    if (wantPlace && !mBlockPlaceListener) {
        mBlockPlaceListener =
            bus.emplaceListener<ll::event::PlayerPlacingBlockEvent>([this](ll::event::PlayerPlacingBlockEvent& ev) {
                if (!mLandService) {
                    return;
                }
                auto&         player = ev.self();
                auto const&   pos    = ev.pos();
                int32_t const dimId  = static_cast<int32_t>(player.getDimensionId());

                if (mActiveCfg.blockPlace
                    && !isPlayerFlagAllowed(player, dimId, pos.x, pos.y, pos.z, flag::BlockPlace)) {
                    ev.cancel();
                    return;
                }

                if (mActiveCfg.hopperEdgePlace) {
                    auto const itemName = player.getSelectedItem().getTypeName();
                    if (itemName == kHopperId) {
                        auto const placerLand = mLandService->getLandIdAt(dimId, pos.x, pos.y, pos.z);
                        auto const& dirs      = Facing::DIRECTION();
                        for (size_t i = 0; i < 6; ++i) {
                            BlockPos const nb     = pos + dirs[i];
                            auto const     nbLand = mLandService->getLandIdAt(dimId, nb.x, nb.y, nb.z);
                            if (nbLand.has_value() && nbLand != placerLand) {
                                if (!isPlayerFlagAllowed(player, dimId, nb.x, nb.y, nb.z, flag::Container)) {
                                    ev.cancel();
                                    return;
                                }
                            }
                        }
                    }
                }
            });
    } else if (!wantPlace && mBlockPlaceListener) {
        bus.removeListener(mBlockPlaceListener);
        mBlockPlaceListener.reset();
    }

    // 3. container / interact -> PlayerInteractBlockEvent (default-deny whitelist for non-container blocks)
    bool const wantInteract = cfg.container || cfg.interact;
    if (wantInteract && !mInteractBlockListener) {
        mInteractBlockListener =
            bus.emplaceListener<ll::event::PlayerInteractBlockEvent>([this](ll::event::PlayerInteractBlockEvent& ev) {
                if (!mLandService) {
                    return;
                }
                auto&         player = ev.self();
                auto const&   pos    = ev.blockPos();
                int32_t const dimId  = static_cast<int32_t>(player.getDimensionId());

                auto const itemName = ev.item().getTypeName();
                bool const isBucket = mActiveCfg.interact && isBucketItemName(itemName);
                if (isBucket) {
                    // Buckets can place liquid/powder_snow/fish into the adjacent face block across a border;
                    // check both clicked pos and face-adjacent target pos before any wilderness short-circuit.
                    auto const faceIdx = static_cast<size_t>(ev.face());
                    if (faceIdx < 6) {
                        BlockPos const target = pos + Facing::DIRECTION()[faceIdx];
                        if (!isPlayerFlagAllowed(player, dimId, target.x, target.y, target.z, flag::UseBucket)) {
                            ev.cancel();
                            return;
                        }
                    }
                    if (mLandService->getLandIdAt(dimId, pos.x, pos.y, pos.z).has_value()
                        && !isPlayerFlagAllowed(player, dimId, pos.x, pos.y, pos.z, flag::UseBucket)) {
                        ev.cancel();
                        return;
                    }
                }

                // Fast wilderness short-circuit (avoids block string checks outside lands).
                if (!mLandService->getLandIdAt(dimId, pos.x, pos.y, pos.z).has_value()) {
                    return;
                }

                auto const blockOpt = ev.block();
                if (!blockOpt) {
                    if (mActiveCfg.interact && !isBucket
                        && !isPlayerFlagAllowed(player, dimId, pos.x, pos.y, pos.z, flag::Interact)) {
                        ev.cancel();
                    }
                    return;
                }
                auto const&            block     = *blockOpt;
                std::string_view const blockName = block.getTypeName();

                if (isContainerBlock(block, blockName)) {
                    if (mActiveCfg.container
                        && !isPlayerFlagAllowed(player, dimId, pos.x, pos.y, pos.z, flag::Container)) {
                        ev.cancel();
                    }
                    return;
                }

                if (isItemFrameBlockName(blockName)) {
                    if (mActiveCfg.itemFrame
                        && !isPlayerFlagAllowed(player, dimId, pos.x, pos.y, pos.z, flag::ItemFrame)) {
                        ev.cancel();
                    }
                    return;
                }

                if (!mActiveCfg.interact || isBucket) {
                    return;
                }

                uint64_t const reqFlag =
                    isRedstoneOrDoorBlock(block, blockName) ? flag::UseRedstone : flag::Interact;
                if (!isPlayerFlagAllowed(player, dimId, pos.x, pos.y, pos.z, reqFlag)) {
                    ev.cancel();
                }
            });
    } else if (!wantInteract && mInteractBlockListener) {
        bus.removeListener(mInteractBlockListener);
        mInteractBlockListener.reset();
    }

    // 4. pvp / entityDamage / explosion -> ActorHurtEvent
    bool const wantHurt = cfg.pvp || cfg.entityDamage || cfg.explosion;
    if (wantHurt && !mActorHurtListener) {
        mActorHurtListener = bus.emplaceListener<ll::event::ActorHurtEvent>([this](ll::event::ActorHurtEvent& ev) {
            if (!mLandService) {
                return;
            }
            Actor&        victim = ev.self();
            auto const&   src    = ev.source();
            auto const    pos    = victim.getPosition();
            int32_t const dimId  = static_cast<int32_t>(victim.getDimensionId());
            int32_t const vx     = floorToBlock(pos.x);
            int32_t const vy     = floorToBlock(pos.y);
            int32_t const vz     = floorToBlock(pos.z);

            auto const cause = src.mCause;
            if (mActiveCfg.explosion
                && (cause == SharedTypes::Legacy::ActorDamageCause::BlockExplosion
                    || cause == SharedTypes::Legacy::ActorDamageCause::EntityExplosion)) {
                if (!mLandService->hasEnvFlagAt(dimId, vx, vy, vz, flag::EnvExplosion)) {
                    ev.cancel();
                    return;
                }
            }

            if (!mActiveCfg.pvp && !mActiveCfg.entityDamage) {
                return;
            }
            auto level = ll::service::getLevel();
            if (!level) {
                return;
            }
            Player* attacker = resolveAttackerPlayer(*level, src);
            if (attacker == nullptr) {
                return;
            }

            if (victim.isPlayer()) {
                if (mActiveCfg.pvp && attacker != &victim
                    && !isPlayerFlagAllowed(*attacker, dimId, vx, vy, vz, flag::Pvp)) {
                    ev.cancel();
                }
                return;
            }

            if (mActiveCfg.entityDamage) {
                uint64_t const reqFlag = isHostileMob(victim) ? flag::AttackHostile : flag::AttackPassive;
                if (!isPlayerFlagAllowed(*attacker, dimId, vx, vy, vz, reqFlag)) {
                    ev.cancel();
                }
            }
        });
    } else if (!wantHurt && mActorHurtListener) {
        bus.removeListener(mActorHurtListener);
        mActorHurtListener.reset();
    }

    // 5. pvp / entityDamage -> PlayerAttackEvent (blocks direct melee hits before knockback/entity destroy)
    bool const wantAttack = cfg.pvp || cfg.entityDamage;
    if (wantAttack && !mPlayerAttackListener) {
        mPlayerAttackListener =
            bus.emplaceListener<ll::event::PlayerAttackEvent>([this](ll::event::PlayerAttackEvent& ev) {
                if (!mLandService) {
                    return;
                }
                Player&       attacker = ev.self();
                Actor&        victim   = ev.target();
                auto const    pos      = victim.getPosition();
                int32_t const dimId    = static_cast<int32_t>(victim.getDimensionId());
                int32_t const vx       = floorToBlock(pos.x);
                int32_t const vy       = floorToBlock(pos.y);
                int32_t const vz       = floorToBlock(pos.z);

                if (victim.isPlayer()) {
                    if (mActiveCfg.pvp && &attacker != &victim
                        && !isPlayerFlagAllowed(attacker, dimId, vx, vy, vz, flag::Pvp)) {
                        ev.cancel();
                    }
                    return;
                }

                if (mActiveCfg.entityDamage) {
                    uint64_t const reqFlag = isHostileMob(victim) ? flag::AttackHostile : flag::AttackPassive;
                    if (!isPlayerFlagAllowed(attacker, dimId, vx, vy, vz, reqFlag)) {
                        ev.cancel();
                    }
                }
            });
    } else if (!wantAttack && mPlayerAttackListener) {
        bus.removeListener(mPlayerAttackListener);
        mPlayerAttackListener.reset();
    }

    // 6. pickupItem -> PlayerPickUpItemEvent
    if (cfg.pickupItem && !mPickupItemListener) {
        mPickupItemListener =
            bus.emplaceListener<ll::event::PlayerPickUpItemEvent>([this](ll::event::PlayerPickUpItemEvent& ev) {
                if (!mActiveCfg.pickupItem || !mLandService) {
                    return;
                }
                auto&         player = ev.self();
                auto const    pos    = ev.itemActor().getPosition();
                int32_t const dimId  = static_cast<int32_t>(ev.itemActor().getDimensionId());
                if (!isPlayerFlagAllowed(
                        player,
                        dimId,
                        floorToBlock(pos.x),
                        floorToBlock(pos.y),
                        floorToBlock(pos.z),
                        flag::PickupItem
                    )) {
                    ev.cancel();
                }
            });
    } else if (!cfg.pickupItem && mPickupItemListener) {
        bus.removeListener(mPickupItemListener);
        mPickupItemListener.reset();
    }

    // 7. fireSpread -> FireSpreadEvent (NEVER takes dual-coord fast path)
    if (cfg.fireSpread && !mFireSpreadListener) {
        mFireSpreadListener =
            bus.emplaceListener<ll::event::FireSpreadEvent>([this](ll::event::FireSpreadEvent& ev) {
                if (!mActiveCfg.fireSpread) {
                    return;
                }
                auto const&   pos   = ev.pos();
                int32_t const dimId = static_cast<int32_t>(ev.blockSource().getDimensionId());
                if (!isFireSpreadAllowed(dimId, pos.x, pos.y, pos.z)) {
                    ev.cancel();
                }
            });
    } else if (!cfg.fireSpread && mFireSpreadListener) {
        bus.removeListener(mFireSpreadListener);
        mFireSpreadListener.reset();
    }
}

void ProtectionEngine::syncHooks(ProtectionsConfig const& cfg) {
    setHookState(cfg.interact, mHookGameModeInteract, "GameMode::$interact",
                 &GameModeInteractHook::hook, &GameModeInteractHook::unhook);

    setHookState(cfg.itemFrame, mHookItemFrameAttack, "ItemFrameBlock::$attack",
                 &ItemFrameAttackHook::hook, &ItemFrameAttackHook::unhook);
    setHookState(cfg.itemFrame, mHookItemFrameUse, "ItemFrameBlock::use",
                 &ItemFrameUseHook::hook, &ItemFrameUseHook::unhook);

    setHookState(cfg.explosion, mHookExplosionEvent, "BlockEventCoordinator::sendEvent(Mutable)",
                 &ExplosionStartedEventHook::hook, &ExplosionStartedEventHook::unhook);
    setHookState(cfg.explosion, mHookExplosionExplode, "Explosion::explode",
                 &ExplosionExplodeHook::hook, &ExplosionExplodeHook::unhook);

    setHookState(cfg.fireSpread, mHookFireCheckBurn, "FireBlock::checkBurn",
                 &FireCheckBurnHook::hook, &FireCheckBurnHook::unhook);

    setHookState(cfg.piston, mHookPistonCheckAttached, "PistonBlockActor::_checkAttachedBlocks",
                 &PistonCheckAttachedHook::hook, &PistonCheckAttachedHook::unhook);

    setHookState(cfg.liquidFlow, mHookLiquidTrySpread, "LiquidBlock::_trySpreadTo",
                 &LiquidTrySpreadHook::hook, &LiquidTrySpreadHook::unhook);

    setHookState(cfg.dispenser, mHookDispenserDispense, "DispenserBlock::$dispenseFrom",
                 &DispenserDispenseHook::hook, &DispenserDispenseHook::unhook);
    setHookState(cfg.dispenser, mHookDropperDispense, "DropperBlock::$dispenseFrom",
                 &DropperDispenseHook::hook, &DropperDispenseHook::unhook);

    setHookState(cfg.mobGriefing, mHookMobTakeBlock, "TakeBlockGoal::$canUse",
                 &TakeBlockGoalCanUseHook::hook, &TakeBlockGoalCanUseHook::unhook);
    setHookState(cfg.mobGriefing, mHookMobPlaceBlock, "PlaceBlockGoal::$canUse",
                 &PlaceBlockGoalCanUseHook::hook, &PlaceBlockGoalCanUseHook::unhook);
    setHookState(cfg.mobGriefing, mHookMobBreakDoor, "BreakDoorGoal::$canUse",
                 &BreakDoorGoalCanUseHook::hook, &BreakDoorGoalCanUseHook::unhook);
    setHookState(cfg.mobGriefing, mHookMobEatBlock, "EatBlockGoal::$canUse",
                 &EatBlockGoalCanUseHook::hook, &EatBlockGoalCanUseHook::unhook);
    setHookState(cfg.mobGriefing, mHookMobRaidGarden, "RaidGardenGoal::$canUse",
                 &RaidGardenGoalCanUseHook::hook, &RaidGardenGoalCanUseHook::unhook);
    setHookState(cfg.mobGriefing, mHookMobHarvestFarm, "HarvestFarmBlockGoal::$tick",
                 &HarvestFarmBlockGoalTickHook::hook, &HarvestFarmBlockGoalTickHook::unhook);
    setHookState(cfg.mobGriefing, mHookWitherDestroyBlocks, "WitherBoss::_destroyBlocks",
                 &WitherDestroyBlocksHook::hook, &WitherDestroyBlocksHook::unhook);

    setHookState(cfg.farmlandTrample, mHookFarmTransformOnFall, "FarmBlock::$transformOnFall",
                 &FarmTransformOnFallHook::hook, &FarmTransformOnFallHook::unhook);

    setHookState(cfg.frostWalker, mHookFrostWalkerSetBlock, "BlockSource::$setBlock(frostWalker)",
                 &FrostWalkerSetBlockHook::hook, &FrostWalkerSetBlockHook::unhook);

    setHookState(cfg.minecartHopper, mHookHopperPullAbove, "Hopper::_tryPullInItemsFromAboveContainer",
                 &HopperPullAboveHook::hook, &HopperPullAboveHook::unhook);
    setHookState(cfg.minecartHopper, mHookHopperPullWorld, "Hopper::_tryPullInItemsFromWorld",
                 &HopperPullWorldHook::hook, &HopperPullWorldHook::unhook);
}

} // namespace sks::lands
