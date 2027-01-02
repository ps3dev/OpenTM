#include "variable_rows.h"

#include "std_types.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>

namespace opentm::tm_core {

namespace {

constexpr std::uint64_t largest_value   = 0x10000;   // that is put together from registers and pieces
constexpr std::uint64_t largest_summary = 256;       // in bytes, for the text of a whole structure or array
constexpr std::size_t   longest_summary = 100;
constexpr std::size_t   longest_text    = 200;
constexpr int           max_depth       = 32;
constexpr std::uint64_t largest_content = 0x100000000;   // in bytes, of a string or a vector: more than the console has

using state = variable_row::state;

std::string number_text(const char* format, unsigned long long v) {
    char out[32];
    std::snprintf(out, sizeof out, format, v);
    return out;
}

// the shortest one that is read as the same number again
template <typename T> std::string floating_text(T v) {
    char out[64];
    for (int digits = sizeof(T) == 4 ? 6 : 15; digits <= 17; ++digits) {
        std::snprintf(out, sizeof out, "%.*g", digits, static_cast<double>(v));
        if (static_cast<T>(std::strtod(out, nullptr)) == v) break;
    }
    std::string text = out;
    std::replace(text.begin(), text.end(), ',', '.');   // the locale of the user
    return text;
}

void add_character(std::string& to, unsigned char c, char quote) {
    switch (c) {
    case '\n': to += "\\n"; return;
    case '\r': to += "\\r"; return;
    case '\t': to += "\\t"; return;
    case '\0': to += "\\0"; return;
    case '\\': to += "\\\\"; return;
    default: break;
    }
    if (c == static_cast<unsigned char>(quote)) to += '\\';
    if (c < 0x20 || c == 0x7f) to += number_text("\\x%02llx", c);
    else to += static_cast<char>(c);
}

// where a value is: in memory, or put together in bytes, some of which may not be known
struct place {
    std::optional<std::uint64_t> address;
    std::vector<std::byte>       bytes;
    std::vector<bool>            known;
    state                        what = state::known;   // for all of it
};

struct maker {
    const debug_info&     info;
    const frame_state&    frame;
    const variable_query& query;

    struct content {
        state                  what = state::known;
        std::vector<std::byte> bytes;
    };

    content read(const place& p, std::uint64_t offset, std::uint64_t size) const {
        if (p.what != state::known) return {p.what, {}};
        content out;
        out.bytes.resize(static_cast<std::size_t>(size));
        if (p.address) {
            if (!query.memory || !query.memory(*p.address + offset, out.bytes)) return {state::not_readable, {}};
            return out;
        }
        if (offset > p.bytes.size() || size > p.bytes.size() - offset) return {state::not_available, {}};
        for (std::uint64_t i = 0; i < size; ++i) {
            if (!p.known[offset + i]) return {state::optimized_out, {}};
            out.bytes[i] = p.bytes[offset + i];
        }
        return out;
    }

    static place part_of(const place& p, std::uint64_t offset, std::uint64_t size) {
        if (p.what != state::known) return p;
        place out;
        if (p.address) {
            out.address = *p.address + offset;
            return out;
        }
        if (offset > p.bytes.size() || size > p.bytes.size() - offset) {
            out.what = state::not_available;
            return out;
        }
        const auto from = static_cast<std::ptrdiff_t>(offset), to = static_cast<std::ptrdiff_t>(offset + size);
        out.bytes.assign(p.bytes.begin() + from, p.bytes.begin() + to);
        out.known.assign(p.known.begin() + from, p.known.begin() + to);
        if (size != 0 && std::none_of(out.known.begin(), out.known.end(), [](bool b) { return b; })) out.what = state::optimized_out;
        return out;
    }

    static std::uint64_t big_endian(std::span<const std::byte> bytes) {
        std::uint64_t v = 0;
        for (const auto b : bytes) v = (v << 8) | std::to_integer<std::uint64_t>(b);
        return v;
    }

