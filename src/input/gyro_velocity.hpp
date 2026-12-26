#pragma once

namespace inputnext::input {

// Angular velocity in radians per second in the controller's coordinate system.
struct gyro_velocity final {
    float x{};
    float y{};
    float z{};
};

} // namespace inputnext::input
