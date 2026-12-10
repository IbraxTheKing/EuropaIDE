#include "europa_core.h"

#include <exception>

#include "europa/events/event_bus.hpp"

namespace {

struct SelfTestEvent {
    static constexpr std::string_view kName = "core.selftest";
    int value = 0;
};

}  // namespace

extern "C" {

uint32_t europa_core_abi_version(void) { return EUROPA_CORE_ABI_VERSION; }

const char* europa_core_version(void) { return EUROPA_VERSION_STRING; }

int32_t europa_core_selftest(void) {
    // Aucune exception ne doit traverser la frontiere C.
    try {
        eu::events::EventBus bus;
        int received = 0;
        auto sub = bus.subscribe<SelfTestEvent>([&](const SelfTestEvent& e) { received = e.value; },
                                                eu::events::Delivery::Sync);
        bus.publish(SelfTestEvent{42});
        return received == 42 ? 0 : 1;
    } catch (...) {
        return 2;
    }
}

}  // extern "C"
