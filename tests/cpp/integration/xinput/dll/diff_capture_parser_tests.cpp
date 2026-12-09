#include "diff_capture_parser.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>

namespace {

using namespace inputnext::xinput_dll_tests;

} // namespace

TEST_CASE("xinput.dll.differential_capture_parser",
    "[integration][xinput][dll][abi][differential]") {
    const auto valid_case = try_parse_case_value("status:1167,stack:12,state:zeroed,tail:intact");
    REQUIRE(valid_case.has_value());
    CHECK(valid_case->status == 1167U);
    CHECK(valid_case->stack == 12);
    CHECK(valid_case->state == "zeroed");
    CHECK(valid_case->tail == "intact");

    const std::array<std::string_view, 14U> invalid_cases{{
        "",
        "status:0,stack:0,state:na",
        "status:0,stack:0,state:na,tail:na,extra:1",
        "status:0,status:1,stack:0,state:na,tail:na",
        "stack:0,status:0,state:na,tail:na",
        "status:,stack:0,state:na,tail:na",
        "status:0,stack:0,state:na,tail:na,",
        "status:0,,stack:0,state:na,tail:na",
        "status:-1,stack:0,state:na,tail:na",
        "status:0,stack:abc,state:na,tail:na",
        "status:0,stack:0,state:bogus,tail:na",
        "status:0,stack:0,state:na,tail:bogus",
        "status0,stack:0,state:na,tail:na",
        ":0,stack:0,state:na,tail:na",
    }};
    for (const auto invalid_value : invalid_cases) {
        INFO("Malformed case value: '" << invalid_value << "'");
        CHECK(!try_parse_case_value(invalid_value).has_value());
    }

    const auto contract_sample = try_parse_capture_output(
        "arch=x64\n"
        "flavor=9.1.0\n"
        "mode=contract\n"
        "module.present=0\n"
        "ord108_present=0\n"
        "case.get_state.bad_index=status:160,stack:0,state:untouched,tail:intact\n"
        "contract_runtime_loaded=0\n"
        "companion14.present=0\n");
    REQUIRE(contract_sample.has_value());
    CHECK(contract_sample->cases.size() == 1U);

    const auto check_rejected = [](const std::string_view sample) {
        INFO("Malformed capture: " << sample);
        CHECK(!try_parse_capture_output(sample).has_value());
    };
    check_rejected("arch=x64\n");
    check_rejected("arch=arm64\nflavor=1.4\nmode=disconnected\nmodule.present=0\nord108_present=1\n"
                   "runtime.present=0\ncontrolled_runtime_ready=0\nruntime_disconnect_cycled=0\n"
                   "connected_count=4\ndisconnected_slot=none\n"
                   "disconnected_skipped_reason=all_slots_occupied\n");
    check_rejected("arch=x64\narch=x64\nflavor=1.4\n");
    check_rejected("arch=x64\nflavor=1.4\nmode=disconnected\nmodule.present=2\n");
    check_rejected("arch=x64\nflavor=1.4\nmode=disconnected\nmodule.present=1\nmodule.extra=1\n");
    check_rejected(
        "arch=x64\nflavor=1.4\nmode=disconnected\nmodule.present=0\nord108_present=true\n");
    check_rejected(
        "arch=x64\nflavor=1.4\nmode=disconnected\nmodule.present=0\nord108_present=1\n"
        "runtime.present=0\ncontrolled_runtime_ready=0\nruntime_disconnect_cycled=0\n"
        "connected_count=4\ndisconnected_slot=none\ndisconnected_skipped_reason=unexpected\n");
    check_rejected("arch=x64\nflavor=1.4\nmode=disconnected\nmodule.present=0\nord108_present=1\n"
                   "runtime.present=0\ncontrolled_runtime_ready=0\nruntime_disconnect_cycled=0\n"
                   "connected_count=4\ndisconnected_slot=none\n"
                   "disconnected_skipped_reason=all_slots_occupied\ntrailing_garbage\n");
    check_rejected(
        "arch=x64\nflavor=1.4\nmode=contract\nmodule.present=0\nord108_present=1\n"
        "case.a=status:0,stack:0,state:na,tail:na\ncase.a=status:0,stack:0,state:na,tail:na\n"
        "contract_runtime_loaded=0\ncase.enable.true=status:0,stack:0,state:na,tail:na\n");
    check_rejected("arch=x64\nflavor=1.4\nmode=contract\nmodule.present=0\nord108_present=1\n"
                   "case.a=status:0,stack:0,state:bogus,tail:na\ncontract_runtime_loaded=0\n"
                   "case.enable.true=status:0,stack:0,state:na,tail:na\n");

    const auto valid_runtime = inputnext::xinput_dll_tests::try_parse_runtime_abi_output(
        "xinput.v0=null\nxinput.v2=null\nxinput.vmax=null\nxinput.v1=size:64,abi:1\n"
        "effects.v0=null\neffects.vbad=null\neffects.v1=size:24,abi:1\n"
        "core.v0=null\ncore.vbad=null\ncore.v1=size:32,abi:1\n");
    REQUIRE(valid_runtime.has_value());
    CHECK(valid_runtime->xinput_v0 == "null");
    CHECK(valid_runtime->xinput_v1 == "size:64,abi:1");
    CHECK(valid_runtime->effects_v1 == "size:24,abi:1");
    CHECK(valid_runtime->core_v1 == "size:32,abi:1");

    const auto check_runtime_rejected = [](const std::string_view input) {
        INFO("runtime input=" << input);
        CHECK(!inputnext::xinput_dll_tests::try_parse_runtime_abi_output(input).has_value());
    };
    check_runtime_rejected(
        "xinput.v2=null\nxinput.v0=null\nxinput.vmax=null\nxinput.v1=size:64,abi:1\n"
        "effects.v0=null\neffects.vbad=null\neffects.v1=size:24,abi:1\n"
        "core.v0=null\ncore.vbad=null\ncore.v1=size:32,abi:1\n");
    check_runtime_rejected("xinput.v0=\nxinput.v2=null\nxinput.vmax=null\nxinput.v1=size:64,abi:1\n"
                           "effects.v0=null\neffects.vbad=null\neffects.v1=size:24,abi:1\n"
                           "core.v0=null\ncore.vbad=null\ncore.v1=size:32,abi:1\n");
    check_runtime_rejected(
        "xinput.v0=null\nxinput.v2=null\nxinput.vmax=null\nxinput.v1=size:64,abi:1\n"
        "effects.v0=null\neffects.vbad=null\neffects.v1=size:24,abi:1\n"
        "core.v0=null\ncore.vbad=null\n");
    check_runtime_rejected(
        "xinput.v0=null\nxinput.v2=null\nxinput.vmax=null\nxinput.v1=size:64,abi:1\n"
        "effects.v0=null\neffects.vbad=null\neffects.v1=size:24,abi:1\n"
        "core.v0=null\ncore.vbad=null\ncore.v1=size:32,abi:1\nextra=1\n");
}
