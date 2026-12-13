#include "wire.hpp"

#include "input/keyboard_key.hpp"
#include "input/system_bindings.hpp"
#include "input/system_input_events.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace inputnext::system_input::wire {
namespace {

constexpr std::array<std::uint8_t, 4U> magic{'I', 'N', 'D', 'L'};
constexpr std::uint16_t protocol_version{1U};
constexpr std::size_t nonce_size{16U};
constexpr std::size_t catalogue_start{20U};
constexpr std::size_t record_size{4U};
constexpr std::size_t maximum_catalogue_payload{
    catalogue_start +
    (record_size * (input::system_binding_capacity + input::system_action_capacity))};
constexpr std::uint32_t pointer_option{1U};
constexpr std::uint32_t scroll_option{2U};
constexpr std::uint32_t drag_option{4U};
constexpr std::uint32_t known_options{pointer_option | scroll_option | drag_option};

template <typename UInt>
[[nodiscard]] UInt get(const std::uint8_t* bytes, std::size_t offset) noexcept {
    std::uint64_t value{};
    for (std::size_t index{}; index < sizeof(UInt); ++index) {
        value |= static_cast<std::uint64_t>(bytes[offset + index]) << (8U * index);
    }
    return static_cast<UInt>(value);
}

template <typename UInt>
void put(std::uint8_t* bytes, std::size_t offset, UInt value) noexcept {
    for (std::size_t index{}; index < sizeof(UInt); ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (8U * index));
    }
}

[[nodiscard]] constexpr bool is_handshake(kind type) noexcept {
    return type == kind::hello || type == kind::ready;
}

[[nodiscard]] constexpr bool is_gesture(system_binding_kind type) noexcept {
    return (type >= system_binding_kind::swipe_left &&
               type <= system_binding_kind::two_finger_tap) ||
           input::is_indexed_gesture(type);
}

[[nodiscard]] constexpr bool valid_action(system_action action) noexcept {
    switch (action.kind) {
    case system_action_kind::none:
        return false;
    case system_action_kind::key:
        return input::valid_keyboard_key(action.value);
    case system_action_kind::mouse:
        return action.value >= 1U && action.value <= 5U;
    case system_action_kind::wheel:
        return action.value >= 1U && action.value <= 4U;
    }
    return false;
}

[[nodiscard]] constexpr std::optional<std::size_t> runtime_payload(kind type) noexcept {
    switch (type) {
    case kind::invalid:
    case kind::hello:
    case kind::ready:
        return std::nullopt;
    case kind::error:
    case kind::retire:
    case kind::pointer_lost:
        return 8U;
    case kind::ping:
    case kind::pong:
    case kind::grant:
    case kind::revoke:
    case kind::reset:
    case kind::close:
        return 0U;
    case kind::baseline:
    case kind::pointer_ready:
        return 16U;
    case kind::observation:
        return 42U;
    case kind::move:
        return 32U;
    case kind::scroll:
        return 19U;
    case kind::drag:
        return 25U;
    }
    return std::nullopt;
}

[[nodiscard]] constexpr std::size_t catalogue_payload(const catalogue& value) noexcept {
    return catalogue_start + (record_size * (static_cast<std::size_t>(value.binding_count) +
                                                static_cast<std::size_t>(value.action_count)));
}

[[nodiscard]] bool canonical_observation(const message& value) noexcept {
    const bool has_gesture = is_gesture(value.gesture);
    if ((!has_gesture && value.gesture != system_binding_kind::none) ||
        ((value.gesture == system_binding_kind::tap) != (value.tap_token != 0U))) {
        return false;
    }
    switch (value.held) {
    case held_update::unchanged:
        return value.active == 0U && (value.wheel_edges != 0U || has_gesture) &&
               value.observation_qpc != 0U;
    case held_update::replace:
        return value.observation_qpc != 0U;
    case held_update::drop_touch:
        return value.active == 0U && value.wheel_edges == 0U &&
               ((value.observation_qpc != 0U) == has_gesture);
    }
    return false;
}