    place place_of(const value_location& at, std::uint64_t size) const {
        place out;
        switch (at.result) {
        case value_location::state::known:         break;
        case value_location::state::optimized_out: out.what = state::optimized_out; return out;
        case value_location::state::needs_memory:  out.what = state::not_readable;  return out;
        case value_location::state::not_supported: out.what = state::not_available; return out;
        }
        using where = value_location::where;
        if (at.parts.size() == 1 && at.parts[0].place == where::memory && at.parts[0].bit_size == 0) {
            out.address = at.parts[0].number;
            return out;
        }
        if (size > largest_value) {
            out.what = state::not_available;
            return out;
        }
        out.bytes.resize(static_cast<std::size_t>(size));
        std::vector<int> known_bits(static_cast<std::size_t>(size));
        const auto all = 8 * size;
        std::uint64_t done = 0;   // in bits, as bit fields can have a place each
        for (const auto& p : at.parts) {
            if (done >= all) break;
            const auto n = std::min(p.bit_size != 0 ? p.bit_size : all, all - done);
            std::vector<std::byte> bytes(static_cast<std::size_t>((n + 7) / 8));
            bool is_known = p.bit_offset == 0;
            std::optional<std::uint64_t> value;
            if (p.place == where::memory) {
                is_known = is_known && n % 8 == 0 && query.memory && query.memory(p.number, bytes);
            } else if (p.place == where::constant && !p.bytes.empty()) {
                is_known = is_known && n % 8 == 0;
                std::copy_n(p.bytes.begin(), std::min(bytes.size(), p.bytes.size()), bytes.begin());
            } else if (p.place == where::constant) {
                value = p.number;
            } else if (const auto vector = p.place == where::in_register ? vector_register(p.number) : std::nullopt) {
                const auto found = frame.vector_value ? frame.vector_value(*vector) : std::nullopt;
                is_known = is_known && found && n == 128;   // smaller values are not kept in them
                for (std::size_t i = 0; is_known && i < 16; ++i) bytes[i] = static_cast<std::byte>((*found)[i / 8] >> (8 * (7 - i % 8)));
                if (!is_known && at.parts.size() == 1) out.what = state::not_available;
            } else if (p.place == where::in_register) {
                value = frame.register_value ? frame.register_value(static_cast<unsigned>(p.number)) : std::nullopt;
                // a float is in a register as a double
                if (value && p.number >= 32 && p.number < 64 && n == 32) value = std::bit_cast<std::uint32_t>(static_cast<float>(std::bit_cast<double>(*value)));
                if (!value) is_known = false;
                if (!value && at.parts.size() == 1) out.what = state::not_available;
            } else {
                is_known = false;
            }
            if (value && n > 64) is_known = false;
            for (std::uint64_t i = 0; is_known && i < n; ++i) {
                const auto bit = value ? (*value >> (n - 1 - i)) & 1 : (std::to_integer<std::uint64_t>(bytes[i / 8]) >> (7 - i % 8)) & 1;
                const auto to  = done + i;
                out.bytes[to / 8] |= static_cast<std::byte>(bit << (7 - to % 8));
                ++known_bits[to / 8];
            }
            done += n;
        }
        for (const auto n : known_bits) out.known.push_back(n == 8);
        if (out.what == state::known && size != 0 && std::none_of(out.known.begin(), out.known.end(), [](bool b) { return b; })) out.what = state::optimized_out;
        return out;
    }

    struct text {
        state       what = state::known;
        std::string value;
    };

    static std::string integer_text(const debug_type& t, std::uint64_t raw, unsigned bits, bool hex) {
        if (hex) return number_text("0x%llx", raw);
        if (!t.is_signed || bits == 0) return std::to_string(raw);
        return std::to_string(static_cast<std::int64_t>(raw << (64 - bits)) >> (64 - bits));
    }

    static std::string enumeration_text(const debug_type& t, std::uint64_t raw, unsigned bits) {
        const auto mask = bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bits) - 1;
        for (const auto& e : t.enumerators) {
            if ((static_cast<std::uint64_t>(e.value) & mask) == raw) return e.name;
        }
        // one with flags, but only if all of them have a name
        std::string names;
        auto left = raw;
        for (const auto& e : t.enumerators) {
            const auto v = static_cast<std::uint64_t>(e.value) & mask;
            if (!std::has_single_bit(v) || (left & v) == 0) continue;
            names += (names.empty() ? "" : " | ") + e.name;
            left &= ~v;
        }
        return left == 0 && !names.empty() ? names : std::string();
    }

