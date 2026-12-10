#include "abi/pe_image.hpp"

#include <Windows.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

#ifdef _WIN64
constexpr WORD test_machine = IMAGE_FILE_MACHINE_AMD64;
constexpr WORD test_optional_magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
using test_optional_header = IMAGE_OPTIONAL_HEADER64;
constexpr DWORD test_slot_size = static_cast<DWORD>(sizeof(IMAGE_THUNK_DATA64));
#else
constexpr WORD test_machine = IMAGE_FILE_MACHINE_I386;
constexpr WORD test_optional_magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
using test_optional_header = IMAGE_OPTIONAL_HEADER32;
constexpr DWORD test_slot_size = static_cast<DWORD>(sizeof(IMAGE_THUNK_DATA32));
#endif

constexpr std::size_t header_size = 0x200U;
constexpr std::size_t section_offset = 0x200U;
constexpr std::size_t section_size = 0x200U;
constexpr DWORD section_rva = 0x1000U;
constexpr DWORD default_image_size = section_rva * 2U;

struct scoped_temp_file final {
    explicit scoped_temp_file(std::filesystem::path file_path) : path(std::move(file_path)) {}

    ~scoped_temp_file() {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }

    scoped_temp_file(const scoped_temp_file&) = delete;
    scoped_temp_file& operator=(const scoped_temp_file&) = delete;
    scoped_temp_file(scoped_temp_file&&) = delete;
    scoped_temp_file& operator=(scoped_temp_file&&) = delete;

    std::filesystem::path path;
};

void write_bytes_at(std::vector<std::uint8_t>& buffer,
    const std::size_t offset,
    const void* const data,
    const std::size_t size) {
    std::memcpy(buffer.data() + offset, data, size);
}

template <typename T>
void write_struct(std::vector<std::uint8_t>& buffer, const std::size_t offset, const T& value) {
    write_bytes_at(buffer, offset, &value, sizeof(T));
}

struct synthetic_pe_options final {
    bool include_ordinary{true};
    bool include_delay{true};
    bool multi_module{false};
    IMAGE_IMPORT_DESCRIPTOR ordinary_terminator{};
    IMAGE_DELAYLOAD_DESCRIPTOR delay_terminator{};
    DWORD ordinary_directory_size{0U};
    DWORD delay_directory_size{0U};
    DWORD ordinary_first_thunk{section_rva + 0x108U};
    DWORD delay_iat_rva{section_rva + 0x168U};
    bool delay_rva_based{true};
};