[[nodiscard]] bool canonical_unused_fields(const message& value) noexcept {
    const auto type = value.type;
    return (type == kind::observation ||
               (value.held == held_update::unchanged && value.active == 0U &&
                   value.wheel_edges == 0U && value.gesture == system_binding_kind::none)) &&
           (type == kind::observation || type == kind::drag || type == kind::move ||
               value.tap_token == 0U) &&
           (type == kind::move || (value.dx == 0 && value.dy == 0)) &&
           (type == kind::scroll || (value.scroll_steps == 0 && value.axis == wheel_axis::none)) &&
           (type == kind::drag || value.drag == drag_phase::none) &&
           (type == kind::error || (value.reason == 0U && value.native_error == 0U));
}

[[nodiscard]] bool canonical_message(const message& value) noexcept {
    if (!canonical_unused_fields(value)) {
        return false;
    }

    const bool no_connection = value.connection == 0U && value.observation_qpc == 0U;
    switch (value.type) {
    case kind::invalid:
    case kind::hello:
    case kind::ready:
        return false;
    case kind::error:
        return no_connection && value.generation == 0U && value.sequence == 0U &&
               value.reason >= reason_bootstrap && value.reason <= reason_delivery;
    case kind::ping:
    case kind::pong:
        return no_connection && value.generation == 0U && value.sequence != 0U;
    case kind::grant:
    case kind::revoke:
    case kind::reset:
        return no_connection && value.generation != 0U && value.sequence == 0U;
    case kind::close:
        return no_connection && value.generation == 0U && value.sequence == 0U;
    default:
        break;
    }
    if (value.generation == 0U || value.sequence == 0U || value.connection == 0U) {
        return false;
    }
    switch (value.type) {
    case kind::baseline:
    case kind::pointer_ready:
        return value.observation_qpc != 0U;
    case kind::observation:
        return canonical_observation(value);
    case kind::retire:
    case kind::pointer_lost:
        return value.observation_qpc == 0U;
    case kind::move:
        return value.observation_qpc != 0U && (value.dx != 0 || value.dy != 0) &&
               value.dx >= -maximum_move_delta && value.dx <= maximum_move_delta &&
               value.dy >= -maximum_move_delta && value.dy <= maximum_move_delta;
    case kind::scroll:
        return value.observation_qpc != 0U && value.scroll_steps != 0 &&
               value.scroll_steps >= -maximum_scroll_steps &&
               value.scroll_steps <= maximum_scroll_steps &&
               (value.axis == wheel_axis::vertical || value.axis == wheel_axis::horizontal);
    case kind::drag:
        return value.tap_token != 0U &&
               ((value.drag == drag_phase::begin && value.observation_qpc != 0U) ||
                   ((value.drag == drag_phase::end || value.drag == drag_phase::cancel) &&
                       value.observation_qpc == 0U));
    default:
        return false;
    }
}

void encode_header(frame_buffer& output, const message& value, std::size_t payload) noexcept {
    std::fill_n(output.begin(), header_size, std::uint8_t{});
    std::ranges::copy(magic, output.begin());
    put(output.data(), 4U, protocol_version);
    put(output.data(), 6U, static_cast<std::uint16_t>(value.type));
    put(output.data(), 8U, static_cast<std::uint32_t>(payload));
    put(output.data(), 16U, value.generation);
    put(output.data(), 24U, value.sequence);
}

