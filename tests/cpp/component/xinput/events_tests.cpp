#include "event_test_helpers.hpp"
#include "support/xinput/event_fixture.hpp"
#include "support/xinput/service_test_access.hpp"
#include <inputnext/focus.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/xinput.hpp>
#include <inputnext/xinput_types.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace inputnext;
using namespace inputnext::xinput_test_support;

namespace {

constexpr DWORD any_user = 0x000000FFU;

} // namespace

TEST_CASE(
    "GetKeystroke returns empty for ANY and not-connected for specific slots when disconnected",
    "[component][xinput][events]") {
    event_service_fixture fixture;
    XINPUT_KEYSTROKE output{};
    output.HidCode = 0xFFU;

    CHECK(
        fixture.service.get_keystroke(xinput::flavor::v1_4, any_user, 0U, &output) == ERROR_EMPTY);
    CHECK(
        fixture.service.get_keystroke(xinput::flavor::v1_3, any_user, 0U, &output) == ERROR_EMPTY);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, 0U, 0U, &output) ==
          ERROR_DEVICE_NOT_CONNECTED);
    CHECK(output.HidCode == 0xFFU);
}

TEST_CASE("GetKeystroke validates flavor, position, and output buffer without touching unconnected "
          "slots",
    "[component][xinput][events]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    XINPUT_KEYSTROKE output{};
    output.HidCode = 0xFFU;

    CHECK(fixture.service.get_keystroke(xinput::flavor::v9_1_0, 17U, 0U, nullptr) ==
          ERROR_NOT_SUPPORTED);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, 4U, 0U, nullptr) ==
          ERROR_BAD_ARGUMENTS);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 7U, nullptr) ==
          ERROR_BAD_ARGUMENTS);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, 2U, 0U, &output) ==
          ERROR_DEVICE_NOT_CONNECTED);
    CHECK(output.HidCode == 0xFFU);
}

TEST_CASE("GetKeystroke rotates ANY across positions and preserves outputs when empty",
    "[component][xinput][events]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto first_assignment = fixture.assign(first);
    const auto second_assignment = fixture.assign(second);

    fixture.events.enqueue(first_assignment.user_index,
        initial_batch(first.connection.target, 41U, {}, 100U));
    fixture.events.enqueue(second_assignment.user_index,
        initial_batch(second.connection.target,
            42U,
            with_buttons(static_cast<button_mask>(gamepad_button::guide)),
            100U));
    fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    fixture.service.pump_events(second_assignment.user_index, fixture.focus_state.now());

    const auto first_key = with_buttons(static_cast<button_mask>(gamepad_button::south));
    const auto second_key = with_buttons(static_cast<button_mask>(gamepad_button::east) |
                                         static_cast<button_mask>(gamepad_button::guide));
    fixture.events.enqueue(first_assignment.user_index,
        history_events(first.connection.target,
            event_stream_id{41U},
            2U,
            {{first_key, 200U}},
            {},
            200U));
    fixture.events.enqueue(second_assignment.user_index,
        history_events(second.connection.target,
            event_stream_id{42U},
            2U,
            {{second_key, 200U}},
            {},
            200U));
    fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    fixture.service.pump_events(second_assignment.user_index, fixture.focus_state.now());

    XINPUT_KEYSTROKE output{};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_3, any_user, 0xDEADU, &output) ==
          ERROR_SUCCESS);
    CHECK(output.UserIndex == first_assignment.user_index);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);
    CHECK(output.HidCode == 0U);

    output = {};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, any_user, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.UserIndex == second_assignment.user_index);
    CHECK(output.VirtualKey == 0x5801U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);

    output.HidCode = 0xCDU;
    CHECK(
        fixture.service.get_keystroke(xinput::flavor::v1_4, any_user, 0U, &output) == ERROR_EMPTY);
    CHECK(output.HidCode == 0xCDU);

    fixture.events.enqueue(first_assignment.user_index,
        history_events(first.connection.target,
            event_stream_id{41U},
            3U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::east)), 300U}},
            {},
            300U));
    fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    output = {};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, any_user, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.UserIndex == first_assignment.user_index);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYUP);
}

