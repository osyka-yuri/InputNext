#include "state.hpp"

#include "audio/native_port.hpp"
#include "audio/service.hpp"
#include "core/service.hpp"
#include "dependencies.hpp"
#include "dinput/force_feedback/service.hpp"
#include "dinput/input_access.hpp"
#include "dinput/profile.hpp"
#include "effects/identity.hpp"
#include "effects/service.hpp"
#include "gameinput/native/port.hpp"
#include "gameinput/output/connections/manager.hpp"
#include "gameinput/runtime/factory.hpp"
#include "gameinput/runtime/output_access.hpp"
#include "metadata/windows/provider.hpp"
#include "native.hpp"
#include "native_paths.hpp"
#include "output/body/audio_route_control.hpp"
#include "output/composition/authority_owner.hpp"
#include "output/render/control.hpp"
#include "profiles/application.hpp"
#include "runtime/system_input/bridge.hpp"
#include <inputnext/device_identity.hpp>
#include <inputnext/focus.hpp>
#include <inputnext/gameinput_runtime.hpp>
#include <inputnext/gameinput_xinput.hpp>
#include <inputnext/output.hpp>
#include <inputnext/output_executor.hpp>

#include <Windows.h>
#include <objbase.h>
#include <profileapi.h>

#include <bit>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace inputnext::runtime_detail {
namespace {

constexpr output::internal_owner_key profile_owner{0x50524F46494C45ULL};
constinit effects::identity_source production_effect_identities;

[[nodiscard]] runtime_id create_runtime_identity() {
    GUID value{};
    if (CoCreateGuid(&value) != S_OK) {
        throw std::runtime_error{"native session runtime identity generation failed"};
    }

    runtime_id identity{};
    identity.bytes = std::bit_cast<decltype(identity.bytes)>(value);
    if (!identity.valid()) {
        throw std::runtime_error{"native session runtime identity is invalid"};
    }
    return identity;
}

[[nodiscard]] std::uint64_t query_qpc_frequency() {
    LARGE_INTEGER value{};
    if (QueryPerformanceFrequency(&value) == FALSE || value.QuadPart <= 0) {
        const auto error = GetLastError();
        throw std::system_error(
            static_cast<int>(error == ERROR_SUCCESS ? ERROR_INVALID_DATA : error),
            std::system_category(),
            "QueryPerformanceFrequency");
    }
    return static_cast<std::uint64_t>(value.QuadPart);
}

[[nodiscard]] std::thread
launch_worker([[maybe_unused]] void* launcher_context, const worker_entry entry, void* context) {
    return std::thread{entry, context};
}

[[nodiscard]] dinput::force_feedback::motors query_directinput_motors(void* context,
    const connection_target target) noexcept {
    const auto support =
        static_cast<gameinput_detail::gameinput_output_connections*>(context)->rumble_support(
            target);
    return support.has_value() ? dinput::force_feedback::motors{.low = support->low_frequency,
                                     .high = support->high_frequency,
                                     .backend = support->backend}
                               : dinput::force_feedback::motors{};
}

[[noreturn]] void throw_preparation_failure(const char* message) {
    throw std::runtime_error{message};
}

} // namespace

native_session::implementation::implementation(const runtime_id runtime_identity)
    : identity(runtime_identity),
      registry(runtime_identity) {
}

native_session::implementation::~implementation() noexcept {
    shutdown();
}

