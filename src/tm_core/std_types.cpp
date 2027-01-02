#include "std_types.h"

#include <initializer_list>
#include <string_view>

namespace opentm::tm_core {

namespace {

struct found_member {
    std::uint64_t offset = 0;
    type_id       type = 0;
};

// also in base classes and unnamed unions
std::optional<found_member> member_of(const debug_info& info, type_id id, std::string_view name, int depth = 0) {
    const auto& t = info.type(id);
    if (t.kind != type_kind::structure || depth > 4) return std::nullopt;
    for (const auto& m : t.members) {
        if (m.is_static || m.is_virtual || m.bit_size != 0) continue;
        if (!m.is_base && m.name == name) return found_member{m.offset, m.type};
        if (!m.is_base && !m.name.empty()) continue;
        if (const auto inner = member_of(info, m.type, name, depth + 1)) return found_member{m.offset + inner->offset, inner->type};
    }
    return std::nullopt;
}

std::optional<found_member> member_of(const debug_info& info, type_id id, std::initializer_list<std::string_view> path) {
    found_member at{0, id};
    for (const auto name : path) {
        const auto next = member_of(info, at.type, name);
        if (!next) return std::nullopt;
        at = {at.offset + next->offset, next->type};
    }
    return at;
}

bool is_word(std::uint64_t size) { return size == 4 || size == 8; }

} // namespace

std::optional<std_type> std_type_of(const debug_info& info, type_id id) {
    const auto& t = info.type(id);
    if (t.kind != type_kind::structure || t.is_incomplete) return std::nullopt;
    const std::string_view name = t.structure_name;
    std_type out;

    // a number or a pointer that is all inside
    const auto set = [&](std_type::field& to, std::initializer_list<std::string_view> path, bool is_pointer) -> type_id {
        const auto m = member_of(info, id, path);
        if (!m) return 0;
        const auto& type = info.type(m->type);
        if (type.kind != (is_pointer ? type_kind::pointer : type_kind::unsigned_integer) || !is_word(type.size)) return 0;
        if (m->offset > t.size || type.size > t.size - m->offset) return 0;
        to = {m->offset, type.size};
        return is_pointer ? type.target : m->type;
    };

    if (name.starts_with("basic_string<")) {
        const auto character = set(out.begin, {"_M_dataplus", "_M_p"}, true);
        if (character == 0 || info.type(character).kind != type_kind::character || info.type(character).size != 1) return std::nullopt;
        out.element = character;
        out.step    = 1;
        if (t.size == out.begin.size) {
            out.kind = std_type::kinds::shared_string;
            return out;
        }
        const auto local = member_of(info, id, {"_M_local_buf"});
        if (!local || set(out.end, {"_M_string_length"}, false) == 0 || set(out.capacity, {"_M_allocated_capacity"}, false) == 0) return std::nullopt;
        const auto size = info.type(local->type).size;
        if (size == 0) return std::nullopt;
        out.local      = local->offset;
        out.local_size = size - 1;
        return out;
    }

    if (name.starts_with("vector<")) {
        out.element = set(out.begin, {"_M_impl", "_M_start"}, true);
        if (out.element != 0) {
            if (set(out.end, {"_M_impl", "_M_finish"}, true) == 0 || set(out.capacity, {"_M_impl", "_M_end_of_storage"}, true) == 0) return std::nullopt;
            out.kind = std_type::kinds::vector;
            out.step = info.type(out.element).size;
            return out.step != 0 ? std::optional(out) : std::nullopt;
        }
        const auto word = set(out.begin, {"_M_impl", "_M_start", "_M_p"}, true);
        if (word == 0 || set(out.end, {"_M_impl", "_M_finish", "_M_p"}, true) == 0 || set(out.capacity, {"_M_impl", "_M_end_of_storage"}, true) == 0) return std::nullopt;
        if (set(out.begin_bit, {"_M_impl", "_M_start", "_M_offset"}, false) == 0 || set(out.end_bit, {"_M_impl", "_M_finish", "_M_offset"}, false) == 0) return std::nullopt;
        out.kind = std_type::kinds::bit_vector;
        out.step = info.type(word).size;
        return is_word(out.step) ? std::optional(out) : std::nullopt;
    }

    if (name.starts_with("array<")) {
        const auto elements = member_of(info, id, {"_M_elems"});
        if (!elements) return std::nullopt;
        const auto& type = info.type(elements->type);
        out.kind = std_type::kinds::array;
        if (type.kind == type_kind::structure && type.members.empty()) return out;   // std::array<T, 0>
        if (type.kind != type_kind::array || type.dimensions.empty()) return std::nullopt;
        out.element = elements->type;
        out.begin   = {elements->offset, type.size};
        return out;
    }
    return std::nullopt;
}

} // namespace opentm::tm_core
