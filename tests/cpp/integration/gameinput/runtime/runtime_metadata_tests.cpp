#include "runtime_metadata_test_support.hpp"
#include "runtime_test_support.hpp"

#include "gameinput/core/publication_source.hpp"
#include "gameinput/native/native_gameinput.hpp"
#include "gameinput/runtime/factory.hpp"
#include <inputnext/device_metadata.hpp>
#include <inputnext/gameinput_runtime.hpp>
#include <inputnext/gamepad_state.hpp>
#include <inputnext/source_lifetime.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>

namespace {

using namespace inputnext;
using namespace inputnext::gameinput_detail;
using namespace inputnext::gameinput_test_support;

TEST_CASE("gameinput.runtime.event_during_initial_facts_fetch_remains_pending",
    "[gameinput][runtime][concurrency][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.native->block_next_facts();
    fixture.connect(device);
    std::jthread maintenance;
    scoped_facts_release facts_release{*fixture.native};
    maintenance = std::jthread([&] { fixture.runtime->maintain(fixture.now); });
    const bool facts_entered = fixture.native->wait_for_blocked_facts();
    REQUIRE(facts_entered);

    fixture.native->update_facts(runtime_fixture::native_facts(u"initial-event-endpoint"));
    fixture.native->emit(device, native_device_event::haptic_info_updated);
    facts_release.release();
    maintenance.join();

    const auto target = fixture.connection().target;
    const auto stale = fixture.runtime->query_metadata(target);
    REQUIRE_FALSE(stale.has_value());
    CHECK(stale.error() == metadata_error::stale);

    fixture.maintain();
    const auto refreshed = fixture.runtime->query_metadata(target);
    REQUIRE(refreshed.has_value());
    CHECK(refreshed->native.haptic_endpoint_id.value == u"initial-event-endpoint");
}

TEST_CASE("gameinput.runtime.metadata_event_invalidates_inflight_query",
    "[gameinput][runtime][concurrency][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.connect(device);
    fixture.maintain();
    const auto target = fixture.connection().target;

    fixture.metadata->block_next_queries(1U);
    metadata_result<metadata_snapshot> old_query = std::unexpected(metadata_error::closed);
    std::jthread query;
    scoped_query_release query_release{*fixture.metadata, 1U};
    query = std::jthread([&] { old_query = fixture.runtime->query_metadata(target); });
    const bool query_entered = fixture.metadata->wait_for_blocked(1U);
    REQUIRE(query_entered);

    fixture.native->update_facts(runtime_fixture::native_facts(u"new-endpoint"));
    fixture.native->emit(device, native_device_event::haptic_info_updated);
    query_release.release();
    query.join();

    REQUIRE_FALSE(old_query.has_value());
    CHECK(old_query.error() == metadata_error::stale);
    fixture.maintain();
    const auto refreshed = fixture.runtime->query_metadata(target);
    REQUIRE(refreshed.has_value());
    CHECK(refreshed->native.haptic_endpoint_id.value == u"new-endpoint");
}

TEST_CASE("gameinput.runtime.event_during_refresh_does_not_acknowledge_stale_facts",
    "[gameinput][runtime][concurrency][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.connect(device);
    fixture.maintain();
    const auto target = fixture.connection().target;

    fixture.native->update_facts(runtime_fixture::native_facts(u"first-refresh"));
    fixture.native->emit(device, native_device_event::haptic_info_updated);
    fixture.native->block_next_facts();
    std::jthread maintenance;
    scoped_facts_release facts_release{*fixture.native};
    maintenance = std::jthread([&] { fixture.runtime->maintain(fixture.now); });
    const bool facts_entered = fixture.native->wait_for_blocked_facts();
    REQUIRE(facts_entered);

    fixture.native->update_facts(runtime_fixture::native_facts(u"second-refresh"));
    fixture.native->emit(device, native_device_event::haptic_info_updated);
    facts_release.release();
    maintenance.join();

    const auto pending = fixture.runtime->query_metadata(target);
    REQUIRE_FALSE(pending.has_value());
    CHECK(pending.error() == metadata_error::stale);

    fixture.runtime->maintain(fixture.now + std::chrono::milliseconds{4});
    const auto refreshed = fixture.runtime->query_metadata(target);
    REQUIRE(refreshed.has_value());
    CHECK(refreshed->native.haptic_endpoint_id.value == u"second-refresh");
}

TEST_CASE("gameinput.runtime.haptic_metadata_moves_from_not_present_to_available",
    "[gameinput][runtime][metadata][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    auto initial_facts = runtime_fixture::native_facts(u"");
    initial_facts.haptic_endpoint_id =
        metadata_field<std::u16string>{.availability = metadata_availability::not_present};
    fixture.native->update_facts(std::move(initial_facts));
    fixture.connect(device);
    fixture.maintain();

    const auto target = fixture.connection().target;
    const auto absent = fixture.runtime->query_metadata(target);
    REQUIRE(absent.has_value());
    CHECK(absent->native.haptic_endpoint_id.availability == metadata_availability::not_present);

    fixture.native->update_facts(runtime_fixture::native_facts(u"available-endpoint"));
    fixture.native->emit(device, native_device_event::haptic_info_updated);
    fixture.maintain();
    const auto available = fixture.runtime->query_metadata(target);
    REQUIRE(available.has_value());
    CHECK(available->native.haptic_endpoint_id.availability == metadata_availability::available);
    CHECK(available->native.haptic_endpoint_id.value == u"available-endpoint");
}

TEST_CASE("gameinput.runtime.transient_facts_failure_preserves_metadata_and_retries_after_backoff",
    "[gameinput][runtime][metadata][failure][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.connect(device);
    fixture.maintain();
    const auto target = fixture.connection().target;
    REQUIRE(fixture.runtime->query_metadata(target).has_value());

    fixture.native->update_facts(runtime_fixture::native_facts(u"retried-endpoint"));
    fixture.native->fail_next_facts(1U);
    fixture.native->emit(device, native_device_event::haptic_info_updated);
    const auto initial_facts_calls = fixture.native->facts_calls;
    const auto first_refresh = fixture.now;
    fixture.maintain();
    CHECK(fixture.native->facts_calls == initial_facts_calls + 1U);

    const auto stale = fixture.runtime->query_metadata(target);
    REQUIRE_FALSE(stale.has_value());
    CHECK(stale.error() == metadata_error::stale);

    fixture.runtime->maintain(first_refresh + std::chrono::milliseconds{500});
    CHECK(fixture.native->facts_calls == initial_facts_calls + 1U);
    const auto still_stale = fixture.runtime->query_metadata(target);
    REQUIRE_FALSE(still_stale.has_value());
    CHECK(still_stale.error() == metadata_error::stale);

    fixture.runtime->maintain(first_refresh + std::chrono::seconds{1});
    CHECK(fixture.native->facts_calls == initial_facts_calls + 2U);
    const auto refreshed = fixture.runtime->query_metadata(target);
    REQUIRE(refreshed.has_value());
    CHECK(refreshed->native.haptic_endpoint_id.value == u"retried-endpoint");
}

TEST_CASE("gameinput.runtime.facts_generation_exhaustion_does_not_stop_input",
    "[gameinput][runtime][metadata][capacity][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.connect(device);
    fixture.maintain();
    const auto connection = fixture.connection();

    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    REQUIRE(runtime_factory::seed_facts_generation(*fixture.runtime,
        connection.target,
        facts_generation_seed{.requested = maximum, .installed = maximum}));
    fixture.native->emit(device, native_device_event::haptic_info_updated);

    const auto exhausted = fixture.runtime->query_metadata(connection.target);
    REQUIRE_FALSE(exhausted.has_value());
    CHECK(exhausted.error() == metadata_error::resource_exhausted);

    fixture.native->publish(device, pad_parts(test_pad(0U, 0.7F), 800U, 8000U));
    const auto reading = connection.reader.read();
    REQUIRE(reading.has_value());
    CHECK(reading->sample.state.left_stick.x == 0.7F);
    CHECK(fixture.connection().health == connection_health::callback_driven);
}

TEST_CASE("gameinput.runtime.reconnect_during_facts_fetch_starts_new_incarnation",
    "[gameinput][runtime][lifecycle][concurrency][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.connect(device);
    fixture.maintain();
    const auto old_target = fixture.connection().target;

    fixture.native->update_facts(runtime_fixture::native_facts(u"old-refresh"));
    fixture.native->emit(device, native_device_event::haptic_info_updated);
    fixture.native->block_next_facts();
    std::jthread maintenance;
    scoped_facts_release facts_release{*fixture.native};
    maintenance = std::jthread([&] { fixture.runtime->maintain(fixture.now); });
    REQUIRE(fixture.native->wait_for_blocked_facts());

    fixture.native->emit(device, native_device_event::disconnected);
    fixture.native->update_facts(runtime_fixture::native_facts(u"new-incarnation"));
    fixture.native->emit(device, native_device_event::connected);
    facts_release.release();
    maintenance.join();

    const auto old_metadata = fixture.runtime->query_metadata(old_target);
    REQUIRE_FALSE(old_metadata.has_value());
    CHECK(old_metadata.error() == metadata_error::not_connected);

    fixture.maintain();
    REQUIRE(fixture.connection_count() == 1U);
    const auto current = fixture.connection();
    CHECK(current.target != old_target);
    fixture.maintain();
    const auto metadata = fixture.runtime->query_metadata(current.target);
    REQUIRE(metadata.has_value());
    CHECK(metadata->native.haptic_endpoint_id.value == u"new-incarnation");
}

TEST_CASE("gameinput.runtime.stop_waits_for_four_metadata_leases",
    "[gameinput][runtime][concurrency][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.connect(device);
    fixture.maintain();
    const auto target = fixture.connection().target;

    constexpr std::size_t admitted_queries = 4U;
    fixture.metadata->block_next_queries(admitted_queries);
    std::array<metadata_result<metadata_snapshot>, admitted_queries> results{
        std::unexpected(metadata_error::closed),
        std::unexpected(metadata_error::closed),
        std::unexpected(metadata_error::closed),
        std::unexpected(metadata_error::closed)};
    std::array<std::jthread, admitted_queries> queries{};
    scoped_query_release query_release{*fixture.metadata, admitted_queries};
    for (std::size_t index = 0U; index < queries.size(); ++index) {
        queries[index] =
            std::jthread([&, index] { results[index] = fixture.runtime->query_metadata(target); });
    }

    const bool all_entered = fixture.metadata->wait_for_blocked(admitted_queries);
    REQUIRE(all_entered);

    const auto excess = fixture.runtime->query_metadata(target);
    REQUIRE_FALSE(excess.has_value());
    CHECK(excess.error() == metadata_error::busy);

    const auto stopped = fixture.runtime->stop(fixture.now);
    CHECK(!stopped.drained);
    CHECK(stopped.active_metadata_queries == admitted_queries);

    query_release.release();
    for (auto& thread : queries) {
        thread.join();
    }
    for (const auto& result : results) {
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == metadata_error::stale);
    }

