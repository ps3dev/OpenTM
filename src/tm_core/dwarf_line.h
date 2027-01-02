#pragma once

#include "elf_image.h"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace opentm::tm_core {

struct source_location {
    std::string   file;
    std::uint32_t line = 0;
    std::uint64_t address = 0;
    bool          end_of_sequence = false;
    bool          is_stmt = true;   // a good place to stop for this line
};

class line_table {
public:
    bool load(const std::string& path, std::string* error = nullptr);
    bool parse(const elf_image& elf, std::string* error = nullptr);
    bool parse_section(std::span<const std::byte> debug_line, std::string* error = nullptr);

    bool empty() const noexcept { return rows_.empty(); }
    std::size_t size() const noexcept { return rows_.size(); }

    std::optional<source_location> find(std::uint64_t address) const;
    // does the line that find() gives for this address begin here
    bool line_starts_at(std::uint64_t address) const;
    std::vector<std::uint64_t> addresses_for(const std::string& file, std::uint32_t line) const;

    const std::vector<source_location>& rows() const noexcept { return rows_; }

    // The name behind a number that .debug_info has. The unit is where its part of .debug_line starts.
    std::string file_name(std::uint64_t unit, std::uint64_t number) const;

    // What the compiler was given, for the files that it was given relative to the folder it ran in.
    // All other names here are complete, if the program says which folder that was.
    const std::map<std::string, std::string>& relative_names() const noexcept { return relative_; }

private:
    bool read_units(std::span<const std::byte> section, const std::map<std::uint64_t, std::string>& folders, std::string* error);
    bool run_unit(std::span<const std::byte> unit, std::uint64_t start, const std::string& folder, std::string* error);

    std::vector<source_location> rows_;// sorted by addy
    std::map<std::uint64_t, std::vector<std::string>> files_;   // of each unit
    std::map<std::string, std::string> relative_;
};

} // namespace opentm::tm_core