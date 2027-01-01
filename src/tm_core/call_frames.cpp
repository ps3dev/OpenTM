#include "call_frames.h"

#include "dwarf_reader.h"
#include "ppc_stack.h"

#include <algorithm>
#include <array>
#include <memory>
#include <utility>

namespace opentm::tm_core {

namespace {

constexpr unsigned stack_pointer = 1, return_address = 65;

// what a function has to leave as it was, so it is unchanged unless the function says something else
bool is_kept(unsigned number) { return number == 2 || (number >= 13 && number <= 31) || (number >= 46 && number <= 63); }

std::uint64_t encoded(dwarf_reader& r, std::uint8_t encoding, std::uint64_t section) {
    const auto here = section + r.at;
    std::uint64_t v = 0;
    switch (encoding & 0x0f) {
    case 0x00: case 0x04: case 0x0c: v = r.be64(); break;
    case 0x01: v = r.uleb(); break;
    case 0x02: v = r.be16(); break;
    case 0x03: v = r.be32(); break;
    case 0x09: v = static_cast<std::uint64_t>(r.sleb()); break;
    case 0x0a: v = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(r.be16()))); break;
    case 0x0b: v = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(r.be32()))); break;
    default:   return 0;
    }
    return (encoding & 0x70) == 0x10 ? here + v : v;   // from its own address on
}

} // namespace

bool call_frame_info::load(const std::string& path, std::string* error) {
    elf_image elf;
    return elf.load(path, error) && parse(elf, error);
}

bool call_frame_info::parse(const elf_image& elf, std::string* error) {
    *this = {};
    const auto take = [&](const char* name) {
        const auto data = elf.section_data(name);
        return std::vector<std::byte>(data.begin(), data.end());
    };
    eh_frame_    = take(".eh_frame");
    debug_frame_ = take(".debug_frame");
    if (const auto* s = elf.find_section(".eh_frame")) read_section(eh_frame_, s->addr, true);
    read_section(debug_frame_, 0, false);
    std::stable_sort(functions_.begin(), functions_.end(), [](const function& a, const function& b) { return a.from < b.from; });
    if (functions_.empty() && error) *error = "this image does not tell where its functions save registers";
    return !functions_.empty();
}

std::optional<call_frame_info::common> call_frame_info::read_common(std::span<const std::byte> data, std::uint64_t at, bool is_eh_frame) const {
    dwarf_reader r{data, static_cast<std::size_t>(at)};
    const auto length = r.be32();
    if (length < 5 || length >= 0xfffffff0u || !r.ok(length)) return std::nullopt;
    const auto end = r.at + length;
    if (r.be32() != (is_eh_frame ? 0 : 0xffffffffu)) return std::nullopt;
    r.d = data.first(end);

    common c;
    const auto version = r.u8();
    const auto extras  = r.cstr();
    if (version >= 4) r.at += 2;   // sizes of addresses and segments
    c.code_unit = r.uleb();
    c.data_unit = r.sleb();
    if (version == 1) r.u8(); else r.uleb();   // the register of the return address
    if (!extras.empty()) {
        if (extras[0] != 'z') return std::nullopt;
        c.has_length = true;
        const auto size = r.uleb();
        if (!r.ok(static_cast<std::size_t>(size))) return std::nullopt;
        const auto behind = r.at + static_cast<std::size_t>(size);
        for (const char x : extras.substr(1)) {
            if (x == 'R') c.encoding = r.u8();
            else if (x == 'L') r.u8();
            else if (x == 'P') { const auto how = r.u8(); encoded(r, how, 0); }
            else if (x != 'S') break;
        }
        r.at = behind;
    }
    if (!r.ok(0)) return std::nullopt;
    c.instructions = data.subspan(r.at, end - r.at);
    return c;
}

void call_frame_info::read_section(std::span<const std::byte> data, std::uint64_t address, bool is_eh_frame) {
    std::map<std::uint64_t, std::optional<common>> known;
    dwarf_reader r{data};
    while (r.ok(8)) {
        const auto length = r.be32();
        if (length == 0) continue;   // the end, but the linker can put more behind it
        if (length < 4 || length >= 0xfffffff0u || !r.ok(length)) return;
        const auto here = r.at, end = here + length;
        const std::uint64_t id = r.be32();
        const bool is_common = id == (is_eh_frame ? 0 : 0xffffffffu);
        const auto of = is_eh_frame ? here - id : id;
        if (!is_common && of < data.size()) {
            auto it = known.find(of);
            if (it == known.end()) it = known.emplace(of, read_common(data, of, is_eh_frame)).first;
            if (const auto& shared = it->second) {
                dwarf_reader f{data.first(end), r.at};
                function found;
                found.shared = *shared;
                found.from = encoded(f, shared->encoding, address);
                found.to   = found.from + encoded(f, shared->encoding & 0x0f, address);
                if (shared->has_length) {
                    const auto size = f.uleb();
                    f.at = f.ok(static_cast<std::size_t>(size)) ? f.at + static_cast<std::size_t>(size) : end;
                }
                if (found.from < found.to && f.ok(0)) {
                    found.instructions = data.subspan(f.at, end - f.at);
                    functions_.push_back(std::move(found));
                }
            }
        }
        r.at = end;
    }
}