TEST_CASE("repeat authority follows consumed QPC checkpoints and events win their deadline",
    "[component][xinput][events][repeat]") {
    event_service_fixture fixture;
    const auto held = fixture.devices.add();
    const auto deadline = fixture.devices.add();
    const auto held_assignment = fixture.assign(held);
    const auto deadline_assignment = fixture.assign(deadline);

    const auto held_a = with_buttons(static_cast<button_mask>(gamepad_button::south));
    fixture.events.enqueue(held_assignment.user_index,
        initial_batch(held.connection.target, 71U, held_a, 100U));
    fixture.events.enqueue(deadline_assignment.user_index,
        initial_batch(deadline.connection.target, 72U, held_a, 100U));
    fixture.service.pump_events(held_assignment.user_index, fixture.focus_state.now());
    fixture.service.pump_events(deadline_assignment.user_index, fixture.focus_state.now());

    fixture.events.enqueue(held_assignment.user_index,
        empty_checkpoint(held.connection.target, 71U, 1U, 599U));
    fixture.service.pump_events(held_assignment.user_index, fixture.focus_state.now());
    XINPUT_KEYSTROKE output{};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              held_assignment.user_index,
              0U,
              &output) == ERROR_EMPTY);

    fixture.events.enqueue(held_assignment.user_index,
        empty_checkpoint(held.connection.target, 71U, 1U, 600U));
    const auto reads_before_unpumped_checkpoint = fixture.events.read_calls();
    output.HidCode = 0xA6U;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              held_assignment.user_index,
              0U,
              &output) == ERROR_EMPTY);
    CHECK(output.HidCode == 0xA6U);
    CHECK(fixture.events.read_calls() == reads_before_unpumped_checkpoint);
    fixture.service.pump_events(held_assignment.user_index, fixture.focus_state.now());
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              held_assignment.user_index,
              0U,
              &output) == ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == static_cast<WORD>(XINPUT_KEYSTROKE_KEYDOWN | XINPUT_KEYSTROKE_REPEAT));

    fixture.events.enqueue(deadline_assignment.user_index,
        history_events(deadline.connection.target,
            event_stream_id{72U},
            2U,
            {{{}, 600U}},
            {},
            600U));
    const auto reads_before_unpumped_get = fixture.events.read_calls();
    output.HidCode = 0xA5U;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              deadline_assignment.user_index,
              0U,
              &output) == ERROR_EMPTY);
    CHECK(output.HidCode == 0xA5U);
    CHECK(fixture.events.read_calls() == reads_before_unpumped_get);
    fixture.service.pump_events(deadline_assignment.user_index, fixture.focus_state.now());
    output = {};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              deadline_assignment.user_index,
              0U,
              &output) == ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYUP);
}

TEST_CASE("continuous foreground epoch preserves queued keys beyond the snapshot lease",
    "[component][xinput][events][focus]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 81U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{81U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    const auto completed = fixture.focus_state.published().completed_observations;
    fixture.focus_state.advance(std::chrono::milliseconds{200});
    fixture.focus_state.wait_for_refresh_after(completed);
    fixture.focus_state.advance(std::chrono::milliseconds{60});
    XINPUT_KEYSTROKE output{};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);

    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{81U},
            3U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::east)), 300U}},
            {},
            300U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.focus_state.set(focus::evidence::background);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.focus_state.set(focus::evidence::foreground);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 82U, {}, 400U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    output.HidCode = 0xEFU;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_EMPTY);
    CHECK(output.HidCode == 0xEFU);
}

TEST_CASE("ANY retrieves prepared keys without advancing pending Guide history",
    "[component][xinput][events][guide]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto first_assignment = fixture.assign(first);
    const auto second_assignment = fixture.assign(second);

    fixture.events.enqueue(first_assignment.user_index,
        initial_batch(first.connection.target, 99U, {}, 100U));
    fixture.events.enqueue(second_assignment.user_index,
        initial_batch(second.connection.target, 100U, {}, 100U));
    fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    fixture.service.pump_events(second_assignment.user_index, fixture.focus_state.now());
    fixture.events.enqueue(first_assignment.user_index,
        history_events(first.connection.target,
            event_stream_id{99U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));
    fixture.events.enqueue(second_assignment.user_index,
        history_events(second.connection.target,
            event_stream_id{100U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::east) |
                           static_cast<button_mask>(gamepad_button::guide)),
                200U}},
            {},
            200U));

    const auto ticket = fixture.service.begin_guide_wait(second_assignment.user_index);
    REQUIRE(ticket.has_value());
    const auto opens_before_retrieval = fixture.events.open_calls();
    const auto reads_before_retrieval = fixture.events.read_calls();
    const auto closes_before_retrieval = fixture.events.close_calls();
    XINPUT_KEYSTROKE output{};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              first_assignment.user_index,
              0U,
              &output) == ERROR_EMPTY);
    CHECK(
        fixture.service.get_keystroke(xinput::flavor::v1_4, any_user, 0U, &output) == ERROR_EMPTY);
    CHECK(fixture.events.open_calls() == opens_before_retrieval);
    CHECK(fixture.events.read_calls() == reads_before_retrieval);
    CHECK(fixture.events.close_calls() == closes_before_retrieval);
    CHECK(xinput::detail::service_test_access::guide_wait_pending(fixture.service,
        second_assignment.user_index));

    fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    fixture.service.pump_events(second_assignment.user_index, fixture.focus_state.now());
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              first_assignment.user_index,
              0U,
              &output) == ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, any_user, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5801U);
    const auto cancellation = fixture.service.cancel_guide_wait(*ticket);
    REQUIRE(cancellation.has_value());
    CHECK_FALSE(*cancellation);
    CHECK(fixture.service.wait_for_guide_button(*ticket).has_value());
}
