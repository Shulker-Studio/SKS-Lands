#pragma once

#include "model/LandModels.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

class Player;

namespace sks::lands {

class LandService;
class LandsConfigManager;
class RankBridge;
class SelectionManager;
class TeamBridge;
struct LandInfo;
struct LandQuota;

class LandForms : public std::enable_shared_from_this<LandForms> {
public:
    LandForms(
        std::shared_ptr<LandService>      landService,
        std::shared_ptr<SelectionManager> selectionManager,
        LandsConfigManager&               config,
        RankBridge&                       rankBridge,
        TeamBridge&                       teamBridge
    );
    ~LandForms() = default;

    LandForms(LandForms const&)            = delete;
    LandForms(LandForms&&)                 = delete;
    LandForms& operator=(LandForms const&) = delete;
    LandForms& operator=(LandForms&&)      = delete;

    void registerHubEntry();
    void shutdown();

    void openMainMenu(Player& player);
    void openLandListMenu(Player& player);
    void openLandDetailMenu(Player& player, int64_t landId);
    void openCreateLandForm(Player& player);
    void openQuickClaimForm(Player& player);
    void openFlagsMenu(Player& player, int64_t landId);
    void openTrustMenu(Player& player, int64_t landId);
    void openRenameForm(Player& player, int64_t landId);
    void openTransferForm(Player& player, int64_t landId);
    void openTransferConfirmModal(Player& targetPlayer, PendingTransfer const& pending);

private:
    enum class FlagTab : uint8_t {
        Guest = 0,
        Ally,
        Member,
        Env,
    };

    [[nodiscard]] bool        isActive() const noexcept { return mActive.load(std::memory_order_acquire); }
    [[nodiscard]] std::string tr(std::string_view key, std::string_view locale, std::string_view fallback) const;
    [[nodiscard]] std::string describeError(LandOpError err, std::string_view locale) const;
    [[nodiscard]] bool        isAdminPlayer(Player const& player) const;
    [[nodiscard]] bool        canManageLand(Player const& player, LandInfo const& info) const;
    [[nodiscard]] bool        canDeleteOrTransferLand(Player const& player, LandInfo const& info) const;
    [[nodiscard]] LandQuota   getEffectiveQuota(Player const& player, bool forTeam) const;

    void pushNav(std::string_view playerXuid, int64_t landId, int menuKind);
    void openFlagTabEditor(Player& player, int64_t landId, FlagTab tab);
    void openAddTrustForm(Player& player, int64_t landId);
    void openTrustEntryMenu(Player& player, int64_t landId, std::string const& targetId, TrustRole currentRole);
    void openDeleteConfirmModal(Player& player, int64_t landId, std::string const& landName);

    std::atomic_bool                  mActive{true};
    std::weak_ptr<LandService>        mLandService;
    std::weak_ptr<SelectionManager>   mSelectionManager;
    LandsConfigManager*               mConfig     = nullptr;
    RankBridge*                       mRankBridge = nullptr;
    TeamBridge*                       mTeamBridge = nullptr;
};

} // namespace sks::lands