std::optional<call_frame_info::rules> call_frame_info::at(std::uint64_t address) const {
    auto it = std::upper_bound(functions_.begin(), functions_.end(), address, [](std::uint64_t a, const function& f) { return a < f.from; });
    if (it == functions_.begin()) return std::nullopt;
    --it;
    if (address >= it->to) return std::nullopt;
    const auto& f = *it;

    using how = saved::how;
    rules now, first;
    std::vector<rules> remembered;
    auto place = f.from;
    bool is_first = true;
    // false if it says something that is not known here
    const auto run = [&](std::span<const std::byte> instructions) {
        dwarf_reader r{instructions};
        const auto set      = [&](std::uint64_t number, how h, std::int64_t v) { now.registers[static_cast<unsigned>(number)] = {h, v}; };
        const auto unsigned_offset = [&] { return static_cast<std::int64_t>(r.uleb() * static_cast<std::uint64_t>(f.shared.data_unit)); };
        const auto signed_offset   = [&] { return static_cast<std::int64_t>(static_cast<std::uint64_t>(r.sleb()) * static_cast<std::uint64_t>(f.shared.data_unit)); };
        const auto restore  = [&](std::uint64_t number) {
            const auto n = static_cast<unsigned>(number);
            if (const auto old = first.registers.find(n); old != first.registers.end()) now.registers[n] = old->second;
            else now.registers.erase(n);
        };
        while (r.ok()) {
            const auto op = r.u8();
            std::uint64_t forward = 0;
            switch (op >> 6) {
            case 1: forward = op & 0x3fu; break;
            case 2: set(op & 0x3fu, how::at_offset, unsigned_offset()); continue;
            case 3: restore(op & 0x3fu); continue;
            default:
                switch (op) {
                case 0x00: continue;
                case 0x02: forward = r.u8(); break;
                case 0x03: forward = r.be16(); break;
                case 0x04: forward = r.be32(); break;
                case 0x05: { const auto n = r.uleb(); set(n, how::at_offset, unsigned_offset()); continue; }
                case 0x06: restore(r.uleb()); continue;
                case 0x07: set(r.uleb(), how::lost, 0); continue;
                case 0x08: set(r.uleb(), how::unchanged, 0); continue;
                case 0x09: { const auto n = r.uleb(); set(n, how::in_register, static_cast<std::int64_t>(r.uleb())); continue; }
                case 0x0a: if (remembered.size() > 64) return false; remembered.push_back(now); continue;
                case 0x0b: if (remembered.empty()) return false; now = std::move(remembered.back()); remembered.pop_back(); continue;
                case 0x0c: now.base = static_cast<unsigned>(r.uleb()); now.offset = static_cast<std::int64_t>(r.uleb()); continue;
                case 0x0d: now.base = static_cast<unsigned>(r.uleb()); continue;
                case 0x0e: now.offset = static_cast<std::int64_t>(r.uleb()); continue;
                case 0x0f: { const auto n = r.uleb(); r.at += r.ok(static_cast<std::size_t>(n)) ? static_cast<std::size_t>(n) : r.d.size() - r.at; now.base.reset(); continue; }   // an expression
                case 0x10: case 0x16: { const auto reg = r.uleb(); const auto n = r.uleb(); r.at += r.ok(static_cast<std::size_t>(n)) ? static_cast<std::size_t>(n) : r.d.size() - r.at; set(reg, how::lost, 0); continue; }
                case 0x11: { const auto n = r.uleb(); set(n, how::at_offset, signed_offset()); continue; }
                case 0x12: now.base = static_cast<unsigned>(r.uleb()); now.offset = signed_offset(); continue;
                case 0x13: now.offset = signed_offset(); continue;
                case 0x14: { const auto n = r.uleb(); set(n, how::is_offset, unsigned_offset()); continue; }
                case 0x15: { const auto n = r.uleb(); set(n, how::is_offset, signed_offset()); continue; }
                case 0x2e: r.uleb(); continue;   // the size of arguments
                case 0x2f: { const auto n = r.uleb(); set(n, how::at_offset, -unsigned_offset()); continue; }
                default:   return false;
                }
            }
            if (is_first) continue;
            place += forward * f.shared.code_unit;
            if (place > address) return true;
        }
        return true;
    };
    if (!run(f.shared.instructions)) return std::nullopt;
    first    = now;
    is_first = false;
    if (!run(f.instructions)) return std::nullopt;
    return now;
}