[[nodiscard]] std::vector<std::uint8_t> build_synthetic_pe(const synthetic_pe_options& options) {
    constexpr std::size_t ordinary_name_offset = 0x320U;
    constexpr std::size_t delay_name_offset = 0x340U;
    constexpr std::size_t secondary_ordinary_name_offset = 0x380U;
    constexpr std::size_t secondary_delay_name_offset = 0x3A0U;
    constexpr DWORD ordinary_name_rva =
        section_rva + static_cast<DWORD>(ordinary_name_offset - section_offset);
    constexpr DWORD delay_name_rva =
        section_rva + static_cast<DWORD>(delay_name_offset - section_offset);
    constexpr DWORD secondary_ordinary_name_rva =
        section_rva + static_cast<DWORD>(secondary_ordinary_name_offset - section_offset);
    constexpr DWORD secondary_delay_name_rva =
        section_rva + static_cast<DWORD>(secondary_delay_name_offset - section_offset);

    std::vector<std::uint8_t> image(section_offset + section_size, 0U);

    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = sizeof(IMAGE_DOS_HEADER);
    write_struct(image, 0U, dos);

    const auto nt_offset = static_cast<std::size_t>(dos.e_lfanew);
    const DWORD nt_signature = IMAGE_NT_SIGNATURE;
    write_struct(image, nt_offset, nt_signature);

    IMAGE_FILE_HEADER file_header{};
    file_header.Machine = test_machine;
    file_header.NumberOfSections = 1U;
    file_header.SizeOfOptionalHeader = sizeof(test_optional_header);
    write_struct(image, nt_offset + sizeof(DWORD), file_header);

    const std::size_t ordinary_entry_count = options.multi_module ? 2U : 1U;
    const std::size_t delay_entry_count = options.multi_module ? 2U : 1U;

    test_optional_header optional{};
    optional.Magic = test_optional_magic;
    optional.ImageBase = 0x10000000U;
    optional.SectionAlignment = section_rva;
    optional.FileAlignment = header_size;
    optional.SizeOfImage = default_image_size;
    optional.SizeOfHeaders = header_size;
    optional.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    if (options.include_ordinary) {
        optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] = {
            .VirtualAddress = section_rva,
            .Size = options.ordinary_directory_size != 0U
                        ? options.ordinary_directory_size
                        : static_cast<DWORD>(
                              (ordinary_entry_count + 1U) * sizeof(IMAGE_IMPORT_DESCRIPTOR)),
        };
    }
    if (options.include_delay) {
        optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT] = {
            .VirtualAddress = section_rva + 0x40U,
            .Size = options.delay_directory_size != 0U
                        ? options.delay_directory_size
                        : static_cast<DWORD>(
                              (delay_entry_count + 1U) * sizeof(IMAGE_DELAYLOAD_DESCRIPTOR)),
        };
    }
    const std::size_t optional_offset = nt_offset + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    write_struct(image, optional_offset, optional);

    IMAGE_SECTION_HEADER rdata{};
    std::memcpy(rdata.Name, ".rdata", 6U);
    rdata.Misc.VirtualSize = static_cast<DWORD>(section_size);
    rdata.VirtualAddress = section_rva;
    rdata.SizeOfRawData = static_cast<DWORD>(section_size);
    rdata.PointerToRawData = static_cast<DWORD>(section_offset);
    write_struct(image, optional_offset + sizeof(test_optional_header), rdata);

    const DWORD delay_base_bias = options.delay_rva_based ? 0U : 0x10000000U;

    if (options.include_ordinary) {
        IMAGE_IMPORT_DESCRIPTOR ordinary{};
        ordinary.OriginalFirstThunk = section_rva + 0x100U;
        ordinary.Name = options.multi_module ? secondary_ordinary_name_rva : ordinary_name_rva;
        ordinary.FirstThunk = options.ordinary_first_thunk;
        write_struct(image, section_offset, ordinary);

        std::size_t terminator_index = 1U;
        if (options.multi_module) {
            IMAGE_IMPORT_DESCRIPTOR second_ordinary{};
            second_ordinary.OriginalFirstThunk = section_rva + 0x110U;
            second_ordinary.Name = ordinary_name_rva;
            second_ordinary.FirstThunk = section_rva + 0x118U;
            write_struct(image, section_offset + sizeof(IMAGE_IMPORT_DESCRIPTOR), second_ordinary);
            terminator_index = 2U;
        }
        write_struct(image,
            section_offset + (terminator_index * sizeof(IMAGE_IMPORT_DESCRIPTOR)),
            options.ordinary_terminator);
    }

    if (options.include_delay) {
        IMAGE_DELAYLOAD_DESCRIPTOR delay{};
        delay.Attributes.AllAttributes = options.delay_rva_based ? 1U : 0U;
        delay.DllNameRVA =
            delay_base_bias + (options.multi_module ? secondary_delay_name_rva : delay_name_rva);
        delay.ModuleHandleRVA = delay_base_bias + section_rva + 0x160U;
        delay.ImportAddressTableRVA = delay_base_bias + options.delay_iat_rva;
        delay.ImportNameTableRVA = delay_base_bias + section_rva + 0x170U;
        write_struct(image, section_offset + 0x40U, delay);

        std::size_t terminator_index = 1U;
        if (options.multi_module) {
            IMAGE_DELAYLOAD_DESCRIPTOR second_delay{};
            second_delay.Attributes.AllAttributes = options.delay_rva_based ? 1U : 0U;
            second_delay.DllNameRVA = delay_base_bias + delay_name_rva;
            second_delay.ModuleHandleRVA = delay_base_bias + section_rva + 0x1C0U;
            second_delay.ImportAddressTableRVA = delay_base_bias + section_rva + 0x1C8U;
            second_delay.ImportNameTableRVA = delay_base_bias + section_rva + 0x1D0U;
            write_struct(image,
                section_offset + 0x40U + sizeof(IMAGE_DELAYLOAD_DESCRIPTOR),
                second_delay);
            terminator_index = 2U;
        }
        write_struct(image,
            section_offset + 0x40U + (terminator_index * sizeof(IMAGE_DELAYLOAD_DESCRIPTOR)),
            options.delay_terminator);
    }

    constexpr std::string_view ordinary_name = "dinput8.dll";
    constexpr std::string_view delay_name = "delay_probe_dinput8.dll";
    constexpr std::string_view secondary_ordinary_name = "kernel32.dll";
    constexpr std::string_view secondary_delay_name = "advapi32.dll";
    write_bytes_at(image, ordinary_name_offset, ordinary_name.data(), ordinary_name.size() + 1U);
    write_bytes_at(image, delay_name_offset, delay_name.data(), delay_name.size() + 1U);
    write_bytes_at(image,
        secondary_ordinary_name_offset,
        secondary_ordinary_name.data(),
        secondary_ordinary_name.size() + 1U);
    write_bytes_at(image,
        secondary_delay_name_offset,
        secondary_delay_name.data(),
        secondary_delay_name.size() + 1U);
    return image;
}

