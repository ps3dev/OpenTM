#pragma once

#include "debug_info.h"
#include "elf_image.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace opentm::tm_core {

// Where a function has saved the registers of its caller, at each of its instructions: from .eh_frame, which a program
// has without -g as well, and .debug_frame.
class call_frame_info {
public:
    struct saved {
        enum class how { unchanged, lost, at_offset, is_offset, in_register };
        how          place = how::unchanged;
        std::int64_t number = 0;   // the offset from the stack pointer of the caller, or the register
    };
    struct rules {
        // the stack pointer of the caller is this register plus the offset
        std::optional<unsigned>   base;
        std::int64_t              offset = 0;
        std::map<unsigned, saved> registers;   // only those the function says something about
    };

    call_frame_info() = default;
    call_frame_info(call_frame_info&&) = default;   // not copied, as spans point into the vectors
    call_frame_info& operator=(call_frame_info&&) = default;

    bool load(const std::string& path, std::string* error = nullptr);
    bool parse(const elf_image& elf, std::string* error = nullptr);
    bool empty() const noexcept { return functions_.empty(); }

    std::optional<rules> at(std::uint64_t address) const;

private:
    struct common {
        std::uint64_t code_unit = 1;
        std::int64_t  data_unit = 1;
        std::uint8_t  encoding = 0;            // of addresses
        bool          has_length = false;      // of data in front of the instructions
        std::span<const std::byte> instructions;
    };
    struct function {
        std::uint64_t              from = 0, to = 0;
        common                     shared;
        std::span<const std::byte> instructions;
    };

    void                  read_section(std::span<const std::byte> data, std::uint64_t address, bool is_eh_frame);
    std::optional<common> read_common(std::span<const std::byte> data, std::uint64_t at, bool is_eh_frame) const;

    std::vector<std::byte> eh_frame_, debug_frame_;
    std::vector<function>  functions_;   // sorted
};

// The function the program is in, and those that called it. A register that was not kept for the caller is not known there.
class call_chain {
public:
    // register 65 of the first frame is lr
    call_chain(const call_frame_info& info, frame_state top);
    call_chain(const call_chain&) = delete;
    call_chain& operator=(const call_chain&) = delete;

    // 0 is the function the program is in. None if there is no such caller, or if memory for it is missing.
    const frame_state* at(std::size_t level);

private:
    bool add_caller();
    std::optional<std::uint64_t> stack_of_caller(const frame_state& frame, const std::optional<call_frame_info::rules>& rules) const;

    const call_frame_info&  info_;
    std::deque<frame_state> frames_;   // stay where they are
};

} // namespace opentm::tm_core