    // up to the first 0; false if the memory cannot be read
    bool text_at(std::uint64_t address, std::string& out) const {
        out = "\"";
        for (std::size_t length = 0; length < longest_text;) {
            // not beyond a page, which can be the last one there is
            std::vector<std::byte> bytes(static_cast<std::size_t>(std::min<std::uint64_t>(longest_text - length, 0x100 - (address & 0xff))));
            if (!query.memory || !query.memory(address, bytes)) return false;
            for (const auto b : bytes) {
                if (b == std::byte{0}) { out += '"'; return true; }
                add_character(out, std::to_integer<unsigned char>(b), '"');
            }
            address += bytes.size();
            length  += bytes.size();
        }
        out += "\"...";
        return true;
    }

    bool is_text(type_id id) const {
        const auto& t = info.type(id);
        return t.kind == type_kind::character && t.size == 1;
    }

    text scalar_text(const debug_type& t, const place& p, bool hex) const {
        if (t.size == 0 && t.kind == type_kind::unknown) return {state::not_available, {}};
        if (t.size == 0 || t.size > 8) return {t.size == 0 ? state::known : state::not_available, {}};
        const auto found = read(p, 0, t.size);
        if (found.what != state::known) return {found.what, {}};
        return {state::known, raw_text(t, big_endian(found.bytes), static_cast<unsigned>(8 * t.size), hex)};
    }

    std::string raw_text(const debug_type& t, std::uint64_t raw, unsigned bits, bool hex) const {
        switch (t.kind) {
        case type_kind::boolean:
            if (raw <= 1 && !hex) return raw != 0 ? "true" : "false";
            break;
        case type_kind::character: {
            auto out = integer_text(t, raw, bits, hex);
            if (bits == 8 && raw < 0x80) {
                out += " '";
                add_character(out, static_cast<unsigned char>(raw), '\'');
                out += '\'';
            }
            return out;
        }
        case type_kind::floating:
            if (hex) break;
            if (bits == 32) return floating_text(std::bit_cast<float>(static_cast<std::uint32_t>(raw)));
            if (bits == 64) return floating_text(std::bit_cast<double>(raw));
            break;
        case type_kind::enumeration: {
            const auto name = hex ? std::string() : enumeration_text(t, raw, bits);
            if (!name.empty()) return name;
            break;
        }
        case type_kind::pointer: {
            auto out = number_text("0x%llx", raw);
            std::string pointed;
            if (raw != 0 && is_text(t.target) && text_at(raw, pointed)) out += ' ' + pointed;
            return out;
        }
        case type_kind::signed_integer: case type_kind::unsigned_integer:
            break;
        default:
            return number_text("0x%llx", raw);
        }
        return integer_text(t, raw, bits, hex);
    }

    text bit_field_text(const debug_type::member& m, const debug_type& holder, const place& p, bool hex) const {
        // from the byte it starts in to the one it ends in
        const auto first = m.bit_offset / 8, last = (m.bit_offset + m.bit_size - 1) / 8;
        if (m.bit_size > 64 || last >= std::max<std::uint64_t>(holder.size, 1)) return {state::not_available, {}};
        const auto found = read(p, first, last - first + 1);
        if (found.what != state::known) return {found.what, {}};
        std::uint64_t raw = 0;
        for (std::uint32_t i = 0; i < m.bit_size; ++i) {
            const auto bit = m.bit_offset - 8 * first + i;
            raw = (raw << 1) | ((std::to_integer<std::uint64_t>(found.bytes[bit / 8]) >> (7 - bit % 8)) & 1);
        }
        return {state::known, raw_text(info.type(m.type), raw, m.bit_size, hex)};
    }

    static bool is_shown(const debug_type::member& m) {
        return !m.is_virtual && m.name.rfind("_vptr", 0) != 0;   // the place of a virtual base class is not known here
    }