void encode_event(const message& value, std::uint8_t* body) noexcept {
    put(body, 0U, value.connection);
    if (value.type == kind::retire || value.type == kind::pointer_lost) {
        return;
    }
    put(body, 8U, value.observation_qpc);
    switch (value.type) {
    case kind::observation:
        put(body, 16U, value.active);
        put(body, 24U, value.wheel_edges);
        put(body, 32U, value.tap_token);
        body[40U] = static_cast<std::uint8_t>(value.held);
        body[41U] = static_cast<std::uint8_t>(value.gesture);
        break;
    case kind::move:
        put(body, 16U, std::bit_cast<std::uint32_t>(value.dx));
        put(body, 20U, std::bit_cast<std::uint32_t>(value.dy));
        put(body, 24U, value.tap_token);
        break;
    case kind::scroll:
        put(body, 16U, std::bit_cast<std::uint16_t>(value.scroll_steps));
        body[18U] = static_cast<std::uint8_t>(value.axis);
        break;
    case kind::drag:
        put(body, 16U, value.tap_token);
        body[24U] = static_cast<std::uint8_t>(value.drag);
        break;
    default:
        break;
    }
}

void decode_event(message& value, const std::uint8_t* body) noexcept {
    value.connection = get<std::uint64_t>(body, 0U);
    if (value.type == kind::retire || value.type == kind::pointer_lost) {
        return;
    }
    value.observation_qpc = get<std::uint64_t>(body, 8U);
    switch (value.type) {
    case kind::observation:
        value.active = get<std::uint64_t>(body, 16U);
        value.wheel_edges = get<std::uint64_t>(body, 24U);
        value.tap_token = get<std::uint64_t>(body, 32U);
        value.held = static_cast<held_update>(body[40U]);
        value.gesture = static_cast<system_binding_kind>(body[41U]);
        break;
    case kind::move:
        value.dx = std::bit_cast<std::int32_t>(get<std::uint32_t>(body, 16U));
        value.dy = std::bit_cast<std::int32_t>(get<std::uint32_t>(body, 20U));
        value.tap_token = get<std::uint64_t>(body, 24U);
        break;
    case kind::scroll:
        value.scroll_steps = std::bit_cast<std::int16_t>(get<std::uint16_t>(body, 16U));
        value.axis = static_cast<wheel_axis>(body[18U]);
        break;
    case kind::drag:
        value.tap_token = get<std::uint64_t>(body, 16U);
        value.drag = static_cast<drag_phase>(body[24U]);
        break;
    default:
        break;
    }
}

[[nodiscard]] bool
complete_frame(const std::uint8_t* bytes, std::size_t length, std::size_t& payload) noexcept {
    return length >= header_size && payload_size(bytes, header_size, payload) &&
           length == header_size + payload;
}

struct action_list_features final {
    bool held{};
    bool left_mouse{};
};

[[nodiscard]] std::optional<action_list_features> inspect_actions(
    std::span<const system_action> list) noexcept {
    action_list_features features;
    for (std::size_t item{}; item < list.size(); ++item) {
        const auto action = list[item];
        if (!valid_action(action)) {
            return std::nullopt;
        }
        if (action.kind == system_action_kind::wheel) {
            continue;
        }
        const auto previous = list.first(item);
        if (std::ranges::find(previous, action) != previous.end()) {
            return std::nullopt;
        }
        features.held = true;
        features.left_mouse |= action.kind == system_action_kind::mouse && action.value == 1U;
    }
    return features;
}

} // namespace