    const auto drained = fixture.runtime->stop(fixture.now + std::chrono::milliseconds{4});
    CHECK(drained.drained);
    CHECK(drained.active_metadata_queries == 0U);
}

TEST_CASE("gameinput.runtime.registry_replacement_invalidates_inflight_query",
    "[gameinput][runtime][concurrency][integration]") {
    runtime_fixture fixture;
    REQUIRE(fixture.start().has_value());
    const auto device = handle(fixture.device_memory[0U]);
    fixture.connect(device);
    fixture.maintain();
    const auto target = fixture.connection().target;

    fixture.metadata->block_next_queries(1U);
    metadata_result<metadata_snapshot> old_query = std::unexpected(metadata_error::closed);
    std::jthread query;
    scoped_query_release query_release{*fixture.metadata, 1U};
    query = std::jthread([&] { old_query = fixture.runtime->query_metadata(target); });
    REQUIRE(fixture.metadata->wait_for_blocked(1U));

    auto replacement_candidate = std::make_unique<publication_source>();
    std::unique_ptr<source_lifetime> replacement_owner{std::move(replacement_candidate)};
    auto replacement = fixture.registry.replace(target, replacement_owner);
    REQUIRE(replacement.has_value());
    CHECK(replacement->target != target);

    query_release.release();
    query.join();
    REQUIRE_FALSE(old_query.has_value());
    CHECK(old_query.error() == metadata_error::stale);

    fixture.native->emit(device, native_device_event::disconnected);
    fixture.maintain();
    CHECK(fixture.registry.live_count() == 1U);
}

} // namespace
