#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace opentm::tm_core {

struct stack_frame {
    std::uint64_t address = 0;
    std::uint64_t frame   = 0;
};

// The eight bytes at an address, if they are known already.
using stack_reader = std::function<std::optional<std::uint64_t>(std::uint64_t address)>;

// How large the top frame is and, unless the return address is already saved, what lr holds. Without that a function
// that does not call others shows a caller from an earlier call.
struct top_frame {
    std::uint64_t                size = 0;
    std::optional<std::uint64_t> lr;
};

struct stack_walk {
    std::vector<stack_frame>     frames;
    std::optional<std::uint64_t> missing;            // what has to be read to go on
    bool                         has_more = false;   // there are callers beyond max_frames
};

// enough for a recursion that has gone wrong to be seen as one
inline constexpr std::size_t most_stack_frames = 256;

stack_walk walk_stack(const stack_reader& read, std::uint64_t pc, std::uint64_t sp, const std::optional<top_frame>& top = std::nullopt, std::size_t max_frames = most_stack_frames);

inline constexpr std::size_t stack_back_chain_offset = 0;
inline constexpr std::size_t stack_lr_save_offset    = 16;

} // namespace opentm::tm_core
