#pragma once

#include "gameinput/native/port.hpp"
#include "input/program.hpp"
#include "input/system_input_events.hpp"
#include "metadata/provider.hpp"
#include <inputnext/device_identity.hpp>
#include <inputnext/device_registry.hpp>
#include <inputnext/gameinput_runtime.hpp>

#include <cstdint>
#include <memory>

namespace inputnext::history_detail {
class history_store;
}

namespace inputnext::gameinput_detail {

struct facts_generation_seed final {
    std::uint64_t requested{};
    std::uint64_t installed{};
};

class runtime_factory final {
public:
    // A supplied system input sink is borrowed and must outlive the runtime and any drained
    // publication sources retained by its device registry.
    [[nodiscard]] static std::unique_ptr<gameinput_runtime> create(device_registry& registry,
        gameinput_options options,
        std::unique_ptr<native_gameinput> native,
        std::unique_ptr<metadata_provider> metadata,
        input::program mappings = input::program::identity(),
        system_input::input_sink* system_input = nullptr);
    [[nodiscard]] static bool seed_facts_generation(gameinput_runtime& runtime,
        connection_target target,
        facts_generation_seed seed);
    [[nodiscard]] static history_detail::history_store& history_for_test(
        gameinput_runtime& runtime) noexcept;
    static void set_before_history_open_test_hook(gameinput_runtime& runtime,
        void (*hook)(void*) noexcept,
        void* context) noexcept;
};

} // namespace inputnext::gameinput_detail
