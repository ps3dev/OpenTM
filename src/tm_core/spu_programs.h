#pragma once

#include "dwarf_line.h"
#include "elf_symbols.h"
#include "source_lookup.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace opentm::tm_core {

// An SPU program that is part of a PPU program. Its addresses are those of the local store.
struct spu_program {
    struct code_range {
        std::uint32_t          address = 0;
        std::vector<std::byte> bytes;
    };

    std::string             name;   // as it was linked; the console tells it for a thread too
    std::vector<code_range> code;
    symbol_table            symbols;
    line_table              lines;
    source_index            sources;

    std::uint32_t code_end() const noexcept;
    // How much of the code is in there, from 0 to 1. It is not all of it if there are breakpoints, for example.
    double code_found_in(std::span<const std::byte> local_store) const noexcept;
};

// All of them, in the order of the file. Those without symbols and lines are here as well, so that
// they are not taken for a similar one.
std::vector<spu_program> find_spu_programs(std::span<const std::byte> file);
std::vector<spu_program> load_spu_programs(const std::string& path);

// The one whose code is in a local store, which has to start at address 0. Null if there is none.
const spu_program* spu_program_in(const std::vector<spu_program>& programs, std::span<const std::byte> local_store, const std::string& name);

} // namespace opentm::tm_core
