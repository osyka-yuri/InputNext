# Bound the total table count, including implicit tables created by dotted keys.
# TOML_MAX_NESTED_VALUES bounds depth and still permits many shallow tables.
set(parser_path "${SOURCE_DIR}/include/toml++/impl/parser.inl")
file(SHA256 "${parser_path}" actual_hash)
set(original_hash "a4e863d8cd3c625428e9217a1b445dd1e95af3eff60e1a41660055c9da58e6d9")
set(patched_hash "59363d17a511f678010e4b6e425d1b0a5b3939d2e1924b329c0123b23a684334")
if(actual_hash STREQUAL patched_hash)
    return()
endif()
if(NOT actual_hash STREQUAL original_hash)
    message(FATAL_ERROR "Unexpected toml++ parser source; review the pinned table-limit patch.")
endif()

file(READ "${parser_path}" parser)
string(REGEX MATCHALL "insert_container<table>|emplace_back<table>|new table\\{\\}" table_creations "${parser}")
list(LENGTH table_creations table_creation_count)
if(NOT table_creation_count EQUAL 6)
    message(FATAL_ERROR "The toml++ table allocation sites changed.")
endif()

string(REGEX MATCHALL "size_t nested_values[\t ]+= \\{\\}" nested_values_matches "${parser}")
list(LENGTH nested_values_matches nested_values_count)
if(NOT nested_values_count EQUAL 1)
    message(FATAL_ERROR "The toml++ nested value counter changed.")
endif()
string(FIND "${parser}" "${nested_values_matches};" nested_values_pos)
if(nested_values_pos EQUAL -1)
    message(FATAL_ERROR "The toml++ nested value counter changed.")
endif()

set(table_budget [=[
        size_t table_count = 1; // The root table already exists.

        bool claim_table()
        {
            if (table_count == 128)
            {
                set_error("exceeded maximum table count of 128"sv);
                return false;
            }
            ++table_count;
            return true;
        }]=])
string(REPLACE "    " "\t" table_budget "${table_budget}")
string(REPLACE "${nested_values_matches};" "${nested_values_matches};\n${table_budget}" parser "${parser}")
string(REGEX REPLACE
    "\n([\t ]+)([^\n]*(insert_container<table>|emplace_back<table>|new table\\{\\})[^\n]*)"
    "\n\\1if (!claim_table()) return_after_error({});\n\\1\\2"
    parser "${parser}"
)
file(CONFIGURE OUTPUT "${parser_path}" CONTENT "${parser}" @ONLY NEWLINE_STYLE LF)
file(SHA256 "${parser_path}" actual_hash)
if(NOT actual_hash STREQUAL patched_hash)
    message(FATAL_ERROR "The toml++ table-limit patch did not produce the reviewed source.")
endif()