    // an array of arrays has rows of rows
    struct shape {
        type_id                    element = 0;
        std::vector<std::uint64_t> dimensions;
        std::uint64_t              count = 0;    // in the first dimension
        std::uint64_t              step = 0;     // bytes from one to the next
    };
    shape shape_of(const debug_type& t, std::size_t done) const {
        shape s;
        s.element = t.target;
        s.dimensions.assign(t.dimensions.begin() + static_cast<std::ptrdiff_t>(std::min(done, t.dimensions.size())), t.dimensions.end());
        s.step = info.type(t.target).size;
        if (s.dimensions.empty()) return s;
        s.count = s.dimensions[0];
        for (std::size_t i = 1; i < s.dimensions.size(); ++i) s.step = s.dimensions[i] != 0 && s.step > ~std::uint64_t{0} / s.dimensions[i] ? 0 : s.step * s.dimensions[i];
        if (s.step == 0 || s.count > ~std::uint64_t{0} / s.step) s.count = 0;   // nonsense from a damaged file
        return s;
    }

    static const char* word_for(state s) {
        switch (s) {
        case state::known:         break;
        case state::optimized_out: return "<optimized out>";
        case state::not_available: return "<not available>";
        case state::not_readable:  return "<not readable>";
        case state::not_valid:     return "<not valid>";
        }
        return "";
    }

    // In one line. What is inside of a structure or an array that is inside of another is left out if inner is set.
    text value_text(type_id id, const place& p, bool hex, std::size_t done = 0, bool inner = false, int depth = 0) const {
        if (p.what != state::known) return {p.what, {}};
        if (depth > max_depth) return {};
        const auto& t = info.type(id);
        if (t.kind == type_kind::reference) {
            const auto target = follow(t, p);
            if (target.what != state::known) return {target.what, {}};
            return value_text(t.target, target, hex, 0, inner, depth + 1);
        }
        if (t.kind == type_kind::array && done < std::max<std::size_t>(t.dimensions.size(), 1)) return array_text(t, p, hex, done, inner, depth);
        if (t.kind == type_kind::structure) {
            if (const auto known = std_type_of(info, id)) return std_text(*known, p, hex, inner, depth);
        }
        if (t.kind == type_kind::structure) return structure_text(t, p, hex, inner, depth);
        return scalar_text(t, p, hex);
    }

    text structure_text(const debug_type& t, const place& p, bool hex, bool inner, int depth) const {
        if (inner || t.size == 0 || t.size > largest_summary) return {state::known, "{...}"};
        std::string out = "{";
        for (const auto& m : t.members) {
            if (m.is_static || !is_shown(m)) continue;
            if (out.size() > 1) out += ", ";
            if (out.size() > longest_summary) { out += "..."; break; }
            const auto v = m.bit_size != 0 ? bit_field_text(m, t, p, hex) : value_text(m.type, part_of(p, m.offset, info.type(m.type).size), hex, 0, true, depth + 1);
            if (!m.name.empty() && !m.is_base) out += m.name + " = ";
            out += v.what == state::known ? v.value : word_for(v.what);
        }
        return {state::known, out + "}"};
    }

    text array_text(const debug_type& t, const place& p, bool hex, std::size_t done, bool inner, int depth) const {
        const auto s = shape_of(t, done);
        if (s.count == 0) return {state::known, p.address ? number_text("0x%llx", *p.address) : "{}"};
        if (is_text(s.element) && s.dimensions.size() == 1 && !t.is_vector) {
            const auto n = std::min<std::uint64_t>(s.count, longest_text);
            const auto found = read(p, 0, n);
            if (found.what != state::known) return {found.what, {}};
            std::string out = "\"";
            const auto end = std::find(found.bytes.begin(), found.bytes.end(), std::byte{0});
            for (auto it = found.bytes.begin(); it != end; ++it) add_character(out, std::to_integer<unsigned char>(*it), '"');
            return {state::known, out + (end == found.bytes.end() && n < s.count ? "\"..." : "\"")};
        }
        if ((inner && !t.is_vector) || s.step > largest_summary) return {state::known, "{...}"};   // a vector is short, and mostly all that a class for it has
        std::string out = "{";
        for (std::uint64_t i = 0; i < s.count; ++i) {
            if (i != 0) out += ", ";
            if (out.size() > longest_summary || (i + 1) * s.step > largest_summary) { out += "..."; break; }
            const auto v = t.is_vector && is_text(s.element) ? number_of_element(s, p, i, hex) : value_text_of_element(t, part_of(p, i * s.step, s.step), hex, done, depth);
            out += v.what == state::known ? v.value : word_for(v.what);
        }
        return {state::known, out + "}"};
    }