std::optional<catalogue_masks> inspect(const catalogue& value) noexcept {
    if (value.binding_count > value.bindings.size()) {
        return std::nullopt;
    }
    const auto bindings = std::span{value.bindings}.first(value.binding_count);
    const auto actions = std::span{value.actions}.first(value.action_count);
    catalogue_masks masks{.contacts = value.pointer_enabled || value.scroll_enabled};
    system_binding_kind last_gesture{};
    std::size_t cursor{};
    bool can_drag{};
    for (std::size_t index{}; index < bindings.size(); ++index) {
        const auto binding = bindings[index];
        const bool physical = binding.kind == system_binding_kind::physical;
        if (physical ? last_gesture != system_binding_kind::none
                     : !is_gesture(binding.kind) || binding.touch_dependent ||
                           binding.kind <= last_gesture ||
                           (input::is_indexed_gesture(binding.kind) &&
                               binding.kind != input::indexed_gesture_kind(index))) {
            return std::nullopt;
        }
        if (binding.count == 0U || binding.first != cursor ||
            cursor + binding.count > actions.size()) {
            return std::nullopt;
        }
        const auto list = actions.subspan(cursor, binding.count);
        const auto features = inspect_actions(list);
        if (!features.has_value()) {
            return std::nullopt;
        }
        if (physical) {
            (features->held ? masks.held : masks.wheel_only) |= std::uint64_t{1U} << index;
        } else {
            can_drag |= binding.kind == system_binding_kind::tap && features->left_mouse;
            masks.contacts = true;
            last_gesture = binding.kind;
        }
        cursor += list.size();
    }
    if (cursor != actions.size() || (value.drag_enabled && (!value.pointer_enabled || !can_drag))) {
        return std::nullopt;
    }
    return masks;
}

bool encode(const message& value, frame_buffer& output, std::size_t& size) noexcept {
    const auto payload = runtime_payload(value.type);
    if (!payload.has_value() || !canonical_message(value)) {
        return false;
    }
    encode_header(output, value, *payload);
    auto* body = output.data() + header_size;
    if (value.type == kind::error) {
        put(body, 0U, value.reason);
        put(body, 4U, value.native_error);
    } else if (*payload != 0U) {
        encode_event(value, body);
    }
    size = header_size + *payload;
    return true;
}

bool encode(const handshake& value, frame_buffer& output, std::size_t& size) noexcept {
    const auto& config = value.configuration;
    if (!is_handshake(value.type) || !inspect(config).has_value()) {
        return false;
    }
    const auto payload = catalogue_payload(config);
    encode_header(output, message{.type = value.type}, payload);
    auto* body = output.data() + header_size;
    std::ranges::copy(value.nonce, body);
    const auto options = static_cast<std::uint16_t>((config.pointer_enabled ? pointer_option : 0U) |
                                                    (config.scroll_enabled ? scroll_option : 0U) |
                                                    (config.drag_enabled ? drag_option : 0U));
    put(body, nonce_size, options);
    body[18U] = config.binding_count;
    body[19U] = config.action_count;
    auto* record = body + catalogue_start;
    for (const auto& binding : std::span{config.bindings}.first(config.binding_count)) {
        record[0U] = static_cast<std::uint8_t>(binding.kind);
        record[1U] = static_cast<std::uint8_t>(binding.touch_dependent);
        record[2U] = binding.first;
        record[3U] = binding.count;
        record += record_size;
    }
    for (const auto& action : std::span{config.actions}.first(config.action_count)) {
        put(record, 0U, static_cast<std::uint16_t>(action.kind));
        put(record, 2U, action.value);
        record += record_size;
    }
    size = header_size + payload;
    return true;
}

bool payload_size(const std::uint8_t* header,
    std::size_t header_length,
    std::size_t& size) noexcept {
    if (header == nullptr || header_length != header_size ||
        !std::equal(magic.begin(), magic.end(), header) ||
        get<std::uint16_t>(header, 4U) != protocol_version ||
        get<std::uint32_t>(header, 12U) != 0U ||
        std::any_of(header + 32U, header + header_size, [](std::uint8_t byte) {
            return byte != 0U;
        })) {
        return false;
    }
    const auto tag = get<std::uint16_t>(header, 6U);
    if (tag > static_cast<std::uint16_t>(kind::drag)) {
        return false;
    }
    const auto kind = static_cast<wire::kind>(tag);
    const auto declared = static_cast<std::size_t>(get<std::uint32_t>(header, 8U));
    if (is_handshake(kind)) {
        if (declared < catalogue_start || declared > maximum_catalogue_payload ||
            (declared - catalogue_start) % record_size != 0U) {
            return false;
        }
    } else if (runtime_payload(kind) != declared) {
        return false;
    }
    size = declared;
    return true;
}