call_chain::call_chain(const call_frame_info& info, frame_state top) : info_(info) {
    if (!top.cfa) top.cfa = stack_of_caller(top, info_.at(top.pc));
    top.caller = [this] { return at(1); };
    frames_.push_back(std::move(top));
}

std::optional<std::uint64_t> call_chain::stack_of_caller(const frame_state& frame, const std::optional<call_frame_info::rules>& rules) const {
    if (rules && rules->base && frame.register_value) {
        if (const auto base = frame.register_value(*rules->base)) return *base + static_cast<std::uint64_t>(rules->offset);
    }
    // each frame starts with the address of the one before it
    const auto sp = frame.register_value ? frame.register_value(stack_pointer) : std::nullopt;
    const auto caller = sp && frame.memory ? frame.memory(*sp, 8) : std::nullopt;
    return caller && *caller > *sp ? caller : std::nullopt;
}

const frame_state* call_chain::at(std::size_t level) {
    while (frames_.size() <= level) {
        if (!add_caller()) return nullptr;
    }
    return &frames_[level];
}

bool call_chain::add_caller() {
    using how = call_frame_info::saved::how;
    const auto& frame = frames_.back();
    if (frames_.size() >= most_stack_frames || !frame.cfa || !frame.memory || !frame.register_value) return false;
    const auto cfa   = *frame.cfa;
    const auto rules = std::make_shared<const std::optional<call_frame_info::rules>>(info_.at(frame.pc));

    // It must not depend on frames_, as the caller has the registers of this one.
    const auto before = [rules, cfa, registers = frame.register_value, memory = frame.memory](unsigned number) -> std::optional<std::uint64_t> {
        if (number == stack_pointer) return cfa;
        if (!*rules) return std::nullopt;
        const auto& known = (*rules)->registers;
        const auto it = known.find(number);
        const auto s = it != known.end() ? it->second : call_frame_info::saved{is_kept(number) || number == return_address ? how::unchanged : how::lost, 0};
        switch (s.place) {
        case how::unchanged:   return registers(number);
        case how::lost:        return std::nullopt;
        case how::at_offset:   return memory(cfa + static_cast<std::uint64_t>(s.number), 8);
        case how::is_offset:   return cfa + static_cast<std::uint64_t>(s.number);
        case how::in_register: return registers(static_cast<unsigned>(s.number));
        }
        return std::nullopt;
    };

    const auto vector_before = [rules, cfa, vectors = frame.vector_value, memory = frame.memory](unsigned number) -> std::optional<std::array<std::uint64_t, 2>> {
        if (!*rules) return std::nullopt;
        const auto& known = (*rules)->registers;
        auto it = known.find(77 + number);
        if (it == known.end()) it = known.find(1124 + number);
        const auto s = it != known.end() ? it->second : call_frame_info::saved{number >= 20 ? how::unchanged : how::lost, 0};
        if (s.place == how::unchanged) return vectors ? vectors(number) : std::nullopt;
        if (s.place == how::in_register) {
            const auto other = vector_register(static_cast<std::uint64_t>(s.number));
            return other && vectors ? vectors(*other) : std::nullopt;
        }
        if (s.place != how::at_offset) return std::nullopt;
        const auto at    = cfa + static_cast<std::uint64_t>(s.number);
        const auto first = memory(at, 8), second = memory(at + 8, 8);
        if (!first || !second) return std::nullopt;
        return std::array{*first, *second};
    };

    const auto back = *rules ? before(return_address) : frame.memory(cfa + 16, 8);
    if (!back || *back < 4 || *back > 0xffffffffull) return false;

    frame_state caller;
    caller.pc = *back - 1;
    caller.memory = frame.memory;
    // the call has overwritten lr, so a caller must have saved it
    caller.register_value = [before](unsigned number) { return number == return_address ? std::nullopt : before(number); };
    caller.vector_value   = vector_before;
    caller.cfa    = stack_of_caller(caller, info_.at(caller.pc));
    caller.caller = [this, next = frames_.size() + 1] { return at(next); };
    if (caller.cfa && *caller.cfa <= cfa) caller.cfa.reset();
    frames_.push_back(std::move(caller));
    return true;
}

} // namespace opentm::tm_core
