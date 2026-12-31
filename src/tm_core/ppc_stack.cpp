#include "ppc_stack.h"

namespace opentm::tm_core {

stack_walk walk_stack(const stack_reader& read, std::uint64_t pc, std::uint64_t sp, const std::optional<top_frame>& top, std::size_t max_frames)
{
    stack_walk out;
    if (max_frames == 0) return out;
    out.frames.push_back(stack_frame{pc, sp});

    const auto get = [&](std::uint64_t address) {
        const auto value = read(address);
        if (!value) out.missing = address;
        return value;
    };

    for (auto current = sp;;) {
        const bool is_top = out.frames.size() == 1;
        const auto caller = is_top && top ? std::optional(sp + top->size) : get(current + stack_back_chain_offset);
        if (!caller) break;
        // the top function may not have a frame of its own
        if (*caller < current || (*caller == current && !(is_top && top))) break;

        const auto return_address = is_top && top && top->lr ? top->lr : get(*caller + stack_lr_save_offset);
        if (!return_address || *return_address == 0) break;
        if (*return_address > 0xffffffffull) break; //check later??

        if (out.frames.size() == max_frames) {
            out.has_more = true;
            break;
        }
        out.frames.push_back(stack_frame{*return_address, *caller});
        current = *caller;
    }
    return out;
}

} // namespace opentm::tm_core
