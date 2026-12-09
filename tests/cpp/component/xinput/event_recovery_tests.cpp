#include "event_test_helpers.hpp"
#include "support/xinput/event_fixture.hpp"
#include "support/xinput/service_test_access.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>
#include <inputnext/xinput.hpp>
#include <inputnext/xinput_types.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace inputnext;
using namespace inputnext::xinput_test_support;

TEST_CASE("history gap returns a cancellation for a delivered key whose queued up was lost",
    "[component][xinput][events][recovery]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 131U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{131U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    XINPUT_KEYSTROKE output{};
    REQUIRE(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
            ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);

    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{131U},
            3U,
            {{{}, 300U}},
            {},
            300U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    auto recovery = initial_batch(connection.connection.target, 132U, {}, 400U);
    recovery.reset = history_reset::history_gap;
    fixture.events.enqueue(occupant.user_index, recovery);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    output = {};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYUP);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_EMPTY);
}

TEST_CASE("successive history gaps cancel and restore a key through the service",
    "[component][xinput][events][recovery]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 135U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{135U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    XINPUT_KEYSTROKE output{};
    REQUIRE(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
            ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);

    auto released = initial_batch(connection.connection.target, 136U, {}, 300U);
    released.reset = history_reset::history_gap;
    fixture.events.enqueue(occupant.user_index, released);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    auto held = initial_batch(connection.connection.target,
        137U,
        with_buttons(static_cast<button_mask>(gamepad_button::south)),
        400U);
    held.reset = history_reset::history_gap;
    fixture.events.enqueue(occupant.user_index, held);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    output = {};
    REQUIRE(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
            ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYUP);
    output = {};
    REQUIRE(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
            ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_EMPTY);
}

TEST_CASE("reader and open failures preserve delivered keys until a valid recovery baseline",
    "[component][xinput][events][recovery]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 133U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{133U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    XINPUT_KEYSTROKE output{};
    REQUIRE(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
            ERROR_SUCCESS);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);

    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{133U},
            3U,
            {{{}, 300U}},
            history_failure{.code = history_error::provider_failure}));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    CHECK_FALSE(fixture.events.is_open(occupant.user_index));

    fixture.events.fail_next_open(history_failure{.code = history_error::provider_failure});
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    auto recovery = initial_batch(connection.connection.target, 134U, {}, 400U);
    recovery.reset = history_reset::history_gap;
    fixture.events.enqueue(occupant.user_index, recovery);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    output = {};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYUP);
}

TEST_CASE("full assignment teardown forgets delivered keys before the next baseline",
    "[component][xinput][events][recovery][lifecycle]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto occupant = fixture.assign(first);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(first.connection.target, 141U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.events.enqueue(occupant.user_index,
        history_events(first.connection.target,
            event_stream_id{141U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    XINPUT_KEYSTROKE output{};
    REQUIRE(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
            ERROR_SUCCESS);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);
    REQUIRE(fixture.service.unassign(occupant).has_value());

    const auto replacement = fixture.assign(second);
    fixture.events.enqueue(replacement.user_index,
        initial_batch(second.connection.target, 142U, {}, 300U));
    fixture.service.pump_events(replacement.user_index, fixture.focus_state.now());
    output = {};
    CHECK(
        fixture.service.get_keystroke(xinput::flavor::v1_4, replacement.user_index, 0U, &output) ==
        ERROR_EMPTY);
}

TEST_CASE("qualified batches cut positive failure prefixes and preserve zero-prefix busy progress",
    "[component][xinput][events][recovery]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 51U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{51U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            history_failure{.code = history_error::provider_failure}));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    XINPUT_KEYSTROKE output{};
    output.HidCode = 0x5AU;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_EMPTY);
    CHECK(output.HidCode == 0x5AU);
    CHECK_FALSE(fixture.events.is_open(occupant.user_index));

    const auto recovery = initial_batch(connection.connection.target, 52U, {}, 300U);
    fixture.events.enqueue(occupant.user_index, recovery);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{52U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::east)), 400U}},
            {},
            400U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{52U},
            3U,
            {},
            history_failure{.code = history_error::busy}));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    output = {};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5801U);
    CHECK(output.Flags == XINPUT_KEYSTROKE_KEYDOWN);
}

TEST_CASE("tracker overflow cannot expose a partial event prefix",
    "[component][xinput][events][recovery]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 61U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    const auto full =
        gamepad_state{.buttons = 0x3FFFU, .left_trigger = 1.0F, .right_trigger = 1.0F};
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{61U},
            2U,
            {{full, 100U}, {{}, 200U}, {full, 300U}, {{}, 400U}, {full, 500U}}));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());

    XINPUT_KEYSTROKE output{};
    output.HidCode = 0x1EU;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_EMPTY);
    CHECK(output.HidCode == 0x1EU);
}

TEST_CASE("failed close retains the old handle and prevents replacement",
    "[component][xinput][events][recovery]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto replacement = fixture.devices.add();
    const auto original_assignment = fixture.assign(first);
    fixture.events.enqueue(original_assignment.user_index,
        initial_batch(first.connection.target, 121U, {}, 100U));
    fixture.service.pump_events(original_assignment.user_index, fixture.focus_state.now());
    const auto original_reader =
        xinput::detail::service_test_access::event_reader(fixture.service, 0U);
    REQUIRE(original_reader.has_value());

    fixture.events.fail_close_attempts(2U);
    REQUIRE(fixture.service.unassign(original_assignment).has_value());
    CHECK(
        xinput::detail::service_test_access::event_reader(fixture.service, 0U) == original_reader);
    const auto replacement_assignment = fixture.assign(replacement);
    fixture.events.enqueue(replacement_assignment.user_index,
        initial_batch(replacement.connection.target, 122U, {}, 200U));
    fixture.service.pump_events(replacement_assignment.user_index, fixture.focus_state.now());
    CHECK(fixture.events.open_calls() == 1U);
    CHECK(fixture.events.last_closed() == original_reader);
    CHECK_FALSE(fixture.events.is_open(0U));

    fixture.service.pump_events(replacement_assignment.user_index, fixture.focus_state.now());
    CHECK(fixture.events.open_calls() == 2U);
    CHECK(fixture.events.is_open(0U));
}
