#include "gameinput/native/pnp_path.hpp"

#include <inputnext/device_metadata.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace {

using namespace inputnext::gameinput_detail;

class scripted_pnp_device final {
public:
    explicit scripted_pnp_device(std::string bytes, bool terminate = true)
        : bytes_(std::move(bytes)),
          terminate_(terminate) {}

    [[nodiscard]] std::uint32_t GetPnpPath(std::uint32_t capacity, char* buffer) {
        ++calls;
        if (capacity == 0U) {
            return reported_size;
        }
        if (buffer == nullptr) {
            return 0U;
        }
        const auto count =
            static_cast<std::uint32_t>(std::min<std::size_t>(bytes_.size(), capacity));
        std::copy_n(bytes_.data(), count, buffer);
        if (terminate_ && count < capacity) {
            buffer[count] = '\0';
        }
        return returned_size;
    }

    std::uint32_t reported_size{};
    std::uint32_t returned_size{};
    std::uint32_t calls{};

private:
    std::string bytes_;
    bool terminate_{};
};

TEST_CASE("gameinput.native.checked_pnp_path_keeps_long_complete_values",
    "[unit][gameinput][native][metadata]") {
    const std::string expected(8'192U, 'p');
    scripted_pnp_device device{expected};
    device.reported_size = static_cast<std::uint32_t>(expected.size() + 1U);
    device.returned_size = device.reported_size;

    const auto path = read_checked_pnp_path(device);

    REQUIRE(path.has_value());
    CHECK(path.value == expected);
    CHECK(device.calls == 2U);
}

TEST_CASE("gameinput.native.checked_pnp_path_rejects_missing_terminator",
    "[unit][gameinput][native][metadata]") {
    scripted_pnp_device device{"abc", false};
    device.reported_size = 5U;
    device.returned_size = 5U;

    const auto path = read_checked_pnp_path(device);

    CHECK(path.availability == inputnext::metadata_availability::capacity_exceeded);
    CHECK(device.calls == 2U);
}

TEST_CASE("gameinput.native.checked_pnp_path_rejects_invalid_sizes",
    "[unit][gameinput][native][metadata]") {
    scripted_pnp_device device{"abc"};
    SECTION("unavailable") {
        CHECK(read_checked_pnp_path(device).availability ==
              inputnext::metadata_availability::unavailable);
        CHECK(device.calls == 1U);
    }
    SECTION("over the byte limit before allocation") {
        device.reported_size = static_cast<std::uint32_t>(inputnext::max_pnp_path_utf8_bytes) + 2U;
        CHECK(read_checked_pnp_path(device).availability ==
              inputnext::metadata_availability::capacity_exceeded);
        CHECK(device.calls == 1U);
    }
    SECTION("path grew after the size query") {
        device.reported_size = 4U;
        device.returned_size = 5U;
        CHECK(read_checked_pnp_path(device).availability ==
              inputnext::metadata_availability::unavailable);
        CHECK(device.calls == 2U);
    }
}

} // namespace
