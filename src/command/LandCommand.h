#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

namespace sks::lands {

class LandForms;
class LandService;
class LandsConfigManager;
class RankBridge;
class SelectionManager;
class TeamBridge;

// Split enums per design §9.1 to eliminate no-arg overload conflicts.
enum class LandRequiredTargetAction : int { del, flag };     // Requires <id|name> (no zero-arg overload)
enum class LandOptionalTargetAction : int { info, preview }; // Supports no-arg, <id>, and <name>
enum class LandTrustRole : int { member, admin };
enum class LandTransferReply : int { accept, deny };

struct LandCommandDeps {
    std::shared_ptr<LandService>      landService;
    std::shared_ptr<SelectionManager> selectionManager;
    std::shared_ptr<LandForms>        landForms;
    LandsConfigManager*               config     = nullptr;
    RankBridge*                       rankBridge = nullptr;
    TeamBridge*                       teamBridge = nullptr;
};

class LandCommand {
public:
    LandCommand() = default;
    ~LandCommand();

    LandCommand(LandCommand const&)            = delete;
    LandCommand(LandCommand&&)                 = delete;
    LandCommand& operator=(LandCommand const&) = delete;
    LandCommand& operator=(LandCommand&&)      = delete;

    void registerCommands(LandCommandDeps deps);
    void unregister();

private:
    struct State;
    std::shared_ptr<State> mState;
    bool                   mRegistered = false;
};

} // namespace sks::lands
