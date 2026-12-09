#include "event_test_helpers.hpp"

#include "support/xinput/controlled_event_source.hpp"
#include "support/xinput/event_fixture.hpp"
#include <inputnext/device_identity.hpp>
#include <inputnext/focus.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/history.hpp>
#include <inputnext/xinput.hpp>
#include <inputnext/xinput_types.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <future>
#include <utility>

using namespace inputnext;
using namespace inputnext::xinput_test_support;

namespace {

void prepare_key(xinput::service& service,
    controlled_event_source& events,
    DWORD user_index,
    connection_target target,
    std::uint64_t stream,
    button_mask buttons,
    history_time now) {
    events.enqueue(user_index, initial_batch(target, stream, {}, 100U));
    service.pump_events(user_index, now);
    events.enqueue(user_index,
        history_events(target,
            event_stream_id{stream},
            2U,
            {{gamepad_state{.buttons = buttons}, 200U}},
            {},
            200U));
    service.pump_events(user_index, now);
}

using retrieval_result = std::pair<DWORD, XINPUT_KEYSTROKE>;

[[nodiscard]] std::future<retrieval_result> retrieve_async(xinput::service& service,
    DWORD user_index) {
    return std::async(std::launch::async, [&service, user_index] {
        XINPUT_KEYSTROKE output{};
        const auto status = service.get_keystroke(xinput::flavor::v1_4, user_index, 0U, &output);
        return retrieval_result{status, output};
    });
}

[[nodiscard]] bool ready_within(std::future<retrieval_result> const& future) {
    return future.wait_for(std::chrono::seconds{1}) == std::future_status::ready;
}

} // namespace

TEST_CASE("specific and ANY retrieval leave prepared and pending history to explicit maintenance",
    "[component][xinput][events][retrieval]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto first_assignment = fixture.assign(first);
    const auto second_assignment = fixture.assign(second);
    prepare_key(fixture.service,
        fixture.events,
        first_assignment.user_index,
        first.connection.target,
        201U,
        static_cast<button_mask>(gamepad_button::south),
        fixture.focus_state.now());
    prepare_key(fixture.service,
        fixture.events,
        second_assignment.user_index,
        second.connection.target,
        202U,
        static_cast<button_mask>(gamepad_button::east),
        fixture.focus_state.now());

    const auto opens_before = fixture.events.open_calls();
    const auto reads_before = fixture.events.read_calls();
    const auto closes_before = fixture.events.close_calls();
    XINPUT_KEYSTROKE output{};
    output.HidCode = 0xA5U;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              first_assignment.user_index,
              0U,
              &output) == ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5800U);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, 0x000000FFU, 0U, &output) ==
          ERROR_SUCCESS);
    CHECK(output.VirtualKey == 0x5801U);

    output.HidCode = 0x5AU;
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4,
              first_assignment.user_index,
              0U,
              &output) == ERROR_EMPTY);
    CHECK(output.HidCode == 0x5AU);
    CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, 0x000000FFU, 0U, &output) ==
          ERROR_EMPTY);
    CHECK(output.HidCode == 0x5AU);
    CHECK(fixture.events.open_calls() == opens_before);
    CHECK(fixture.events.read_calls() == reads_before);
    CHECK(fixture.events.close_calls() == closes_before);
}

