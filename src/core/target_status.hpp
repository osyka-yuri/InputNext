#pragma once

#include "service.hpp"
#include <inputnext/error.hpp>

namespace inputnext::core::detail {

[[nodiscard]] status map_registry_error(error failure) noexcept;

} // namespace inputnext::core::detail
