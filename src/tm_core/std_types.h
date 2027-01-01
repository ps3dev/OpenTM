#pragma once

#include "debug_info.h"

#include <cstdint>
#include <optional>

namespace opentm::tm_core {

// Where a std::string, std::vector or std::array of the C++ library of GCC has what it contains.
struct std_type {
    enum class kinds {
        string,
        shared_string,   // the one before GCC 5, and with _GLIBCXX_USE_CXX11_ABI=0
        vector,
        bit_vector,      // std::vector<bool>
        array,
    };
    struct field { std::uint64_t offset = 0, size = 0; };

    kinds         kind = kinds::string;
    type_id       element = 0;            // of an array, the type of all of them; 0 if it has none
    std::uint64_t step = 0;               // bytes from one element to the next, or in a word of bits
    field         begin, end, capacity;   // end of a string is its length; only begin of an array
    field         begin_bit, end_bit;
    std::uint64_t local = 0, local_size = 0;   // where a short string is, and how long it can be there
};

// By its name and its members: one that looks different is none.
std::optional<std_type> std_type_of(const debug_info& info, type_id id);

} // namespace opentm::tm_core