    // vector unsigned char is for numbers, not for text
    text number_of_element(const shape& s, const place& p, std::uint64_t i, bool hex) const {
        const auto found = read(p, i * s.step, 1);
        if (found.what != state::known) return {found.what, {}};
        return {state::known, integer_text(info.type(s.element), big_endian(found.bytes), 8, hex)};
    }

    text value_text_of_element(const debug_type& t, const place& p, bool hex, std::size_t done, int depth) const {
        // {{1, 2, 3}, {4, 5, 6}} is still easy to read
        if (done + 1 < t.dimensions.size()) return array_text(t, p, hex, done + 1, false, depth + 1);
        return value_text(t.target, p, hex, 0, true, depth + 1);
    }

    struct content_of_std {
        state         what = state::known;
        std::uint64_t address = 0, count = 0;
    };

    // Where the characters or elements are, if the fields fit together: a variable has any values before its constructor has run.
    content_of_std find_content(const std_type& s, const place& p) const {
        content_of_std out;
        const auto field = [&](const std_type::field& f) -> std::uint64_t {
            const auto found = read(p, f.offset, f.size);
            if (found.what != state::known && out.what == state::known) out.what = found.what;
            return found.what == state::known ? big_endian(found.bytes) : 0;
        };
        const auto check = [&out](bool is_valid) {
            if (out.what == state::known && !is_valid) out.what = state::not_valid;
            return out;
        };
        switch (s.kind) {
        case std_type::kinds::string: {
            out.address = field(s.begin);
            out.count   = field(s.end);
            if (out.what != state::known) return out;
            auto capacity = s.local_size;
            if (!p.address) capacity = std::max(capacity, out.count);   // in registers, which do not tell where a short one is
            else if (out.address != *p.address + s.local) capacity = field(s.capacity);
            return check(out.address != 0 && out.count <= capacity && capacity < largest_content);
        }
        case std_type::kinds::shared_string: {
            out.address = field(s.begin);
            if (out.what != state::known) return out;
            // the length, the capacity and a counter are in front of the characters
            const auto w = s.begin.size;
            if (out.address < 3 * w) return check(false);
            place header;
            header.address = out.address - 3 * w;
            const auto found = read(header, 0, 2 * w);
            if (found.what != state::known) return {found.what};
            const std::span<const std::byte> bytes(found.bytes);
            out.count = big_endian(bytes.first(static_cast<std::size_t>(w)));
            const auto capacity = big_endian(bytes.subspan(static_cast<std::size_t>(w)));
            return check(out.count <= capacity && capacity < largest_content);
        }
        case std_type::kinds::vector: {
            out.address = field(s.begin);
            const auto end = field(s.end), limit = field(s.capacity);
            out.count = (end - out.address) / s.step;
            return check(out.address <= end && end <= limit && limit - out.address < largest_content && (end - out.address) % s.step == 0 && (limit - out.address) % s.step == 0 && (out.address != 0 || limit == 0));
        }
        case std_type::kinds::bit_vector: {
            out.address = field(s.begin);
            const auto end = field(s.end), limit = field(s.capacity);
            const auto first = field(s.begin_bit), last = field(s.end_bit), bits = 8 * s.step;
            out.count = (end - out.address) / s.step * bits + last;
            return check(out.address <= end && end <= limit && limit - out.address < largest_content && (end - out.address) % s.step == 0 && first == 0 && last < bits && (last == 0 || end < limit)
                         && (out.address != 0 || limit == 0));
        }
        case std_type::kinds::array:
            break;
        }
        return out;
    }

    // a vector as the array it has
    static debug_type elements_of(const std_type& s, std::uint64_t count) {
        debug_type t;
        t.kind       = type_kind::array;
        t.target     = s.element;
        t.size       = s.step * count;
        t.dimensions = {count};
        t.is_vector  = true;   // bytes are numbers, and a zero does not end them
        return t;
    }

    text bit_text(const std_type& s, const place& words, std::uint64_t i, bool hex) const {
        const auto bits  = 8 * s.step;
        const auto found = read(words, i / bits * s.step, s.step);
        if (found.what != state::known) return {found.what, {}};
        const bool on = (big_endian(found.bytes) >> (i % bits)) & 1;   // the first one is the lowest
        return {state::known, hex ? (on ? "0x1" : "0x0") : (on ? "true" : "false")};
    }