std::unique_ptr<native_session> native_session::implementation::prepare(
    native_session_dependencies dependencies) {
    if (!dependencies.identity.valid() || !dependencies.runtime_library.is_absolute() ||
        dependencies.native == nullptr || dependencies.metadata == nullptr ||
        dependencies.focus_source == nullptr || dependencies.audio_factory == nullptr ||
        dependencies.audio_launcher == nullptr) {
        throw std::invalid_argument{"native session preparation requires valid owned ports"};
    }

    auto state = std::make_unique<implementation>(dependencies.identity);
    state->qpc_frequency = query_qpc_frequency();
    if (dependencies.profile_settings.input.has_system_routes() ||
        dependencies.profile_settings.input.uses_touchpad_contacts()) {
        try {
            state->system_input_bridge = system_input::bridge::create(
                dependencies.runtime_library.parent_path() / L"inputnext-delivery.exe",
                dependencies.profile_settings.input);
            if (state->system_input_bridge == nullptr) {
                OutputDebugStringA("InputNext system input: bridge preparation failed\n");
            }
        } catch (...) {
            OutputDebugStringA("InputNext system input: companion path preparation failed\n");
        }
    }
    state->runtime = gameinput_detail::runtime_factory::create(state->registry,
        gameinput_options{.runtime_library = std::move(dependencies.runtime_library)},
        std::move(dependencies.native),
        std::move(dependencies.metadata),
        dependencies.profile_settings.input,
        state->system_input_bridge.get());

    auto runtime_access = gameinput_detail::runtime_output_access::create(*state->runtime);
    if (!runtime_access.has_value()) {
        throw_preparation_failure("native session output access activation failed");
    }
    state->runtime_access = std::move(*runtime_access);

    state->focus_observer =
        std::make_unique<focus::observer>(state->identity, std::move(dependencies.focus_source));
    state->output_composition = std::make_unique<output::detail::composition>(state->identity,
        state->registry,
        *state->focus_observer);

    auto executor = output::executor::create(state->output_composition->public_authority());
    if (!executor.has_value()) {
        throw_preparation_failure("native session output executor creation failed");
    }
    state->output_executor = std::move(*executor);

    auto rumble = state->output_composition->make_xinput_rumble();
    if (!rumble.has_value()) {
        throw_preparation_failure("native session XInput output bridge creation failed");
    }
    state->presentation_service = std::make_unique<gameinput_xinput>(*state->runtime,
        *state->focus_observer,
        state->qpc_frequency,
        std::move(*rumble));

    state->core_service = std::make_unique<core::service>(state->identity,
        state->qpc_frequency,
        state->registry,
        *state->runtime,
        *state->focus_observer,
        state->presentation_service->presentation());

    const auto profile_producer = state->output_composition->make_producer({.owner = profile_owner,
        .priority = output::internal_priority::game_profile,
        .ttl = output::ttl_permission::finite_or_indefinite,
        .foreground = output::foreground_policy::foreground_bound});
    if (!profile_producer.has_value()) {
        throw_preparation_failure("native session profile grant creation failed");
    }
    state->profile_application = std::make_unique<profiles::application>(*profile_producer,
        state->presentation_service->presentation());
    if (state->profile_application->replace_profile(dependencies.profile_settings.effects)
            .failure.has_value()) {
        throw_preparation_failure("native session profile configuration is invalid");
    }

    auto connections =
        gameinput_detail::gameinput_output_connections::create(*state->runtime_access,
            *state->output_executor);
    if (!connections.has_value()) {
        throw_preparation_failure("native session output connections creation failed");
    }
    state->connections = std::move(*connections);

    auto feedback = std::make_unique<dinput::force_feedback::service>(*state->output_composition,
        *state->output_executor,
        state->connections.get(),
        &query_directinput_motors);
    const auto& directinput_settings = dependencies.profile_settings.directinput;
    const dinput::device_model directinput_model{directinput_settings.digital_triggers,
        directinput_settings.trigger_threshold};
    state->directinput_access = std::make_shared<dinput::input_access>(*state->core_service,
        *state->runtime,
        *state->focus_observer,
        std::move(feedback),
        directinput_model);

    state->audio_routes = std::make_unique<output::detail::audio_route_control>(
        state->output_composition->audio_routes());
    state->body_render =
        std::make_unique<output::detail::body_render_control>(*state->output_executor);
    auto audio = audio_detail::audio_service::create({.runtime = *state->runtime,
        .connections = *state->connections,
        .route_control = *state->audio_routes,
        .render_control = *state->body_render,
        .native_factory = std::move(dependencies.audio_factory),
        .worker_launcher = std::move(dependencies.audio_launcher)});
    if (!audio.has_value()) {
        throw_preparation_failure("native session audio service creation failed");
    }
    state->audio = std::move(*audio);

    auto& identities = dependencies.effects_identities != nullptr ? *dependencies.effects_identities
                                                                  : production_effect_identities;
    state->effects_service = std::make_unique<effects::service>(effects::service_dependencies{
        .identity = state->identity,
        .registry = state->registry,
        .authority = state->output_composition->public_authority(),
        .core = *state->core_service,
        .runtime = *state->runtime,
        .output_access = *state->runtime_access,
        .connections = *state->connections,
        .audio = *state->audio,
        .identities = identities,
    });

    auto owner = std::unique_ptr<native_session>{new native_session{std::move(state)}};
    auto& prepared = *owner->implementation_;
    prepared.launch(dependencies.launch_worker != nullptr ? dependencies.launch_worker
                                                          : &launch_worker,
        dependencies.launch_context);
    return owner;
}

std::unique_ptr<native_session> native_session::prepare() {
    native_session_dependencies options{};
    options.identity = create_runtime_identity();
    options.runtime_library = runtime_library_path();
    options.profile_settings = load_process_profile();
    options.native = gameinput_detail::make_native_gameinput();
    options.metadata = metadata_detail::make_windows_metadata_provider();
    options.focus_source = focus::make_current_process_source(true);
    options.audio_factory = audio_detail::make_windows_native_port_factory();
    options.audio_launcher = audio_detail::make_std_audio_worker_launcher();
    return prepare(std::move(options));
}

std::unique_ptr<native_session> native_session::prepare(native_session_dependencies dependencies) {
    return implementation::prepare(std::move(dependencies));
}

} // namespace inputnext::runtime_detail