void overwrite_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream output(path, std::ios_base::binary);
    REQUIRE(output.good());
    output.write(reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    REQUIRE(output.good());
}

} // namespace

TEST_CASE("abi.pe_image.reads_ordinary_and_delay_imports_and_validates_bounds",
    "[unit][runtime][abi]") {
    const auto temp_dir = std::filesystem::temp_directory_path();
    const scoped_temp_file image_file{
        temp_dir / ("inputnext_pe_image_test_" + std::to_string(GetCurrentProcessId()) + "_" +
                       std::to_string(GetCurrentThreadId()) + ".dll")};

    const synthetic_pe_options valid{};
    overwrite_file(image_file.path, build_synthetic_pe(valid));
    inputnext::test::abi::pe_import_snapshot snapshot{};
    const auto rva_error = inputnext::test::abi::read_pe_imports(image_file.path, snapshot);
    INFO(rva_error);
    REQUIRE(rva_error.empty());
    CHECK(snapshot.imports == std::vector<std::string>{"dinput8.dll"});
    CHECK(snapshot.delay_imports == std::vector<std::string>{"delay_probe_dinput8.dll"});

    synthetic_pe_options valid_va{};
    valid_va.delay_rva_based = false;
    overwrite_file(image_file.path, build_synthetic_pe(valid_va));
    inputnext::test::abi::pe_import_snapshot va_snapshot{};
    const auto va_error = inputnext::test::abi::read_pe_imports(image_file.path, va_snapshot);
    INFO(va_error);
    REQUIRE(va_error.empty());
    CHECK(va_snapshot.imports == std::vector<std::string>{"dinput8.dll"});
    CHECK(va_snapshot.delay_imports == std::vector<std::string>{"delay_probe_dinput8.dll"});

    synthetic_pe_options multi_module{};
    multi_module.multi_module = true;
    overwrite_file(image_file.path, build_synthetic_pe(multi_module));
    inputnext::test::abi::pe_import_snapshot multi_snapshot{};
    const auto multi_error = inputnext::test::abi::read_pe_imports(image_file.path, multi_snapshot);
    INFO(multi_error);
    REQUIRE(multi_error.empty());
    CHECK(multi_snapshot.imports == std::vector<std::string>{"kernel32.dll", "dinput8.dll"});
    CHECK(multi_snapshot.delay_imports ==
          std::vector<std::string>{"advapi32.dll", "delay_probe_dinput8.dll"});

    synthetic_pe_options no_tables{};
    no_tables.include_ordinary = false;
    no_tables.include_delay = false;
    overwrite_file(image_file.path, build_synthetic_pe(no_tables));
    inputnext::test::abi::pe_import_snapshot empty_snapshot{};
    const auto no_tables_error =
        inputnext::test::abi::read_pe_imports(image_file.path, empty_snapshot);
    INFO(no_tables_error);
    REQUIRE(no_tables_error.empty());
    CHECK(empty_snapshot.imports.empty());
    CHECK(empty_snapshot.delay_imports.empty());

    synthetic_pe_options delay_only{};
    delay_only.include_ordinary = false;
    overwrite_file(image_file.path, build_synthetic_pe(delay_only));
    inputnext::test::abi::pe_import_snapshot delay_only_snapshot{};
    const auto delay_only_error =
        inputnext::test::abi::read_pe_imports(image_file.path, delay_only_snapshot);
    INFO(delay_only_error);
    REQUIRE(delay_only_error.empty());
    CHECK(delay_only_snapshot.imports.empty());
    CHECK(delay_only_snapshot.delay_imports == std::vector<std::string>{"delay_probe_dinput8.dll"});

    synthetic_pe_options ordinary_only{};
    ordinary_only.include_delay = false;
    overwrite_file(image_file.path, build_synthetic_pe(ordinary_only));
    inputnext::test::abi::pe_import_snapshot ordinary_only_snapshot{};
    const auto ordinary_only_error =
        inputnext::test::abi::read_pe_imports(image_file.path, ordinary_only_snapshot);
    INFO(ordinary_only_error);
    REQUIRE(ordinary_only_error.empty());
    CHECK(ordinary_only_snapshot.imports == std::vector<std::string>{"dinput8.dll"});
    CHECK(ordinary_only_snapshot.delay_imports.empty());

    synthetic_pe_options undersized_ordinary_directory{};
    undersized_ordinary_directory.ordinary_directory_size =
        static_cast<DWORD>(sizeof(IMAGE_IMPORT_DESCRIPTOR) - 1U);
    overwrite_file(image_file.path, build_synthetic_pe(undersized_ordinary_directory));
    CHECK_FALSE(inputnext::test::abi::read_pe_imports(image_file.path, snapshot).empty());

    synthetic_pe_options undersized_delay_directory{};
    undersized_delay_directory.delay_directory_size =
        static_cast<DWORD>(sizeof(IMAGE_DELAYLOAD_DESCRIPTOR) - 1U);
    overwrite_file(image_file.path, build_synthetic_pe(undersized_delay_directory));
    CHECK_FALSE(inputnext::test::abi::read_pe_imports(image_file.path, snapshot).empty());

    // Exact architecture slot size (4 bytes on PE32, 8 bytes on PE32+) at the end of SizeOfImage.
    synthetic_pe_options boundary_fit{};
    boundary_fit.ordinary_first_thunk = default_image_size - test_slot_size;
    boundary_fit.delay_iat_rva = default_image_size - test_slot_size;
    overwrite_file(image_file.path, build_synthetic_pe(boundary_fit));
    const auto boundary_error = inputnext::test::abi::read_pe_imports(image_file.path, snapshot);
    INFO(boundary_error);
    CHECK(boundary_error.empty());

    synthetic_pe_options ordinary_slot_overflow{};
    ordinary_slot_overflow.ordinary_first_thunk = default_image_size - (test_slot_size - 1U);
    overwrite_file(image_file.path, build_synthetic_pe(ordinary_slot_overflow));
    CHECK_FALSE(inputnext::test::abi::read_pe_imports(image_file.path, snapshot).empty());

    synthetic_pe_options delay_slot_overflow{};
    delay_slot_overflow.delay_iat_rva = default_image_size - (test_slot_size - 1U);
    overwrite_file(image_file.path, build_synthetic_pe(delay_slot_overflow));
    CHECK_FALSE(inputnext::test::abi::read_pe_imports(image_file.path, snapshot).empty());

    synthetic_pe_options missing_ordinary_terminator{};
    missing_ordinary_terminator.ordinary_terminator.OriginalFirstThunk = section_rva + 0x100U;
    missing_ordinary_terminator.ordinary_terminator.Name = section_rva + 0x120U;
    missing_ordinary_terminator.ordinary_terminator.FirstThunk = section_rva + 0x108U;
    overwrite_file(image_file.path, build_synthetic_pe(missing_ordinary_terminator));
    CHECK_FALSE(inputnext::test::abi::read_pe_imports(image_file.path, snapshot).empty());

    synthetic_pe_options missing_delay_terminator{};
    missing_delay_terminator.delay_terminator.Attributes.AllAttributes = 1U;
    missing_delay_terminator.delay_terminator.DllNameRVA = section_rva + 0x140U;
    missing_delay_terminator.delay_terminator.ModuleHandleRVA = section_rva + 0x160U;
    missing_delay_terminator.delay_terminator.ImportAddressTableRVA = section_rva + 0x168U;
    missing_delay_terminator.delay_terminator.ImportNameTableRVA = section_rva + 0x170U;
    overwrite_file(image_file.path, build_synthetic_pe(missing_delay_terminator));
    CHECK_FALSE(inputnext::test::abi::read_pe_imports(image_file.path, snapshot).empty());

    synthetic_pe_options null_first_thunk{};
    null_first_thunk.ordinary_first_thunk = 0U;
    overwrite_file(image_file.path, build_synthetic_pe(null_first_thunk));
    CHECK_FALSE(inputnext::test::abi::read_pe_imports(image_file.path, snapshot).empty());
}