TEST_CASE("prepared retrieval rejects stale qualification without provider work",
    "[component][xinput][events][retrieval][lifecycle]") {
    event_service_fixture fixture;
    const auto connection = fixture.devices.add();
    const auto replacement = fixture.devices.add();
    const auto occupant = fixture.assign(connection);
    prepare_key(fixture.service,
        fixture.events,
        occupant.user_index,
        connection.connection.target,
        205U,
        static_cast<button_mask>(gamepad_button::south),
        fixture.focus_state.now());

    const auto verify_retrieval = [&](const DWORD expected_specific_status,
                                      const DWORD expected_any_status) {
        const auto opens_before = fixture.events.open_calls();
        const auto reads_before = fixture.events.read_calls();
        const auto closes_before = fixture.events.close_calls();
        XINPUT_KEYSTROKE output{};
        output.HidCode = 0xC3U;
        CHECK(
            fixture.service.get_keystroke(xinput::flavor::v1_4, occupant.user_index, 0U, &output) ==
            expected_specific_status);
        CHECK(output.HidCode == 0xC3U);
        output.HidCode = 0xC4U;
        CHECK(fixture.service.get_keystroke(xinput::flavor::v1_4, 0x000000FFU, 0U, &output) ==
              expected_any_status);
        CHECK(output.HidCode == 0xC4U);
        CHECK(fixture.events.open_calls() == opens_before);
        CHECK(fixture.events.read_calls() == reads_before);
        CHECK(fixture.events.close_calls() == closes_before);
    };

    SECTION("retirement rejects the prepared specific and ANY result") {
        REQUIRE(fixture.devices.registry().retire(connection.connection.target).has_value());
        CHECK(fixture.service.positions()[occupant.user_index] == occupant);
        verify_retrieval(ERROR_DEVICE_NOT_CONNECTED, ERROR_EMPTY);
    }

    SECTION("reassignment does not expose a previous occupant's prepared key") {
        REQUIRE(fixture.service.unassign(occupant).has_value());
        static_cast<void>(fixture.assign(replacement));
        verify_retrieval(ERROR_EMPTY, ERROR_EMPTY);
    }

    SECTION("focus loss rejects a prepared key") {
        fixture.focus_state.set(focus::evidence::background);
        verify_retrieval(ERROR_EMPTY, ERROR_EMPTY);
    }

    SECTION("expired foreground evidence rejects a prepared key") {
        fixture.focus_state.block_next_observation();
        REQUIRE(fixture.focus_state.wait_for_blocked_observation(std::chrono::seconds{2}));
        fixture.focus_state.advance(std::chrono::milliseconds{251});
        verify_retrieval(ERROR_EMPTY, ERROR_EMPTY);
        fixture.focus_state.release_blocked_observation();
    }

    SECTION("disable then enable rejects a prepared key") {
        fixture.service.enable(FALSE);
        fixture.service.enable(TRUE);
        verify_retrieval(ERROR_EMPTY, ERROR_EMPTY);
    }

    SECTION("close rejects a prepared key") {
        fixture.service.close();
        verify_retrieval(ERROR_DEVICE_NOT_CONNECTED, ERROR_EMPTY);
    }
}