    text std_text(const std_type& s, const place& p, bool hex, bool inner, int depth) const {
        if (s.kind == std_type::kinds::array) {
            return s.element == 0 ? text{state::known, "{}"} : value_text(s.element, part_of(p, s.begin.offset, s.begin.size), hex, 0, inner, depth + 1);
        }
        const auto at = find_content(s, p);
        if (at.what != state::known) return {at.what, {}};
        place content;
        content.address = at.address;
        if (s.kind == std_type::kinds::string || s.kind == std_type::kinds::shared_string) {
            const auto n     = std::min<std::uint64_t>(at.count, longest_text);
            const auto found = read(content, 0, n);
            if (found.what != state::known) return {found.what, {}};
            std::string out = "\"";
            for (const auto b : found.bytes) add_character(out, std::to_integer<unsigned char>(b), '"');
            return {state::known, out + (n < at.count ? "\"..." : "\"")};
        }
        const auto size = "size " + std::to_string(at.count);
        if (at.count == 0) return {state::known, size};
        if (inner) return {state::known, size + " {...}"};
        if (s.kind == std_type::kinds::vector) {
            const auto all = array_text(elements_of(s, at.count), content, hex, 0, false, depth);
            return {state::known, size + ' ' + (all.what == state::known ? all.value : word_for(all.what))};
        }
        std::string out = size + " {";
        for (std::uint64_t i = 0; i < at.count; ++i) {
            if (i != 0) out += ", ";
            if (out.size() > longest_summary) { out += "..."; break; }
            const auto v = bit_text(s, content, i, hex);
            out += v.what == state::known ? v.value : word_for(v.what);
        }
        return {state::known, out + "}"};
    }

    place follow(const debug_type& pointer, const place& p) const {
        const auto found = read(p, 0, std::min<std::uint64_t>(pointer.size, 8));
        place out;
        out.what = found.what;
        if (found.what == state::known) out.address = big_endian(found.bytes);
        return out;
    }

    static std::function<std::optional<std::uint64_t>(std::uint64_t, unsigned)> words_of(const variable_query& query) {
        return [&query](std::uint64_t address, unsigned size) -> std::optional<std::uint64_t> {
            std::vector<std::byte> bytes(std::min(size, 8u));
            if (!query.memory || !query.memory(address, bytes)) return std::nullopt;
            return big_endian(bytes);
        };
    }

    bool is_open(const std::string& key) const { return query.opened.contains(key); }
    bool is_hex(const std::string& key, bool above) const { return above || query.hexadecimal.contains(key); }

    void add(std::vector<variable_row>& rows, const std::string& parent, std::string name, std::string type, const text& t) const {
        variable_row r;
        r.key = parent.empty() ? name : parent + '/' + name;
        // a variable of an inner block can hide one with the same name
        int same = 1;
        for (const auto unique = r.key; std::any_of(rows.begin(), rows.end(), [&](const auto& other) { return other.key == r.key; });) r.key = unique + '#' + std::to_string(++same);
        r.name  = std::move(name);
        r.type  = std::move(type);
        r.what  = t.what;
        r.value = t.value;
        rows.push_back(std::move(r));
    }

    // adds a row for a value, with what is in it if that is opened
    void add_value(std::vector<variable_row>& rows, const std::string& parent, std::string name, type_id id, const place& p, bool hex_above, int depth) const {
        const auto& t = info.type(id);
        add(rows, parent, std::move(name), t.name.empty() ? "void" : t.name, {});
        auto& r = rows.back();
        const bool hex = is_hex(r.key, hex_above);
        const auto v = value_text(id, p, hex);
        r.what  = v.what;
        r.value = v.value;
        fill(r, id, p, 0, hex, depth);
    }

