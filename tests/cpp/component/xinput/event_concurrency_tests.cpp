#include "event_test_helpers.hpp"
#include "support/xinput/controlled_event_source.hpp"
#include "support/xinput/event_fixture.hpp"
#include "support/xinput/service_test_access.hpp"
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>
#include <inputnext/xinput.hpp>
#include <inputnext/xinput_types.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <future>
#include <thread>

using namespace inputnext;
using namespace inputnext::xinput_test_support;

TEST_CASE("blocked history read cannot commit through an expired captured focus lease",
    "[component][xinput][events][focus][concurrency]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 91U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{91U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));

    fixture.events.block_next_read();
    std::jthread pump(
        [&] { fixture.service.pump_events(occupant.user_index, fixture.focus_state.now()); });
    const release_event_source_on_exit release{fixture.events};
    REQUIRE(fixture.events.wait_for_read(std::chrono::seconds{2}));

    const auto before_refresh = fixture.focus_state.published().completed_observations;
    fixture.focus_state.advance(std::chrono::milliseconds{200});
    fixture.focus_state.wait_for_refresh_after(before_refresh);
    fixture.focus_state.advance(std::chrono::milliseconds{60});
    fixture.events.release_read();
    pump.join();

    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    XINPUT_KEYSTROKE output{};
    output.HidCode = 0xFEU;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_EMPTY);
    CHECK(output.HidCode == 0xFEU);
    CHECK(fixture.events.close_calls() == 1U);
    CHECK(fixture.events.open_calls() == 2U);
    CHECK(fixture.events.is_open(occupant.user_index));
}

TEST_CASE("disable then enable revokes an event read already in flight",
    "[component][xinput][events][concurrency]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 96U, {}, 100U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{96U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));

    fixture.events.block_next_read();
    std::jthread pump(
        [&] { fixture.service.pump_events(occupant.user_index, fixture.focus_state.now()); });
    const release_event_source_on_exit release{fixture.events};
    REQUIRE(fixture.events.wait_for_read(std::chrono::seconds{2}));
    fixture.service.enable(FALSE);
    fixture.service.enable(TRUE);
    fixture.events.release_read();
    pump.join();

    XINPUT_KEYSTROKE output{};
    output.HidCode = 0x0DU;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
          ERROR_EMPTY);
    CHECK(output.HidCode == 0x0DU);
}

TEST_CASE("stale blocked open closes without reading or revoking a fresh Guide ticket",
    "[component][xinput][events][guide][concurrency]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 97U, {}, 100U));

    fixture.events.block_next_open();
    std::jthread opener(
        [&] { fixture.service.pump_events(occupant.user_index, fixture.focus_state.now()); });
    const release_event_source_on_exit release{fixture.events};
    REQUIRE(fixture.events.wait_for_open(std::chrono::seconds{2}));

    fixture.service.enable(FALSE);
    fixture.service.enable(TRUE);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    const auto ticket = fixture.service.begin_guide_wait(occupant.user_index);
    REQUIRE(ticket.has_value());
    CHECK(fixture.events.open_calls() == 1U);

    fixture.events.release_open();
    opener.join();

    CHECK(fixture.events.read_calls() == 0U);
    CHECK(fixture.events.close_calls() == 1U);
    CHECK_FALSE(fixture.events.is_open(occupant.user_index));
    CHECK(xinput::detail::service_test_access::guide_wait_pending(fixture.service,
        occupant.user_index));

    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    CHECK(fixture.events.open_calls() == 2U);
    CHECK(fixture.events.read_calls() == 1U);
    CHECK(xinput::detail::service_test_access::guide_wait_pending(fixture.service,
        occupant.user_index));
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{97U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::guide)), 200U}},
            {},
            200U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    CHECK(fixture.service.wait_for_guide_button(*ticket).has_value());
}

TEST_CASE("stale blocked open failure preserves a usable fresh Guide ticket",
    "[component][xinput][events][guide][concurrency]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    fixture.events.enqueue(occupant.user_index,
        initial_batch(connection.connection.target, 98U, {}, 100U));
    fixture.events.fail_next_open(history_failure{.code = history_error::provider_failure});
    fixture.events.block_next_open();

    std::jthread opener(
        [&] { fixture.service.pump_events(occupant.user_index, fixture.focus_state.now()); });
    const release_event_source_on_exit release{fixture.events};
    REQUIRE(fixture.events.wait_for_open(std::chrono::seconds{2}));

    fixture.service.enable(FALSE);
    fixture.service.enable(TRUE);
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    const auto ticket = fixture.service.begin_guide_wait(occupant.user_index);
    REQUIRE(ticket.has_value());
    CHECK(fixture.events.open_calls() == 1U);

    fixture.events.release_open();
    opener.join();

    CHECK(fixture.events.read_calls() == 0U);
    CHECK(fixture.events.close_calls() == 0U);
    CHECK(xinput::detail::service_test_access::guide_wait_pending(fixture.service,
        occupant.user_index));

    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    CHECK(fixture.events.open_calls() == 2U);
    fixture.events.enqueue(occupant.user_index,
        history_events(connection.connection.target,
            event_stream_id{98U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::guide)), 200U}},
            {},
            200U));
    fixture.service.pump_events(occupant.user_index, fixture.focus_state.now());
    CHECK(fixture.service.wait_for_guide_button(*ticket).has_value());
}

