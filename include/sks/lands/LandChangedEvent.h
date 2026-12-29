#pragma once

#include "ll/api/event/Event.h"
#include "ll/api/event/EventId.h"

#include <cstdint>
#include <string>
#include <utility>

namespace sks::lands {

enum class LandChangeAction : uint8_t {
    Created = 0,
    Deleted,
    Renamed,
    PriorityChanged,
    OwnerChanged,
    FlagsChanged,
    TrustChanged,
    AreaAdded,
    AreaRemoved,
    AreaUpdated,
};

class LandChangedEvent final : public ll::event::Event {
public:
    LandChangedEvent(int64_t landId, std::string ownerId, LandChangeAction action)
    : mLandId(landId), mOwnerId(std::move(ownerId)), mAction(action) {}

    [[nodiscard]] ll::event::EventId getId() const override { return ll::event::getEventId<LandChangedEvent>; }
    [[nodiscard]] int64_t            landId() const noexcept { return mLandId; }
    [[nodiscard]] std::string const& ownerId() const noexcept { return mOwnerId; }
    [[nodiscard]] LandChangeAction   action() const noexcept { return mAction; }

private:
    int64_t          mLandId;
    std::string      mOwnerId;
    LandChangeAction mAction;
};

} // namespace sks::lands
