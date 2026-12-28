#pragma once

#include <GameInput.h>

#include "gameinput/input_profile.hpp"
#include "gameinput/input_qualification.hpp"
#include "gameinput/native/windows_input_profile.hpp"
#include <inputnext/device_metadata.hpp>

#include <array>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string_view>

namespace inputnext::input_qualification::diagnostic {

class gyroscope_capture final {
public:
    [[nodiscard]] bool select_usb_device(GameInput::v4::IGameInputDevice& device,
        const metadata_field<gameinput_detail::input_version>& runtime_version,
        std::string_view pnp_path);

    [[nodiscard]] const gameinput_detail::native_input_profile& profile() const noexcept {
        return description_.profile;
    }

    void poll(GameInput::v4::IGameInput& input, GameInput::v4::IGameInputDevice& device) noexcept;
    void write_json(std::ostream& output) const;

private:
    struct release_reading final {
        void operator()(GameInput::v4::IGameInputReading* reading) const noexcept;
    };

    std::unique_ptr<GameInput::v4::IGameInputReading, release_reading> last_reading_;
    gameinput_detail::windows_input_description description_{};
    std::optional<std::uint32_t> last_poll_hresult_;
    std::array<float, 3U> minimum_{};
    std::array<float, 3U> maximum_{};
    std::array<float, 3U> latest_{};
    std::uint32_t usb_unconfirmed_{};
    std::uint32_t polls_{};
    std::uint32_t reading_not_found_{};
    std::uint32_t poll_errors_{};
    std::uint32_t sensor_states_{};
    std::uint32_t sensor_state_errors_{};
    std::uint32_t finite_samples_{};
    std::uint32_t nonfinite_samples_{};
};

} // namespace inputnext::input_qualification::diagnostic
