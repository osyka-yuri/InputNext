#pragma once

#include <Windows.h>
#include <Xinput.h>

#include <cstddef>

namespace inputnext::xinput_test {

struct ms_xinput_capabilities_ex final {
    XINPUT_CAPABILITIES Capabilities{};
    WORD VendorId{};
    WORD ProductId{};
    WORD RevisionVersion{};
    DWORD reserved_a4{};
};

static_assert(sizeof(ms_xinput_capabilities_ex) == 32U);
static_assert(alignof(ms_xinput_capabilities_ex) == 4U);
static_assert(offsetof(ms_xinput_capabilities_ex, Capabilities) == 0x00U);
static_assert(offsetof(ms_xinput_capabilities_ex, VendorId) == 0x14U);
static_assert(offsetof(ms_xinput_capabilities_ex, ProductId) == 0x16U);
static_assert(offsetof(ms_xinput_capabilities_ex, RevisionVersion) == 0x18U);
static_assert(offsetof(ms_xinput_capabilities_ex, reserved_a4) == 0x1cU);

} // namespace inputnext::xinput_test