TEST_CASE("blocked reader operation does not hold the presentation gate or another position",
    "[component][xinput][events][concurrency]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto first_assignment = fixture.assign(first);
    const auto second_assignment = fixture.assign(second);
    fixture.events.enqueue(first_assignment.user_index,
        initial_batch(first.connection.target, 101U, {}, 100U));
    fixture.events.enqueue(second_assignment.user_index,
        initial_batch(second.connection.target, 102U, {}, 100U));
    fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    fixture.service.pump_events(second_assignment.user_index, fixture.focus_state.now());
    fixture.events.enqueue(first_assignment.user_index,
        history_events(first.connection.target,
            event_stream_id{101U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::south)), 200U}},
            {},
            200U));
    fixture.events.enqueue(second_assignment.user_index,
        history_events(second.connection.target,
            event_stream_id{102U},
            2U,
            {{with_buttons(static_cast<button_mask>(gamepad_button::east)), 200U}},
            {},
            200U));

    fixture.events.block_next_read();
    std::jthread blocked_pump([&] {
        fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    });
    std::future<DWORD> state_result;
    std::future<void> other_pump;
    const release_event_source_on_exit release{fixture.events};
    REQUIRE(fixture.events.wait_for_read(std::chrono::seconds{2}));
    state_result = std::async(std::launch::async, [&] {
        XINPUT_STATE state{};
        return fixture.service.get_state(xinput::flavor::v1_4, first_assignment.user_index, &state);
    });
    other_pump = std::async(std::launch::async, [&] {
        fixture.service.pump_events(second_assignment.user_index, fixture.focus_state.now());
    });
    const bool state_ready =
        state_result.wait_for(std::chrono::seconds{1}) == std::future_status::ready;
    CHECK(state_ready);
    if (state_ready) {
        CHECK(state_result.get() == ERROR_SUCCESS);
    }
    const bool other_ready =
        other_pump.wait_for(std::chrono::seconds{1}) == std::future_status::ready;
    CHECK(other_ready);
    if (other_ready) {
        other_pump.get();
    }
    CHECK(xinput::detail::service_test_access::event_operation_reserved(fixture.service,
        first_assignment.user_index));
    const auto reads_before = fixture.events.read_calls();
    fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    CHECK(fixture.events.read_calls() == reads_before);
    const auto before = fixture.focus_state.published().completed_observations;
    CHECK(wait_until(
        [&] { return fixture.focus_state.published().completed_observations > before; }));

    fixture.events.release_read();
    blocked_pump.join();
    XINPUT_KEYSTROKE output{};
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              second_assignment.user_index,
              0U,
              &output) == ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5801U);
}

TEST_CASE("stale open reservation closes its exact reader before a replacement can open",
    "[component][xinput][events][concurrency]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto replacement = fixture.devices.add();
    const auto original_assignment = fixture.assign(first);
    fixture.events.enqueue(original_assignment.user_index,
        initial_batch(first.connection.target, 111U, {}, 100U));
    fixture.events.block_next_open();
    std::jthread opener([&] {
        fixture.service.pump_events(original_assignment.user_index, fixture.focus_state.now());
    });
    const release_event_source_on_exit release{fixture.events};
    REQUIRE(fixture.events.wait_for_open(std::chrono::seconds{2}));

    REQUIRE(fixture.service.unassign(original_assignment).has_value());
    const auto replacement_assignment = fixture.assign(replacement);
    XINPUT_STATE state{};
    CHECK(fixture.service.get_state(xinput::flavor::v1_4,
              replacement_assignment.user_index,
              &state) == ERROR_SUCCESS);
    fixture.service.pump_events(replacement_assignment.user_index, fixture.focus_state.now());
    CHECK(fixture.events.open_calls() == 1U);

    fixture.events.release_open();
    opener.join();
    const auto closed = fixture.events.last_closed();
    if (!closed.has_value()) {
        FAIL("the stale reader must close before the replacement can open");
    }
    CHECK(closed->target == first.connection.target);
    CHECK_FALSE(fixture.events.is_open(replacement_assignment.user_index));
    fixture.events.enqueue(replacement_assignment.user_index,
        initial_batch(replacement.connection.target, 112U, {}, 200U));
    fixture.service.pump_events(replacement_assignment.user_index, fixture.focus_state.now());
    CHECK(fixture.events.open_calls() == 2U);
}