    void fill(variable_row& r, type_id id, const place& p, std::size_t done, bool hex, int depth) const {
        const auto& t = info.type(id);
        r.is_number = t.kind == type_kind::signed_integer || t.kind == type_kind::unsigned_integer || t.kind == type_kind::character || t.kind == type_kind::enumeration || t.kind == type_kind::structure || t.kind == type_kind::array || t.kind == type_kind::boolean || t.kind == type_kind::floating || t.kind == type_kind::pointer || t.kind == type_kind::reference;
        if (depth > max_depth) return;
        if (t.kind == type_kind::structure && p.what == state::known) {
            if (const auto known = std_type_of(info, id)) return fill_std(r, *known, t, p, hex, depth);
        }
        if (r.what != state::known) return;
        switch (t.kind) {
        case type_kind::reference: {
            const auto to = follow(t, p);
            if (to.what == state::known) fill(r, t.target, to, 0, hex, depth + 1);
            return;
        }
        case type_kind::pointer: {
            const auto to = follow(t, p);
            if (to.what != state::known || !to.address || *to.address == 0) return;
            const auto& target = info.type(t.target);
            if (target.size == 0 || target.kind == type_kind::none || target.kind == type_kind::function || target.kind == type_kind::unknown) return;
            r.can_open = true;
            if (!is_open(r.key)) return;
            if (target.kind == type_kind::structure && !std_type_of(info, t.target)) add_members(r, target, to, hex, depth + 1);
            else add_value(r.children, r.key, "*" + r.name, t.target, to, hex, depth + 1);
            return;
        }
        case type_kind::structure:
            r.can_open = std::any_of(t.members.begin(), t.members.end(), is_shown);
            if (r.can_open && is_open(r.key)) add_members(r, t, p, hex, depth + 1);
            return;
        case type_kind::array:
            if (done < t.dimensions.size()) {
                r.can_open = shape_of(t, done).count != 0;
                if (r.can_open && is_open(r.key)) add_elements(r, id, t, p, done, hex, depth + 1);
            }
            return;
        default:
            return;
        }
    }

    // what it contains, and then its own members
    void fill_std(variable_row& r, const std_type& s, const debug_type& t, const place& p, bool hex, int depth) const {
        r.can_open = true;
        if (!is_open(r.key)) return;
        if (s.kind == std_type::kinds::array) {
            const auto& elements = info.type(s.element);
            if (s.element != 0) add_elements(r, s.element, elements, part_of(p, s.begin.offset, s.begin.size), 0, hex, depth + 1);
        } else if (const auto at = find_content(s, p); at.what == state::known) {
            place content;
            content.address = at.address;
            if (s.kind == std_type::kinds::vector) {
                add_elements(r, s.element, elements_of(s, at.count), content, 0, hex, depth + 1);
            } else if (s.kind == std_type::kinds::bit_vector) {
                in_groups(r, at.count, hex, [&](variable_row& to, std::uint64_t first, std::uint64_t end, bool hex_there) {
                    for (auto i = first; i < end; ++i) {
                        add(to.children, to.key, "[" + std::to_string(i) + "]", "bool", {});
                        auto& row = to.children.back();
                        const auto v = bit_text(s, content, i, is_hex(row.key, hex_there));
                        row.what      = v.what;
                        row.value     = v.value;
                        row.is_number = true;
                    }
                });
            } else {
                add(r.children, r.key, "length", "size_t", {});
                auto& row = r.children.back();
                row.value     = integer_text({}, at.count, 64, is_hex(row.key, hex));
                row.is_number = true;
            }
        }
        add(r.children, r.key, "(raw)", t.name, structure_text(t, p, is_hex(r.key + "/(raw)", hex), false, depth + 1));
        auto& raw = r.children.back();
        raw.can_open  = true;
        raw.is_number = true;
        if (is_open(raw.key)) add_members(raw, t, p, is_hex(raw.key, hex), depth + 1);
    }

    void add_members(variable_row& r, const debug_type& t, const place& p, bool hex, int depth) const {
        for (const auto& m : t.members) {
            if (!is_shown(m)) continue;
            const auto name = m.name.empty() ? std::string("(unnamed)") : m.name;
            if (m.is_static) {
                add_value(r.children, r.key, name, m.type, place_of(info.locate_static(m), info.type(m.type).size), hex, depth);
            } else if (m.bit_size != 0) {
                add(r.children, r.key, name, info.type(m.type).name + " : " + std::to_string(m.bit_size), {});
                auto& row = r.children.back();
                const auto v = bit_field_text(m, t, p, is_hex(row.key, hex));
                row.what      = v.what;
                row.value     = v.value;
                row.is_number = true;
            } else {
                add_value(r.children, r.key, name, m.type, part_of(p, m.offset, info.type(m.type).size), hex, depth);
            }
        }
    }

