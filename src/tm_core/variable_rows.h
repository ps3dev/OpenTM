#pragma once

#include "debug_info.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace opentm::tm_core {

// A variable, a member or an element, as text.
struct variable_row {
    enum class state {
        known,
        optimized_out,
        not_available,   // it is somewhere this cannot be read from
        not_readable,    // the memory it is in
        not_valid,       // such as a std::string whose constructor has not run yet
    };
    std::string   key;     // the same at every stop, for what is opened
    std::string   name;
    std::string   value;   // only if known
    std::string   type;
    state         what = state::known;
    std::string   at_entry;               // what an argument without a value was when the function was called, if that is known
    std::uint32_t line = 0;               // where a variable is declared
    bool          is_number = false;      // has a hexadecimal form
    bool          can_open = false;
    std::vector<variable_row> children;   // only if it is opened
};

struct variable_query {
    // Fills the bytes, or returns false if they are not there. What is missing can be fetched and the rows made again.
    std::function<bool(std::uint64_t address, std::span<std::byte> bytes)> memory;
    std::set<std::string> opened;
    std::set<std::string> hexadecimal;    // with all that is in them
};

inline constexpr std::uint64_t elements_in_a_row = 100;   // of an array; a larger one has a row for each hundred

// The variables of the function at frame.pc, first this and the other arguments. scope is one of debug_info::functions_at():
// 0 is the innermost inlined one. frame.memory is not used.
std::vector<variable_row> variable_rows(const debug_info& info, const frame_state& frame, const variable_query& query, std::size_t scope = 0);

// All global variables of the source file with this address in one row that can be opened, with the name of the file as its type.
std::optional<variable_row> global_variables_row(const debug_info& info, std::uint64_t address, const variable_query& query);
inline constexpr const char* global_variables_key = "::";

} // namespace opentm::tm_core