bool decode(const std::uint8_t* bytes, std::size_t length, message& output) noexcept {
    std::size_t payload{};
    if (!complete_frame(bytes, length, payload)) {
        return false;
    }
    message value{
        .type = static_cast<kind>(get<std::uint16_t>(bytes, 6U)),
        .generation = get<std::uint64_t>(bytes, 16U),
        .sequence = get<std::uint64_t>(bytes, 24U),
    };
    if (is_handshake(value.type)) {
        return false;
    }
    const auto* body = bytes + header_size;
    if (value.type == kind::error) {
        value.reason = get<std::uint32_t>(body, 0U);
        value.native_error = get<std::uint32_t>(body, 4U);
    } else if (payload != 0U) {
        decode_event(value, body);
    }
    if (!canonical_message(value)) {
        return false;
    }
    output = value;
    return true;
}

bool decode(const std::uint8_t* bytes, std::size_t length, handshake& output) noexcept {
    std::size_t payload{};
    if (!complete_frame(bytes, length, payload)) {
        return false;
    }
    handshake value{.type = static_cast<kind>(get<std::uint16_t>(bytes, 6U))};
    if (!is_handshake(value.type) || get<std::uint64_t>(bytes, 16U) != 0U ||
        get<std::uint64_t>(bytes, 24U) != 0U) {
        return false;
    }
    const auto* body = bytes + header_size;
    std::copy_n(body, nonce_size, value.nonce.begin());
    auto& config = value.configuration;
    const auto options = static_cast<std::uint32_t>(get<std::uint16_t>(body, nonce_size));
    config.binding_count = body[18U];
    config.action_count = body[19U];
    if ((options & ~known_options) != 0U || config.binding_count > config.bindings.size() ||
        payload != catalogue_payload(config)) {
        return false;
    }
    config.pointer_enabled = (options & pointer_option) != 0U;
    config.scroll_enabled = (options & scroll_option) != 0U;
    config.drag_enabled = (options & drag_option) != 0U;
    const auto* record = body + catalogue_start;
    for (auto& binding : std::span{config.bindings}.first(config.binding_count)) {
        if (record[1U] > 1U) {
            return false;
        }
        binding = {.kind = static_cast<system_binding_kind>(record[0U]),
            .touch_dependent = record[1U] == 1U,
            .first = record[2U],
            .count = record[3U]};
        record += record_size;
    }
    for (auto& action : std::span{config.actions}.first(config.action_count)) {
        const auto action_kind = get<std::uint16_t>(record, 0U);
        if (action_kind > static_cast<std::uint16_t>(system_action_kind::wheel)) {
            return false;
        }
        action = {.kind = static_cast<system_action_kind>(action_kind),
            .value = get<std::uint16_t>(record, 2U)};
        record += record_size;
    }
    if (!inspect(config).has_value()) {
        return false;
    }
    output = value;
    return true;
}

bool ready_matches_hello(const handshake& hello, const handshake& ready) noexcept {
    const auto& expected = hello.configuration;
    const auto& installed = ready.configuration;
    return hello.type == kind::hello && ready.type == kind::ready && hello.nonce == ready.nonce &&
           expected.pointer_enabled == installed.pointer_enabled &&
           expected.scroll_enabled == installed.scroll_enabled &&
           expected.drag_enabled == installed.drag_enabled && inspect(expected).has_value() &&
           inspect(installed).has_value() &&
           std::ranges::equal(std::span{expected.bindings}.first(expected.binding_count),
               std::span{installed.bindings}.first(installed.binding_count)) &&
           std::ranges::equal(std::span{expected.actions}.first(expected.action_count),
               std::span{installed.actions}.first(installed.action_count));
}

} // namespace inputnext::system_input::wire
