#include "event/LandChangedEventEmitter.h"

#include "sks/lands/LandChangedEvent.h"

#include "ll/api/event/Emitter.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/mod/NativeMod.h"

#include <memory>

namespace sks::lands {

namespace {

std::unique_ptr<ll::event::EmitterBase> landChangedEmitterFactory();

class LandChangedEventEmitter final : public ll::event::Emitter<landChangedEmitterFactory, LandChangedEvent> {};

std::unique_ptr<ll::event::EmitterBase> landChangedEmitterFactory() {
    return std::make_unique<LandChangedEventEmitter>();
}

} // namespace

void registerLandChangedEventEmitter() {
    try {
        auto& bus = ll::event::EventBus::getInstance();
        if (!bus.hasEvent(ll::event::getEventId<LandChangedEvent>)) {
            bus.setEventEmitter<LandChangedEvent>(landChangedEmitterFactory, ll::mod::NativeMod::current());
        }
    } catch (...) {}
}

} // namespace sks::lands