TEST_CASE("prepared retrieval completes while explicit maintenance is blocked opening",
    "[component][xinput][events][retrieval][concurrency]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto first_assignment = fixture.assign(first);
    const auto second_assignment = fixture.assign(second);
    prepare_key(fixture.service,
        fixture.events,
        second_assignment.user_index,
        second.connection.target,
        211U,
        static_cast<button_mask>(gamepad_button::east),
        fixture.focus_state.now());

    fixture.events.block_next_open();
    std::future<void> blocked_pump;
    std::future<retrieval_result> specific;
    std::future<retrieval_result> any;
    const release_event_source_on_exit release{fixture.events};
    blocked_pump = std::async(std::launch::async, [&] {
        fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    });
    REQUIRE(fixture.events.wait_for_open(std::chrono::seconds{2}));

    const auto opens_while_blocked = fixture.events.open_calls();
    const auto reads_while_blocked = fixture.events.read_calls();
    const auto closes_while_blocked = fixture.events.close_calls();
    specific = retrieve_async(fixture.service, first_assignment.user_index);
    any = retrieve_async(fixture.service, 0x000000FFU);
    const bool specific_ready = ready_within(specific);
    CHECK(specific_ready);
    if (specific_ready) {
        CHECK(specific.get().first == ERROR_EMPTY);
    }
    const bool any_ready = ready_within(any);
    CHECK(any_ready);
    if (any_ready) {
        const auto [status, output] = any.get();
        CHECK(status == ERROR_SUCCESS);
        CHECK(output.VirtualKey == 0x5801U);
    }
    CHECK(fixture.events.open_calls() == opens_while_blocked);
    CHECK(fixture.events.read_calls() == reads_while_blocked);
    CHECK(fixture.events.close_calls() == closes_while_blocked);

    fixture.events.release_open();
    CHECK(blocked_pump.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
    if (blocked_pump.wait_for(std::chrono::milliseconds{0}) == std::future_status::ready) {
        blocked_pump.get();
    }
}

TEST_CASE("specific and ANY retrieval complete during a blocked read with prepared keys",
    "[component][xinput][events][retrieval][concurrency]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto first_assignment = fixture.assign(first);
    const auto second_assignment = fixture.assign(second);
    prepare_key(fixture.service,
        fixture.events,
        first_assignment.user_index,
        first.connection.target,
        221U,
        static_cast<button_mask>(gamepad_button::south),
        fixture.focus_state.now());
    prepare_key(fixture.service,
        fixture.events,
        second_assignment.user_index,
        second.connection.target,
        222U,
        static_cast<button_mask>(gamepad_button::east),
        fixture.focus_state.now());
    fixture.events.enqueue(first_assignment.user_index,
        history_events(first.connection.target,
            event_stream_id{221U},
            3U,
            {{gamepad_state{.buttons = static_cast<button_mask>(gamepad_button::east)}, 300U}},
            {},
            300U));

    fixture.events.block_next_read();
    std::future<void> blocked_pump;
    std::future<retrieval_result> specific;
    std::future<retrieval_result> any;
    std::future<retrieval_result> empty;
    const release_event_source_on_exit release{fixture.events};
    blocked_pump = std::async(std::launch::async, [&] {
        fixture.service.pump_events(first_assignment.user_index, fixture.focus_state.now());
    });
    REQUIRE(fixture.events.wait_for_read(std::chrono::seconds{2}));

    const auto opens_while_blocked = fixture.events.open_calls();
    const auto reads_while_blocked = fixture.events.read_calls();
    const auto closes_while_blocked = fixture.events.close_calls();
    specific = retrieve_async(fixture.service, first_assignment.user_index);
    const bool specific_ready = ready_within(specific);
    REQUIRE(specific_ready);
    const auto [specific_status, specific_output] = specific.get();
    CHECK(specific_status == ERROR_SUCCESS);
    CHECK(specific_output.VirtualKey == 0x5800U);

    any = retrieve_async(fixture.service, 0x000000FFU);
    const bool any_ready = ready_within(any);
    REQUIRE(any_ready);
    const auto [any_status, any_output] = any.get();
    CHECK(any_status == ERROR_SUCCESS);
    CHECK(any_output.VirtualKey == 0x5801U);

    empty = retrieve_async(fixture.service, first_assignment.user_index);
    const bool empty_ready = ready_within(empty);
    REQUIRE(empty_ready);
    CHECK(empty.get().first == ERROR_EMPTY);
    CHECK(fixture.events.open_calls() == opens_while_blocked);
    CHECK(fixture.events.read_calls() == reads_while_blocked);
    CHECK(fixture.events.close_calls() == closes_while_blocked);

    fixture.events.release_read();
    CHECK(blocked_pump.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
    if (blocked_pump.wait_for(std::chrono::milliseconds{0}) == std::future_status::ready) {
        blocked_pump.get();
    }
}

TEST_CASE("specific and ANY retrieval complete during a blocked close",
    "[component][xinput][events][retrieval][concurrency]") {
    event_service_fixture fixture;
    const auto first = fixture.devices.add();
    const auto second = fixture.devices.add();
    const auto first_assignment = fixture.assign(first);
    const auto second_assignment = fixture.assign(second);
    prepare_key(fixture.service,
        fixture.events,
        first_assignment.user_index,
        first.connection.target,
        231U,
        static_cast<button_mask>(gamepad_button::south),
        fixture.focus_state.now());
    prepare_key(fixture.service,
        fixture.events,
        second_assignment.user_index,
        second.connection.target,
        232U,
        static_cast<button_mask>(gamepad_button::east),
        fixture.focus_state.now());

    fixture.events.block_next_close();
    std::future<bool> blocked_unassign;
    std::future<retrieval_result> specific;
    std::future<retrieval_result> any;
    const release_event_source_on_exit release{fixture.events};
    blocked_unassign = std::async(std::launch::async,
        [&] { return fixture.service.unassign(first_assignment).has_value(); });
    REQUIRE(fixture.events.wait_for_close(std::chrono::seconds{2}));

    const auto opens_while_blocked = fixture.events.open_calls();
    const auto reads_while_blocked = fixture.events.read_calls();
    const auto closes_while_blocked = fixture.events.close_calls();
    specific = retrieve_async(fixture.service, first_assignment.user_index);
    any = retrieve_async(fixture.service, 0x000000FFU);
    const bool specific_ready = ready_within(specific);
    CHECK(specific_ready);
    if (specific_ready) {
        CHECK(specific.get().first == ERROR_DEVICE_NOT_CONNECTED);
    }
    const bool any_ready = ready_within(any);
    CHECK(any_ready);
    if (any_ready) {
        const auto [status, output] = any.get();
        CHECK(status == ERROR_SUCCESS);
        CHECK(output.VirtualKey == 0x5801U);
    }
    CHECK(fixture.events.open_calls() == opens_while_blocked);
    CHECK(fixture.events.read_calls() == reads_while_blocked);
    CHECK(fixture.events.close_calls() == closes_while_blocked);

    fixture.events.release_close();
    CHECK(blocked_unassign.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
    if (blocked_unassign.wait_for(std::chrono::milliseconds{0}) == std::future_status::ready) {
        CHECK(blocked_unassign.get());
    }
}