    void add_elements(variable_row& r, type_id id, const debug_type& t, const place& p, std::size_t done, bool hex, int depth) const {
        const auto s = shape_of(t, done);
        in_groups(r, s.count, hex, [&](variable_row& to, std::uint64_t first, std::uint64_t end, bool hex_there) { add_range(to, id, t, s, p, first, end, done, hex_there, depth); });
    }

    // calls add_some(row, first, end, hex) for the elements that are shown
    template <typename F> void in_groups(variable_row& r, std::uint64_t count, bool hex, const F& add_some) const {
        if (count <= elements_in_a_row) {
            add_some(r, 0, count, hex);
            return;
        }
        // not all of them at once, and the size can be nonsense
        constexpr std::uint64_t most_rows = 1000;
        for (std::uint64_t first = 0; first < count && first / elements_in_a_row < most_rows; first += elements_in_a_row) {
            const auto end = std::min(first + elements_in_a_row, count);
            add(r.children, r.key, "[" + std::to_string(first) + " - " + std::to_string(end - 1) + "]", {}, {});
            auto& row = r.children.back();
            row.can_open  = true;
            row.is_number = true;
            if (is_open(row.key)) add_some(row, first, end, is_hex(row.key, hex));
        }
    }

    void add_range(variable_row& r, type_id id, const debug_type& t, const shape& s, const place& p, std::uint64_t first, std::uint64_t end, std::size_t done, bool hex, int depth) const {
        for (auto i = first; i < end; ++i) {
            const auto name = "[" + std::to_string(i) + "]";
            const auto at   = part_of(p, i * s.step, s.step);
            if (done + 1 >= t.dimensions.size()) {
                add_value(r.children, r.key, name, t.target, at, hex, depth);
                continue;
            }
            auto type = info.type(t.target).name;
            for (std::size_t d = done + 1; d < t.dimensions.size(); ++d) type += "[" + std::to_string(t.dimensions[d]) + "]";
            add(r.children, r.key, name, type, {});
            auto& row = r.children.back();
            const bool row_hex = is_hex(row.key, hex);
            const auto v = array_text(t, at, row_hex, done + 1, false, depth);
            row.what  = v.what;
            row.value = v.value;
            fill(row, id, at, done + 1, row_hex, depth);
        }
    }
};

} // namespace

std::vector<variable_row> variable_rows(const debug_info& info, const frame_state& given, const variable_query& query, std::size_t scope) {
    auto frame = given;
    frame.memory = maker::words_of(query);
    const maker make{info, frame, query};
    std::vector<variable_row> rows;
    const auto functions = info.functions_at(frame.pc);
    if (scope >= functions.size()) return rows;
    for (const auto& v : info.variables_at(frame.pc, scope)) {
        // the name of the function is part of the key, but not of its rows
        const auto size = info.type(v.type).size;
        make.add_value(rows, functions[scope].name, v.name, v.type, make.place_of(info.locate(v, frame), size), false, 0);
        auto& r = rows.back();
        r.line = v.line;
        if (r.what != state::optimized_out || !v.is_argument) continue;
        const auto then = info.locate_at_entry(v, frame);
        if (then.result != value_location::state::known) continue;
        if (const auto t = make.value_text(v.type, make.place_of(then, size), query.hexadecimal.contains(r.key)); t.what == state::known) r.at_entry = t.value;
    }
    return rows;
}

std::optional<variable_row> global_variables_row(const debug_info& info, std::uint64_t address, const variable_query& query) {
    const auto globals = info.globals_at(address);
    if (globals.empty()) return std::nullopt;
    variable_row row;
    row.key      = global_variables_key;
    row.type     = info.source_name(address);
    row.can_open = true;
    if (!query.opened.contains(row.key)) return row;
    frame_state nowhere;
    nowhere.memory = maker::words_of(query);
    const maker make{info, nowhere, query};
    for (const auto& v : globals) {
        // two files can have a variable of the same name each
        make.add_value(row.children, row.key + std::to_string(v.entry), v.name, v.type, make.place_of(info.locate(v, nowhere), info.type(v.type).size), false, 0);
        row.children.back().line = v.line;
    }
    return row;
}

} // namespace opentm::tm_core
