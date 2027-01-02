#include "debug_info.h"
#include "dwarf_reader.h"
#include "source_lookup.h"

#include <algorithm>
#include <limits>

namespace opentm::tm_core {

namespace {

enum tag : std::uint16_t {
    DW_TAG_array_type = 0x01, DW_TAG_class_type = 0x02, DW_TAG_enumeration_type = 0x04, DW_TAG_formal_parameter = 0x05,
    DW_TAG_lexical_block = 0x0b, DW_TAG_member = 0x0d, DW_TAG_pointer_type = 0x0f, DW_TAG_reference_type = 0x10,
    DW_TAG_compile_unit = 0x11, DW_TAG_structure_type = 0x13, DW_TAG_subroutine_type = 0x15, DW_TAG_typedef = 0x16,
    DW_TAG_union_type = 0x17, DW_TAG_inheritance = 0x1c, DW_TAG_ptr_to_member_type = 0x1f, DW_TAG_subrange_type = 0x21,
    DW_TAG_base_type = 0x24, DW_TAG_const_type = 0x26, DW_TAG_enumerator = 0x28, DW_TAG_subprogram = 0x2e,
    DW_TAG_variable = 0x34, DW_TAG_volatile_type = 0x35, DW_TAG_restrict_type = 0x37, DW_TAG_unspecified_type = 0x3b,
    DW_TAG_rvalue_reference_type = 0x42, DW_TAG_atomic_type = 0x47, DW_TAG_inlined_subroutine = 0x1d, DW_TAG_namespace = 0x39,
    DW_TAG_call_site = 0x48, DW_TAG_call_site_parameter = 0x49, DW_TAG_GNU_call_site = 0x4109, DW_TAG_GNU_call_site_parameter = 0x410a,
};

enum attribute_name : std::uint16_t {
    DW_AT_location = 0x02, DW_AT_name = 0x03, DW_AT_byte_size = 0x0b, DW_AT_bit_offset = 0x0c, DW_AT_bit_size = 0x0d,
    DW_AT_low_pc = 0x11, DW_AT_high_pc = 0x12, DW_AT_const_value = 0x1c, DW_AT_upper_bound = 0x2f,
    DW_AT_abstract_origin = 0x31, DW_AT_artificial = 0x34, DW_AT_count = 0x37, DW_AT_data_member_location = 0x38,
    DW_AT_decl_line = 0x3b, DW_AT_declaration = 0x3c, DW_AT_encoding = 0x3e, DW_AT_external = 0x3f, DW_AT_frame_base = 0x40,
    DW_AT_specification = 0x47, DW_AT_type = 0x49, DW_AT_virtuality = 0x4c, DW_AT_ranges = 0x55, DW_AT_signature = 0x69, DW_AT_data_bit_offset = 0x6b,
    DW_AT_str_offsets_base = 0x72, DW_AT_addr_base = 0x73, DW_AT_rnglists_base = 0x74, DW_AT_loclists_base = 0x8c,
    DW_AT_GNU_vector = 0x2107, DW_AT_stmt_list = 0x10, DW_AT_comp_dir = 0x1b, DW_AT_call_file = 0x58, DW_AT_call_line = 0x59, DW_AT_linkage_name = 0x6e,
    DW_AT_MIPS_linkage_name = 0x2007, DW_AT_call_all_calls = 0x7a, DW_AT_call_all_source_calls = 0x7b, DW_AT_call_all_tail_calls = 0x7c,
    DW_AT_call_return_pc = 0x7d, DW_AT_call_value = 0x7e, DW_AT_call_origin = 0x7f, DW_AT_call_tail_call = 0x82,
    DW_AT_GNU_call_site_value = 0x2111, DW_AT_GNU_tail_call = 0x2115, DW_AT_GNU_all_tail_call_sites = 0x2116,
    DW_AT_GNU_all_call_sites = 0x2117, DW_AT_GNU_all_source_call_sites = 0x2118,
};

enum form : std::uint16_t {
    DW_FORM_addr = 0x01, DW_FORM_block2 = 0x03, DW_FORM_block4 = 0x04, DW_FORM_data2 = 0x05, DW_FORM_data4 = 0x06,
    DW_FORM_data8 = 0x07, DW_FORM_string = 0x08, DW_FORM_block = 0x09, DW_FORM_block1 = 0x0a, DW_FORM_data1 = 0x0b,
    DW_FORM_flag = 0x0c, DW_FORM_sdata = 0x0d, DW_FORM_strp = 0x0e, DW_FORM_udata = 0x0f, DW_FORM_ref_addr = 0x10,
    DW_FORM_ref1 = 0x11, DW_FORM_ref2 = 0x12, DW_FORM_ref4 = 0x13, DW_FORM_ref8 = 0x14, DW_FORM_ref_udata = 0x15,
    DW_FORM_indirect = 0x16, DW_FORM_sec_offset = 0x17, DW_FORM_exprloc = 0x18, DW_FORM_flag_present = 0x19,
    DW_FORM_strx = 0x1a, DW_FORM_addrx = 0x1b, DW_FORM_ref_sup4 = 0x1c, DW_FORM_strp_sup = 0x1d, DW_FORM_data16 = 0x1e,
    DW_FORM_line_strp = 0x1f, DW_FORM_ref_sig8 = 0x20, DW_FORM_implicit_const = 0x21, DW_FORM_loclistx = 0x22,
    DW_FORM_rnglistx = 0x23, DW_FORM_ref_sup8 = 0x24, DW_FORM_strx1 = 0x25, DW_FORM_strx2 = 0x26, DW_FORM_strx3 = 0x27,
    DW_FORM_strx4 = 0x28, DW_FORM_addrx1 = 0x29, DW_FORM_addrx2 = 0x2a, DW_FORM_addrx3 = 0x2b, DW_FORM_addrx4 = 0x2c,
    DW_FORM_GNU_ref_alt = 0x1f20, DW_FORM_GNU_strp_alt = 0x1f21,
};

constexpr int max_depth = 64;   // only damaged files are nested deeper, or refer to themselves

std::uint64_t number_of(dwarf_reader& r, unsigned size) {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < size; ++i) v = (v << 8) | r.u8();
    return v;
}

std::span<const std::byte> bytes_of(dwarf_reader& r, std::uint64_t size) {
    if (!r.ok(size)) { r.at = r.d.size(); return {}; }
    const auto block = r.d.subspan(r.at, size);
    r.at += size;
    return block;
}

std::string text_at(std::span<const std::byte> section, std::uint64_t at) {
    dwarf_reader r{section, static_cast<std::size_t>(at)};
    return r.cstr();
}

std::int64_t sign_extended(std::uint64_t v, unsigned bytes) {
    if (bytes == 0 || bytes >= 8) return static_cast<std::int64_t>(v);
    const auto shift = 64 - 8 * bytes;
    return static_cast<std::int64_t>(v << shift) >> shift;
}

bool is_block(std::uint16_t f) {
    return f == DW_FORM_exprloc || f == DW_FORM_block || f == DW_FORM_block1 || f == DW_FORM_block2 || f == DW_FORM_block4 || f == DW_FORM_data16;
}

bool covers(const std::vector<std::pair<std::uint64_t, std::uint64_t>>& ranges, std::uint64_t address) {
    return std::any_of(ranges.begin(), ranges.end(), [address](const auto& r) { return address >= r.first && address < r.second; });
}

bool is_structure(std::uint16_t t) { return t == DW_TAG_structure_type || t == DW_TAG_class_type || t == DW_TAG_union_type; }

} // namespace

const debug_info::attribute* debug_info::entry::find(std::uint16_t name) const {
    for (const auto& a : attributes) {
        if (a.name == name) return &a;
    }
    return nullptr;
}

bool debug_info::load(const std::string& path, std::string* error) {
    elf_image elf;
    if (!elf.load(path, error)) return false;
    return parse(elf, error);
}

bool debug_info::parse(const elf_image& elf, std::string* error) {
    *this = {};
    const auto take = [&](const char* name) {
        const auto data = elf.section_data(name);
        return std::vector<std::byte>(data.begin(), data.end());
    };
    info_        = take(".debug_info");
    abbrev_      = take(".debug_abbrev");
    str_         = take(".debug_str");
    line_str_    = take(".debug_line_str");
    str_offsets_ = take(".debug_str_offsets");
    addr_        = take(".debug_addr");
    loc_         = take(".debug_loc");
    loclists_    = take(".debug_loclists");
    ranges_      = take(".debug_ranges");
    rnglists_    = take(".debug_rnglists");
    if (info_.empty() || abbrev_.empty()) {
        if (error) *error = "this image has no .debug_info, so it was built without -g";
        return false;
    }

    dwarf_reader r{info_};
    while (r.ok(11)) {
        unit u;
        u.start = r.at;
        const auto length = r.be32();
        if (length == 0 || length >= 0xfffffff0u || !r.ok(length)) break;   // 64-bit DWARF is not used on the PS3
        u.end = r.at + length;
        u.version = r.be16();
        std::uint64_t names = 0;
        if (u.version >= 5) {
            const auto kind = r.u8();
            u.address_size = r.u8();
            names = r.be32();
            if (kind == 2 || kind == 6) r.at += 12;        // a type unit: signature and offset
            else if (kind == 4 || kind == 5) r.at += 8;    // a split one
        } else {
            names = r.be32();
            u.address_size = r.u8();
        }
        u.first = r.at;
        r.at = static_cast<std::size_t>(u.end);
        if (u.version < 2 || u.version > 5 || (u.address_size != 4 && u.address_size != 8) || u.first >= u.end) continue;
        u.names = abbreviations_at(names);

        const auto root = read_entry(u, u.first);
        if (!root) continue;
        const auto base = [&](std::uint16_t name) { const auto* a = root->find(name); return a ? a->number : 0; };
        u.string_offsets = base(DW_AT_str_offsets_base);
        u.addresses      = base(DW_AT_addr_base);
        u.range_lists    = base(DW_AT_rnglists_base);
        u.location_lists = base(DW_AT_loclists_base);
        u.lines          = base(DW_AT_stmt_list);
        if (const auto* low = root->find(DW_AT_low_pc)) u.low_pc = address_of(*low, u);
        auto described = *root;
        described.in = &u;
        u.ranges = ranges_of(described);
        units_.push_back(std::move(u));
    }
    if (units_.empty()) {
        if (error) *error = "nothing in .debug_info that can be read";
        return false;
    }
    return true;
}

std::map<std::uint64_t, std::string> debug_info::compile_folders() const {
    std::map<std::uint64_t, std::string> out;
    for (const auto& u : units_) {
        const auto root = read_entry(u, u.first);
        if (!root) continue;
        const auto* lines  = root->find(DW_AT_stmt_list);
        const auto* folder = root->find(DW_AT_comp_dir);
        if (lines && folder) out.try_emplace(lines->number, text(*folder, u));
    }
    return out;
}

const debug_info::abbreviations* debug_info::abbreviations_at(std::uint64_t offset) {
    const auto [it, is_new] = abbreviations_.try_emplace(offset);
    if (!is_new) return &it->second;
    dwarf_reader r{abbrev_, static_cast<std::size_t>(offset)};
    while (r.ok()) {
        const auto code = r.uleb();
        if (code == 0) break;
        abbreviation a;
        a.tag = static_cast<std::uint16_t>(r.uleb());
        a.has_children = r.u8() != 0;
        while (r.ok()) {
            abbreviation::field f;
            f.name = static_cast<std::uint16_t>(r.uleb());
            f.form = static_cast<std::uint16_t>(r.uleb());
            if (f.form == DW_FORM_implicit_const) f.constant = r.sleb();
            if (f.name == 0 && f.form == 0) break;
            a.fields.push_back(f);
        }
        it->second.emplace(code, std::move(a));
    }
    return &it->second;
}

const debug_info::unit* debug_info::unit_of(std::uint64_t offset) const {
    auto it = std::upper_bound(units_.begin(), units_.end(), offset, [](std::uint64_t o, const unit& u) { return o < u.start; });
    if (it == units_.begin()) return nullptr;
    --it;
    return offset >= it->first && offset < it->end ? &*it : nullptr;
}

std::optional<debug_info::entry> debug_info::read_entry(std::uint64_t at) const {
    const auto* u = unit_of(at);
    return u ? read_entry(*u, at) : std::nullopt;
}

std::optional<debug_info::entry> debug_info::read_entry(const unit& u, std::uint64_t at) const {
    if (at < u.first || at >= u.end || !u.names) return std::nullopt;
    dwarf_reader r{std::span(info_).first(static_cast<std::size_t>(u.end)), static_cast<std::size_t>(at)};
    entry e;
    e.at = at;
    e.in = &u;
    const auto code = r.uleb();
    if (code == 0) {
        e.next = r.at;
        return e;
    }
    const auto known = u.names->find(code);
    if (known == u.names->end()) return std::nullopt;
    e.tag = known->second.tag;
    e.has_children = known->second.has_children;
    e.attributes.reserve(known->second.fields.size());

    for (const auto& f : known->second.fields) {
        attribute a{f.name, f.form, 0, {}};
        for (int i = 0; a.form == DW_FORM_indirect && i < 4; ++i) a.form = static_cast<std::uint16_t>(r.uleb());
        switch (a.form) {
        case DW_FORM_addr:           a.number = number_of(r, u.address_size); break;
        case DW_FORM_data1: case DW_FORM_ref1: case DW_FORM_flag: case DW_FORM_strx1: case DW_FORM_addrx1:
                                     a.number = r.u8(); break;
        case DW_FORM_data2: case DW_FORM_ref2: case DW_FORM_strx2: case DW_FORM_addrx2:
                                     a.number = r.be16(); break;
        case DW_FORM_strx3: case DW_FORM_addrx3:
                                     a.number = number_of(r, 3); break;
        case DW_FORM_data4: case DW_FORM_ref4: case DW_FORM_strx4: case DW_FORM_addrx4: case DW_FORM_strp: case DW_FORM_line_strp:
        case DW_FORM_sec_offset: case DW_FORM_ref_sup4: case DW_FORM_strp_sup: case DW_FORM_GNU_ref_alt: case DW_FORM_GNU_strp_alt:
                                     a.number = r.be32(); break;
        case DW_FORM_data8: case DW_FORM_ref8: case DW_FORM_ref_sig8: case DW_FORM_ref_sup8:
                                     a.number = r.be64(); break;
        case DW_FORM_ref_addr:       a.number = number_of(r, u.version == 2 ? u.address_size : 4); break;
        case DW_FORM_udata: case DW_FORM_ref_udata: case DW_FORM_strx: case DW_FORM_addrx: case DW_FORM_loclistx: case DW_FORM_rnglistx:
                                     a.number = r.uleb(); break;
        case DW_FORM_sdata:          a.number = static_cast<std::uint64_t>(r.sleb()); break;
        case DW_FORM_implicit_const: a.number = static_cast<std::uint64_t>(f.constant); break;
        case DW_FORM_flag_present:   a.number = 1; break;
        case DW_FORM_string:         a.number = r.at; while (r.ok() && r.u8() != 0) {} break;
        case DW_FORM_block1:         a.block = bytes_of(r, r.u8()); break;
        case DW_FORM_block2:         a.block = bytes_of(r, r.be16()); break;
        case DW_FORM_block4:         a.block = bytes_of(r, r.be32()); break;
        case DW_FORM_block: case DW_FORM_exprloc:
                                     a.block = bytes_of(r, r.uleb()); break;
        case DW_FORM_data16:         a.block = bytes_of(r, 16); break;
        default:                     return std::nullopt;   // how long it is is not known, so nor where the next one is
        }
        e.attributes.push_back(a);
    }
    e.next = r.at;
    return e;
}

std::uint64_t debug_info::after(const entry& e) const {
    if (!e.has_children) return e.next;
    auto at = e.next;
    for (int open = 1; open > 0;) {
        const auto child = read_entry(*e.in, at);
        if (!child) return e.in->end;
        at = child->next;
        if (child->tag == 0) --open;
        else if (child->has_children) ++open;
    }
    return at;
}

void debug_info::children(const entry& parent, const std::function<bool(const entry&)>& each) const {
    if (!parent.has_children) return;
    for (auto at = parent.next;;) {
        const auto child = read_entry(*parent.in, at);
        if (!child || child->tag == 0 || !each(*child)) return;
        at = after(*child);
    }
}

std::optional<std::uint64_t> debug_info::reference(const attribute& a, const unit& u) const {
    switch (a.form) {
    case DW_FORM_ref1: case DW_FORM_ref2: case DW_FORM_ref4: case DW_FORM_ref8: case DW_FORM_ref_udata: return u.start + a.number;
    case DW_FORM_ref_addr: return a.number;
    default:               return std::nullopt;
    }
}

std::optional<std::pair<debug_info::attribute, const debug_info::unit*>> debug_info::inherited(const entry& e, std::uint16_t name) const {
    auto now = e;
    for (int i = 0; i < 8; ++i) {
        if (const auto* a = now.find(name)) return std::pair(*a, now.in);
        const auto* from = now.find(DW_AT_abstract_origin);
        if (!from) from = now.find(DW_AT_specification);
        if (!from) break;
        const auto at = reference(*from, *now.in);
        auto next = at ? read_entry(*at) : std::nullopt;
        if (!next) break;
        now = std::move(*next);
    }
    return std::nullopt;
}

std::string debug_info::text(const attribute& a, const unit& u) const {
    switch (a.form) {
    case DW_FORM_string:    return text_at(info_, a.number);
    case DW_FORM_strp:      return text_at(str_, a.number);
    case DW_FORM_line_strp: return text_at(line_str_, a.number);
    case DW_FORM_strx: case DW_FORM_strx1: case DW_FORM_strx2: case DW_FORM_strx3: case DW_FORM_strx4: {
        if (a.number > str_offsets_.size()) return {};
        dwarf_reader r{str_offsets_, static_cast<std::size_t>(u.string_offsets + 4 * a.number)};
        return r.ok(4) ? text_at(str_, r.be32()) : std::string();
    }
    default: return {};
    }
}

std::string debug_info::name_of(const entry& e) const {
    const auto a = inherited(e, DW_AT_name);
    return a ? text(a->first, *a->second) : std::string();
}

type_id debug_info::type_of(const entry& e) const {
    const auto a = inherited(e, DW_AT_type);
    return a ? reference(a->first, *a->second).value_or(unknown_type) : 0;   // such as one that is only known by its signature
}

std::uint64_t debug_info::indexed_address(std::uint64_t index, const unit& u) const {
    if (index > addr_.size()) return 0;
    dwarf_reader r{addr_, static_cast<std::size_t>(u.addresses + index * u.address_size)};
    return r.ok(u.address_size) ? number_of(r, u.address_size) : 0;
}

std::uint64_t debug_info::address_of(const attribute& a, const unit& u) const {
    switch (a.form) {
    case DW_FORM_addrx: case DW_FORM_addrx1: case DW_FORM_addrx2: case DW_FORM_addrx3: case DW_FORM_addrx4: return indexed_address(a.number, u);
    default: return a.number;
    }
}

std::vector<debug_info::range> debug_info::ranges_of(const entry& e) const {
    std::vector<range> out;
    const auto add = [&out](std::uint64_t from, std::uint64_t to) { if (from < to) out.emplace_back(from, to); };
    const auto& u = *e.in;
    const auto* list = e.find(DW_AT_ranges);
    if (!list) {
        const auto *low = e.find(DW_AT_low_pc), *high = e.find(DW_AT_high_pc);
        if (!low || !high) return out;
        const auto from = address_of(*low, u);
        const bool is_address = high->form == DW_FORM_addr || high->form == DW_FORM_addrx || (high->form >= DW_FORM_addrx1 && high->form <= DW_FORM_addrx4);
        add(from, is_address ? address_of(*high, u) : from + high->number);
        return out;
    }

    auto base = u.low_pc;
    if (u.version < 5) {
        dwarf_reader r{ranges_, static_cast<std::size_t>(list->number)};
        const auto last = u.address_size == 8 ? std::numeric_limits<std::uint64_t>::max() : 0xffffffffu;
        while (r.ok(2 * u.address_size)) {
            const auto from = number_of(r, u.address_size), to = number_of(r, u.address_size);
            if (from == 0 && to == 0) break;
            if (from == last) base = to;
            else add(base + from, base + to);
        }
        return out;
    }

    auto at = list->number;
    if (list->form == DW_FORM_rnglistx) {
        if (at > rnglists_.size()) return out;
        dwarf_reader r{rnglists_, static_cast<std::size_t>(u.range_lists + 4 * at)};
        at = u.range_lists + r.be32();
    }
    dwarf_reader r{rnglists_, static_cast<std::size_t>(at)};
    while (r.ok()) {
        switch (r.u8()) {
        case 1: base = indexed_address(r.uleb(), u); break;
        case 2: { const auto from = indexed_address(r.uleb(), u); add(from, indexed_address(r.uleb(), u)); break; }
        case 3: { const auto from = indexed_address(r.uleb(), u); add(from, from + r.uleb()); break; }
        case 4: { const auto from = r.uleb(); add(base + from, base + r.uleb()); break; }
        case 5: base = number_of(r, u.address_size); break;
        case 6: { const auto from = number_of(r, u.address_size); add(from, number_of(r, u.address_size)); break; }
        case 7: { const auto from = number_of(r, u.address_size); add(from, from + r.uleb()); break; }
        default: return out;
        }
    }
    return out;
}

const debug_info::unit& debug_info::read_unit(const unit& known) const {
    auto& u = units_[static_cast<std::size_t>(&known - units_.data())];
    if (u.is_read) return u;
    u.is_read = true;
    for (auto at = u.first; at < u.end;) {
        const auto e = read_entry(u, at);
        if (!e) break;
        at = e->next;
        if (e->tag == DW_TAG_subprogram) {
            if (auto ranges = ranges_of(*e); !ranges.empty()) u.functions.push_back({std::move(ranges), e->at});
        } else if (e->tag == DW_TAG_variable) {
            const auto* declared = e->find(DW_AT_specification);
            if (const auto of = declared ? reference(*declared, u) : std::nullopt) u.definitions.emplace(*of, e->at);
        }
    }
    return u;
}

const debug_info::function* debug_info::function_at(std::uint64_t address, const unit** in) const {
    for (const auto& known : units_) {
        if (!known.ranges.empty() && !covers(known.ranges, address)) continue;
        const auto& u = read_unit(known);
        for (const auto& f : u.functions) {
            if (!covers(f.ranges, address)) continue;
            if (in) *in = &u;
            return &f;
        }
    }
    return nullptr;
}

bool debug_info::has_function(std::uint64_t address) const { return function_at(address) != nullptr; }

void debug_info::add_scopes(const entry& parent, std::uint64_t address, int depth, std::vector<entry>& scopes) const {
    if (depth > max_depth) return;
    children(parent, [&](const entry& e) {
        if ((e.tag != DW_TAG_lexical_block && e.tag != DW_TAG_inlined_subroutine) || !covers(ranges_of(e), address)) return true;
        if (e.tag == DW_TAG_inlined_subroutine) scopes.push_back(e);
        add_scopes(e, address, depth + 1, scopes);
        return false;
    });
}

std::vector<debug_info::entry> debug_info::scopes_at(std::uint64_t address) const {
    std::vector<entry> scopes;
    const auto* f = function_at(address);
    const auto e = f ? read_entry(f->entry) : std::nullopt;
    if (!e) return scopes;
    scopes.push_back(*e);
    add_scopes(*e, address, 0, scopes);
    std::reverse(scopes.begin(), scopes.end());
    return scopes;
}

std::vector<debug_scope> debug_info::functions_at(std::uint64_t address) const {
    std::vector<debug_scope> out;
    for (const auto& e : scopes_at(address)) {
        debug_scope s;
        auto linked = inherited(e, DW_AT_linkage_name);
        if (!linked) linked = inherited(e, DW_AT_MIPS_linkage_name);
        const auto readable = linked ? plain_name(text(linked->first, *linked->second)) : std::nullopt;
        s.name = readable && !readable->empty() ? *readable : name_of(e);
        s.is_inlined = e.tag == DW_TAG_inlined_subroutine;
        s.line_unit  = e.in->lines;
        if (const auto* a = e.find(DW_AT_call_file)) s.file = a->number;
        if (const auto* a = e.find(DW_AT_call_line)) s.line = static_cast<std::uint32_t>(a->number);
        s.entry = e.at;
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<debug_variable> debug_info::variables_at(std::uint64_t address, std::size_t scope) const {
    std::vector<debug_variable> arguments, locals;
    if (const auto scopes = scopes_at(address); scope < scopes.size()) add_variables(scopes[scope], address, 0, arguments, locals);
    // GCC gives those of an inlined function in any order, but the function itself has them as in the source
    const auto place = [this](const debug_variable& v) {
        const auto e = read_entry(v.entry);
        const auto* origin = e ? e->find(DW_AT_abstract_origin) : nullptr;
        return origin ? reference(*origin, *e->in).value_or(v.entry) : v.entry;
    };
    std::stable_sort(arguments.begin(), arguments.end(), [&](const auto& a, const auto& b) { return place(a) < place(b); });
    arguments.insert(arguments.end(), std::make_move_iterator(locals.begin()), std::make_move_iterator(locals.end()));
    return arguments;
}

void debug_info::add_variables(const entry& parent, std::uint64_t address, int depth, std::vector<debug_variable>& arguments, std::vector<debug_variable>& locals) const {
    if (depth > max_depth) return;
    children(parent, [&](const entry& e) {
        if (e.tag == DW_TAG_lexical_block) {
            if (covers(ranges_of(e), address)) add_variables(e, address, depth + 1, arguments, locals);
        } else if (e.tag == DW_TAG_formal_parameter || e.tag == DW_TAG_variable) {
            if (e.find(DW_AT_declaration)) return true;   // "extern" in a function
            debug_variable v;
            v.name = name_of(e);
            v.type = type_of(e);
            v.is_argument = e.tag == DW_TAG_formal_parameter;
            const auto artificial = inherited(e, DW_AT_artificial);
            v.is_this = v.is_argument && artificial && v.name == "this";
            // What a lambda captures and the members of a union without a name are artificial as well, but they are in the source.
            const bool is_internal = v.name.starts_with("__") || v.name.find('.') != std::string::npos;   // __closure, D.1234
            if (v.name.empty() || (artificial && is_internal)) return true;
            if (const auto line = inherited(e, DW_AT_decl_line)) v.line = static_cast<std::uint32_t>(line->first.number);
            v.entry = e.at;
            (v.is_argument ? arguments : locals).push_back(std::move(v));
        }
        return true;
    });
}

void debug_info::add_globals(const entry& parent, const std::string& prefix, int depth, std::map<std::uint64_t, std::string>& declared, std::vector<debug_variable>& to) const {
    if (depth > max_depth) return;
    children(parent, [&](const entry& e) {
        const bool is_space = e.tag == DW_TAG_namespace, is_class = is_structure(e.tag);
        if (is_space || is_class) {
            const auto name = name_of(e);
            if (name != "std" && !name.starts_with("__")) add_globals(e, name.empty() ? prefix : prefix + name + "::", depth + 1, declared, to);
            return true;
        }
        if (e.tag != DW_TAG_variable && !(is_structure(parent.tag) && e.find(DW_AT_external))) return true;
        const auto name = name_of(e);
        if (name.empty() || name.starts_with("__") || name.find('.') != std::string::npos) return true;   // from the compiler
        if (e.find(DW_AT_declaration)) {
            declared.emplace(e.at, prefix + name);   // it can be defined further down
            return true;
        }
        debug_variable v;
        v.name = prefix + name;
        if (const auto* of = e.find(DW_AT_specification)) {
            const auto at = reference(*of, *e.in);
            if (const auto it = at ? declared.find(*at) : declared.end(); it != declared.end()) v.name = it->second;
        }
        const auto* location = e.find(DW_AT_location);
        const bool is_there = location ? is_block(location->form) && !location->block.empty() : e.find(DW_AT_const_value) != nullptr;
        if (!is_there) return true;
        v.type = type_of(e);
        if (const auto line = inherited(e, DW_AT_decl_line)) v.line = static_cast<std::uint32_t>(line->first.number);
        v.entry = e.at;
        // the linker has thrown it away
        const auto place = locate_entry(e.at, {});
        const bool is_gone = place.parts.size() == 1 && place.parts[0].place == value_location::where::memory && place.parts[0].number < 0x1000;
        if (!is_gone) to.push_back(std::move(v));
        return true;
    });
}

std::vector<debug_variable> debug_info::globals_at(std::uint64_t address) const {
    const unit* in = nullptr;
    if (!function_at(address, &in)) return {};
    auto& u = units_[static_cast<std::size_t>(in - units_.data())];
    if (!u.globals) {
        std::vector<debug_variable> found;
        std::map<std::uint64_t, std::string> declared;
        if (const auto root = read_entry(u, u.first)) add_globals(*root, {}, 0, declared, found);
        std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        u.globals = std::move(found);
    }
    return *u.globals;
}

std::string debug_info::source_name(std::uint64_t address) const {
    const unit* in = nullptr;
    const auto root = function_at(address, &in) ? read_entry(*in, in->first) : std::nullopt;
    const auto path = root ? name_of(*root) : std::string();
    return path.substr(path.find_last_of("/\\") + 1);
}

// Two entries are for the same function if this is the same: one can be the declaration in another source file.
std::string debug_info::identity(const entry& e) const {
    for (const auto name : {DW_AT_linkage_name, DW_AT_MIPS_linkage_name, DW_AT_name}) {
        if (const auto a = inherited(e, name)) return text(a->first, *a->second);
    }
    return {};
}

std::optional<debug_info::entry> debug_info::call_site(const entry& parent, std::uint64_t back, int depth) const {
    std::optional<entry> found;
    if (depth > max_depth) return found;
    children(parent, [&](const entry& e) {
        if (e.tag == DW_TAG_call_site || e.tag == DW_TAG_GNU_call_site) {
            const auto* a = e.find(e.tag == DW_TAG_call_site ? DW_AT_call_return_pc : DW_AT_low_pc);
            if (a && address_of(*a, *e.in) == back) found = e;
        } else if (e.tag == DW_TAG_lexical_block || e.tag == DW_TAG_inlined_subroutine) {
            found = call_site(e, back, depth + 1);
        }
        return !found;
    });
    return found;
}

// A function that ends with a jump to another one can be entered again by such a jump. Then the call that is on the stack
// is not the one that set its arguments. True as well if that is not known.
bool debug_info::can_reach_itself(const entry& f) const {
    bool is_described = false;
    for (const auto name : {DW_AT_call_all_calls, DW_AT_call_all_source_calls, DW_AT_call_all_tail_calls, DW_AT_GNU_all_call_sites, DW_AT_GNU_all_source_call_sites, DW_AT_GNU_all_tail_call_sites}) {
        is_described = is_described || f.find(name);
    }
    if (!is_described) return true;
    bool jumps = false;
    const std::function<void(const entry&, int)> look = [&](const entry& parent, int depth) {
        if (depth > max_depth) return;
        children(parent, [&](const entry& e) {
            if (e.find(DW_AT_call_tail_call) || e.find(DW_AT_GNU_tail_call)) jumps = true;
            else if (e.tag == DW_TAG_lexical_block || e.tag == DW_TAG_inlined_subroutine) look(e, depth + 1);
            return !jumps;
        });
    };
    look(f, 0);
    return jumps;
}

value_location debug_info::value_at_entry(std::uint64_t number, const frame_state& frame, const function& f, int depth) const {
    using state = value_location::state;
    const value_location unknown;   // the function does not have it any more, so it is optimized out
    const auto called  = read_entry(f.entry);
    const auto* caller = frame.caller ? frame.caller() : nullptr;
    const auto* from   = caller ? function_at(caller->pc) : nullptr;
    const auto calling = from ? read_entry(from->entry) : std::nullopt;
    if (!called || !calling || depth > 16 || can_reach_itself(*called)) return unknown;

    const auto site = call_site(*calling, caller->pc + 1, 0);
    if (!site) return unknown;
    // it must be a call of this function, and not of one that has jumped here
    const auto* origin = site->find(site->tag == DW_TAG_call_site ? DW_AT_call_origin : DW_AT_abstract_origin);
    const auto at      = origin ? reference(*origin, *site->in) : std::nullopt;
    const auto meant   = at ? read_entry(*at) : std::nullopt;
    if (!meant || (meant->at != called->at && (identity(*meant).empty() || identity(*meant) != identity(*called)))) return unknown;

    auto found = unknown;
    children(*site, [&](const entry& e) {
        if (e.tag != DW_TAG_call_site_parameter && e.tag != DW_TAG_GNU_call_site_parameter) return true;
        const auto* place = e.find(DW_AT_location);
        const auto* value = e.find(e.tag == DW_TAG_call_site_parameter ? DW_AT_call_value : DW_AT_GNU_call_site_value);
        if (!place || !value || place->block.size() != 1 || std::to_integer<std::uint64_t>(place->block[0]) != 0x50 + number) return true;
        // the expression gives the value itself, not where it is
        found = evaluate(value->block, *e.in, *caller, from, depth + 1);
        if (found.result != state::known) return false;
        const auto& p = found.parts.front();
        if (found.parts.size() != 1 || p.bit_size != 0 || !p.bytes.empty() || (p.place != value_location::where::memory && p.place != value_location::where::constant)) found = unknown;
        else found.parts.front().place = value_location::where::constant;
        return false;
    });
    return found;
}

value_location debug_info::locate_at_entry(const debug_variable& argument, const frame_state& frame) const {
    const auto e  = argument.is_argument ? read_entry(argument.entry) : std::nullopt;
    const auto* f = e ? function_at(frame.pc) : nullptr;
    const auto* location = f ? e->find(DW_AT_location) : nullptr;
    if (!location) return {};
    const auto expression = expression_at(*location, *e->in, f->ranges.front().first);
    if (!expression || expression->size() != 1) return {};
    const auto op = std::to_integer<unsigned>((*expression)[0]);
    if (op < 0x50 || op > 0x6f) return {};
    // that of an inlined function is not in the register it has when the outer one is called
    bool is_own = false;
    if (const auto called = read_entry(f->entry)) children(*called, [&](const entry& c) { is_own = is_own || c.at == e->at; return !is_own; });
    return is_own ? value_at_entry(op - 0x50u, frame, *f, 0) : value_location{};
}

value_location debug_info::locate(const debug_variable& variable, const frame_state& frame) const { return locate_entry(variable.entry, frame); }

value_location debug_info::locate_static(const debug_type::member& member) const {
    const auto* known = unit_of(member.entry);
    if (!known) return {};
    const auto& u = read_unit(*known);
    const auto defined = u.definitions.find(member.entry);
    auto found = locate_entry(defined == u.definitions.end() ? member.entry : defined->second, {});
    // without a definition it is in another source file, which is not looked for
    if (found.result == value_location::state::optimized_out && defined == u.definitions.end()) found.result = value_location::state::not_supported;
    return found;
}

value_location debug_info::locate_entry(std::uint64_t at, const frame_state& frame) const {
    value_location out;
    const auto e = read_entry(at);
    if (!e) return out;
    const auto* location = e->find(DW_AT_location);
    if (const auto constant = location ? std::nullopt : inherited(*e, DW_AT_const_value)) {
        value_location::part p;
        p.place = value_location::where::constant;
        const auto& a = constant->first;
        if (is_block(a.form)) p.bytes.assign(a.block.begin(), a.block.end());
        else if (a.form == DW_FORM_string || a.form == DW_FORM_strp || a.form == DW_FORM_line_strp) {
            for (const char c : text(a, *constant->second)) p.bytes.push_back(static_cast<std::byte>(c));
            p.bytes.push_back(std::byte{0});
        } else p.number = a.number;
        out.result = value_location::state::known;
        out.parts.push_back(std::move(p));
        return out;
    }
    if (!location) return out;
    const auto expression = expression_at(*location, *e->in, frame.pc);
    if (!expression) return out;
    return evaluate(*expression, *e->in, frame, function_at(frame.pc), 0);
}

// The expression itself, or the one from a location list that is for this address.
std::optional<std::span<const std::byte>> debug_info::expression_at(const attribute& a, const unit& u, std::uint64_t pc) const {
    if (is_block(a.form)) return a.block;

    auto base = u.low_pc;
    if (u.version < 5) {
        dwarf_reader r{loc_, static_cast<std::size_t>(a.number)};
        const auto last = u.address_size == 8 ? std::numeric_limits<std::uint64_t>::max() : 0xffffffffu;
        while (r.ok(2 * u.address_size)) {
            const auto from = number_of(r, u.address_size), to = number_of(r, u.address_size);
            if (from == 0 && to == 0) break;
            if (from == last) { base = to; continue; }
            const auto expression = bytes_of(r, r.be16());
            if (pc >= base + from && pc < base + to) return expression;
        }
        return std::nullopt;
    }

    auto at = a.number;
    if (a.form == DW_FORM_loclistx) {
        if (at > loclists_.size()) return std::nullopt;
        dwarf_reader r{loclists_, static_cast<std::size_t>(u.location_lists + 4 * at)};
        at = u.location_lists + r.be32();
    }
    dwarf_reader r{loclists_, static_cast<std::size_t>(at)};
    std::optional<std::span<const std::byte>> otherwise;
    while (r.ok()) {
        std::uint64_t from = 0, to = 0;
        switch (r.u8()) {
        case 1: base = indexed_address(r.uleb(), u); continue;
        case 2: from = indexed_address(r.uleb(), u); to = indexed_address(r.uleb(), u); break;
        case 3: from = indexed_address(r.uleb(), u); to = from + r.uleb(); break;
        case 4: from = base + r.uleb(); to = base + r.uleb(); break;
        case 5: otherwise = bytes_of(r, r.uleb()); continue;
        case 6: base = number_of(r, u.address_size); continue;
        case 7: from = number_of(r, u.address_size); to = number_of(r, u.address_size); break;
        case 8: from = number_of(r, u.address_size); to = from + r.uleb(); break;
        case 9: r.uleb(); r.uleb(); continue;   // from GCC, for several places at the same address
        default: return otherwise;
        }
        const auto expression = bytes_of(r, r.uleb());
        if (pc >= from && pc < to) return expression;
    }
    return otherwise;
}

value_location debug_info::evaluate(std::span<const std::byte> expression, const unit& u, const frame_state& frame, const function* f, int depth) const {
    using state = value_location::state;
    using where = value_location::where;
    value_location out;
    const auto end_with = [](state s) { value_location v; v.result = s; return v; };
    if (expression.empty()) return out;
    if (depth > 16) return end_with(state::not_supported);   // a caller can have a value from its own caller

    dwarf_reader r{expression};
    std::vector<std::uint64_t> stack;
    value_location::part now;   // what the next DW_OP_piece is about
    bool has_place = false;

    const auto pop = [&] { if (stack.empty()) return std::uint64_t(0); const auto v = stack.back(); stack.pop_back(); return v; };
    const auto finish = [&] {
        if (has_place) return true;
        if (stack.empty()) return false;
        now.place = where::memory;
        now.number = pop();
        has_place = true;
        return true;
    };

    for (int steps = 0; r.ok(); ++steps) {
        if (steps > 1000 || stack.size() > 256) return end_with(state::not_supported);
        const auto op = r.u8();

        if (op >= 0x30 && op <= 0x4f) { stack.push_back(op - 0x30u); continue; }   // DW_OP_lit
        if ((op >= 0x50 && op <= 0x6f) || op == 0x90) {                              // DW_OP_reg, regx
            now.place = where::in_register;
            now.number = op == 0x90 ? r.uleb() : op - 0x50u;
            has_place = true;
            continue;
        }
        if ((op >= 0x70 && op <= 0x8f) || op == 0x92) {                              // DW_OP_breg, bregx
            const auto number = op == 0x92 ? static_cast<unsigned>(r.uleb()) : op - 0x70u;
            const auto offset = r.sleb();
            const auto value = frame.register_value ? frame.register_value(number) : std::nullopt;
            if (!value) return end_with(state::not_supported);
            stack.push_back(*value + static_cast<std::uint64_t>(offset));
            continue;
        }

        switch (op) {
        case 0x03: stack.push_back(number_of(r, u.address_size)); break;    // addr
        case 0x06: case 0x94: {                                             // deref, deref_size
            const unsigned size = op == 0x06 ? u.address_size : r.u8();
            if (stack.empty() || size == 0 || size > 8) return end_with(state::not_supported);
            const auto address = pop();
            const auto value = frame.memory ? frame.memory(address, size) : std::nullopt;
            if (!value) {
                auto v = end_with(state::needs_memory);
                v.needed_address = address;
                v.needed_size = size;
                return v;
            }
            stack.push_back(*value);
            break;
        }
        case 0x08: stack.push_back(r.u8()); break;
        case 0x09: stack.push_back(static_cast<std::uint64_t>(sign_extended(r.u8(), 1))); break;
        case 0x0a: stack.push_back(r.be16()); break;
        case 0x0b: stack.push_back(static_cast<std::uint64_t>(sign_extended(r.be16(), 2))); break;
        case 0x0c: stack.push_back(r.be32()); break;
        case 0x0d: stack.push_back(static_cast<std::uint64_t>(sign_extended(r.be32(), 4))); break;
        case 0x0e: case 0x0f: stack.push_back(r.be64()); break;
        case 0x10: stack.push_back(r.uleb()); break;
        case 0x11: stack.push_back(static_cast<std::uint64_t>(r.sleb())); break;
        case 0x12: case 0x14: case 0x15: {                                  // dup, over, pick
            const std::size_t index = op == 0x12 ? 0 : op == 0x14 ? 1 : r.u8();
            if (index >= stack.size()) return end_with(state::not_supported);
            stack.push_back(stack[stack.size() - 1 - index]);
            break;
        }
        case 0x13: pop(); break;
        case 0x16: if (stack.size() < 2) return end_with(state::not_supported);
                   std::swap(stack[stack.size() - 1], stack[stack.size() - 2]); break;
        case 0x17: if (stack.size() < 3) return end_with(state::not_supported);
                   std::rotate(stack.end() - 3, stack.end() - 1, stack.end()); break;
        case 0x19: { const auto v = static_cast<std::int64_t>(pop()); stack.push_back(v < 0 ? 0 - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v)); break; }
        case 0x1f: stack.push_back(0 - pop()); break;
        case 0x20: stack.push_back(~pop()); break;
        case 0x23: stack.push_back(pop() + r.uleb()); break;                // plus_uconst
        case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x21: case 0x22: case 0x24: case 0x25: case 0x26: case 0x27:
        case 0x29: case 0x2a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: {
            if (stack.size() < 2) return end_with(state::not_supported);
            const auto b = pop(), a = pop();
            const auto sa = static_cast<std::int64_t>(a), sb = static_cast<std::int64_t>(b);
            std::uint64_t v = 0;
            switch (op) {
            case 0x1a: v = a & b; break;
            case 0x1b: if (b == 0 || (sb == -1 && sa == std::numeric_limits<std::int64_t>::min())) return end_with(state::not_supported);
                       v = static_cast<std::uint64_t>(sa / sb); break;
            case 0x1c: v = a - b; break;
            case 0x1d: if (b == 0) return end_with(state::not_supported); v = a % b; break;
            case 0x1e: v = a * b; break;
            case 0x21: v = a | b; break;
            case 0x22: v = a + b; break;
            case 0x24: v = b < 64 ? a << b : 0; break;
            case 0x25: v = b < 64 ? a >> b : 0; break;
            case 0x26: v = static_cast<std::uint64_t>(sa >> std::min<std::uint64_t>(b, 63)); break;
            case 0x27: v = a ^ b; break;
            case 0x29: v = a == b; break;
            case 0x2a: v = sa >= sb; break;
            case 0x2b: v = sa > sb; break;
            case 0x2c: v = sa <= sb; break;
            case 0x2d: v = sa < sb; break;
            case 0x2e: v = a != b; break;
            default: break;
            }
            stack.push_back(v);
            break;
        }
        case 0x28: case 0x2f: {                                             // bra, skip
            const auto offset = sign_extended(r.be16(), 2);
            if (op == 0x28 && pop() == 0) break;
            const auto to = static_cast<std::int64_t>(r.at) + offset;
            if (to < 0 || to > static_cast<std::int64_t>(expression.size())) return end_with(state::not_supported);
            r.at = static_cast<std::size_t>(to);
            break;
        }
        case 0x91: {                                                        // fbreg
            const auto offset = r.sleb();
            const auto e = f ? read_entry(f->entry) : std::nullopt;
            const auto* attribute = e ? e->find(DW_AT_frame_base) : nullptr;
            const auto base = attribute ? expression_at(*attribute, *e->in, frame.pc) : std::nullopt;
            if (!base) return end_with(state::not_supported);
            const auto at = evaluate(*base, *e->in, frame, nullptr, depth + 1);
            if (at.result != state::known) return at.result == state::needs_memory ? at : end_with(state::not_supported);
            auto address = at.parts.front().number;
            if (at.parts.front().place == where::in_register) {
                const auto value = frame.register_value ? frame.register_value(static_cast<unsigned>(address)) : std::nullopt;
                if (!value) return end_with(state::not_supported);
                address = *value;
            }
            stack.push_back(address + static_cast<std::uint64_t>(offset));
            break;
        }
        case 0x93: case 0x9d: {                                             // piece, bit_piece
            finish();   // nothing before it: this part is optimized out
            now.bit_size = op == 0x93 ? 8 * r.uleb() : r.uleb();
            now.bit_offset = op == 0x9d ? r.uleb() : 0;
            out.parts.push_back(std::move(now));
            now = {};
            has_place = false;
            break;
        }
        case 0x96: case 0xf0: break;                                        // nop, GNU_uninit
        case 0x9c:                                                          // call_frame_cfa
            if (!frame.cfa) return end_with(state::not_supported);
            stack.push_back(*frame.cfa);
            break;
        case 0x9e:                                                          // implicit_value
        {
            const auto bytes = bytes_of(r, r.uleb());
            now.place = where::constant;
            now.bytes.assign(bytes.begin(), bytes.end());
            has_place = true;
            break;
        }
        case 0x9f:                                                          // stack_value
            if (stack.empty()) return end_with(state::not_supported);
            now.place = where::constant;
            now.number = pop();
            has_place = true;
            break;
        case 0xa1: case 0xfb: stack.push_back(indexed_address(r.uleb(), u)); break;   // addrx
        case 0xa2: case 0xfc: stack.push_back(indexed_address(r.uleb(), u)); break;   // constx
        case 0xa3: case 0xf3: {                                             // entry_value: what a register was when the function was called
            const auto what = bytes_of(r, r.uleb());
            if (!f || what.size() != 1 || std::to_integer<unsigned>(what[0]) < 0x50 || std::to_integer<unsigned>(what[0]) > 0x6f) return end_with(state::optimized_out);
            const auto value = value_at_entry(std::to_integer<unsigned>(what[0]) - 0x50u, frame, *f, depth + 1);
            if (value.result != state::known) return value;
            stack.push_back(value.parts.front().number);
            break;
        }
        default:              return end_with(state::not_supported);
        }
    }

    if (out.parts.empty() || has_place || !stack.empty()) {
        if (!finish()) return end_with(state::not_supported);
        out.parts.push_back(std::move(now));
    }
    const bool any = std::any_of(out.parts.begin(), out.parts.end(), [](const auto& p) { return p.place != where::nowhere; });
    out.result = any ? state::known : state::optimized_out;
    return out;
}

const debug_type& debug_info::type(type_id id) const {
    const auto it = types_.find(id);
    if (it != types_.end()) return it->second;
    return types_.emplace(id, read_type(id, 0)).first->second;
}

std::string debug_info::type_name(type_id id, int depth) const { return declaration(id, {}, {}, depth); }

// As in C, from the inside out: inner is what stands where the name would be, such as (*)[4], and the type goes around it.
std::string debug_info::declaration(type_id id, const std::string& inner, qualifiers q, int depth) const {
    const auto around = [&](std::string name) {
        if (q.is_atomic)   name.insert(0, "_Atomic ");
        if (q.is_volatile) name.insert(0, "volatile ");
        if (q.is_const)    name.insert(0, "const ");
        return name + (inner.empty() || inner[0] == '[' ? "" : " ") + inner;
    };
    if (id == 0) return around("void");
    const auto e = depth < 24 ? read_entry(id) : std::nullopt;   // a name that long is of no use
    if (!e) return around("?");
    const auto target = type_of(*e);
    if (e->tag == DW_TAG_array_type && e->find(DW_AT_GNU_vector)) return around("vector " + type_name(target, depth + 1));   // GCC has a strange name for it
    if (auto name = name_of(*e); !name.empty()) return around(std::move(name));
    if (e->find(DW_AT_signature)) return around("?");

    const auto pointer = [&](std::string mark) {
        if (q.is_const)    mark += " const";
        if (q.is_volatile) mark += " volatile";
        if (q.is_atomic)   mark += " _Atomic";
        const bool apart = mark.size() > 2 && !inner.empty() && (inner[0] == '*' || inner[0] == '&');
        return declaration(target, mark + (apart ? " " : "") + inner, {}, depth + 1);
    };
    // int (*)[4] is a pointer to an array, int *[4] an array of pointers
    const auto in_brackets = [&] { return !inner.empty() && (inner[0] == '*' || inner[0] == '&') ? "(" + inner + ")" : inner; };
    switch (e->tag) {
    case DW_TAG_pointer_type:          return pointer("*");
    case DW_TAG_reference_type:        return pointer("&");
    case DW_TAG_rvalue_reference_type: return pointer("&&");
    case DW_TAG_const_type:            q.is_const = true;    return declaration(target, inner, q, depth + 1);
    case DW_TAG_volatile_type:         q.is_volatile = true; return declaration(target, inner, q, depth + 1);
    case DW_TAG_atomic_type:           q.is_atomic = true;   return declaration(target, inner, q, depth + 1);
    case DW_TAG_restrict_type:         return declaration(target, inner, q, depth + 1);
    case DW_TAG_array_type: {
        std::string counts;
        for (const auto n : read_type(id, depth + 1).dimensions) counts += n ? "[" + std::to_string(n) + "]" : "[]";
        return declaration(target, in_brackets() + (counts.empty() ? "[]" : counts), q, depth + 1);   // const is for the elements
    }
    case DW_TAG_subroutine_type: {
        std::string arguments;
        children(*e, [&](const entry& c) {
            if (c.tag == DW_TAG_formal_parameter) arguments += (arguments.empty() ? "" : ", ") + type_name(type_of(c), depth + 6);
            return arguments.size() < 500;
        });
        return declaration(target, in_brackets() + "(" + arguments + ")", {}, depth + 1);
    }
    case DW_TAG_structure_type:   return around("struct {...}");
    case DW_TAG_class_type:       return around("class {...}");
    case DW_TAG_union_type:       return around("union {...}");
    case DW_TAG_enumeration_type: return around("enum {...}");
    default:                      return around("?");
    }
}

debug_type debug_info::read_type(type_id id, int depth) const {
    debug_type t;
    if (id == 0) {
        t.kind = type_kind::none;
        t.name = "void";
        return t;
    }
    const auto e = depth < max_depth ? read_entry(id) : std::nullopt;
    if (!e) {
        t.name = "?";
        return t;
    }

    const auto& u = *e->in;
    const auto number = [&](const entry& from, std::uint16_t name) -> std::optional<std::uint64_t> {
        const auto* a = from.find(name);
        return a && !is_block(a->form) ? std::optional(a->number) : std::nullopt;
    };
    if (e->tag != DW_TAG_array_type || depth == 0) t.name = type_name(id, depth);   // the name of an array asks for its dimensions
    t.size = number(*e, DW_AT_byte_size).value_or(0);
    if (e->find(DW_AT_signature) && name_of(*e).empty()) return t;   // only says that the type is somewhere else

    switch (e->tag) {
    case DW_TAG_typedef: case DW_TAG_const_type: case DW_TAG_volatile_type: case DW_TAG_restrict_type: case DW_TAG_atomic_type: {
        auto name = std::move(t.name);
        t = read_type(type_of(*e), depth + 1);
        t.name = std::move(name);
        return t;
    }
    case DW_TAG_base_type:
        switch (number(*e, DW_AT_encoding).value_or(0)) {
        case 0x02:            t.kind = type_kind::boolean; break;
        case 0x04:            t.kind = type_kind::floating; break;
        case 0x05:            t.kind = type_kind::signed_integer; t.is_signed = true; break;
        case 0x07:            t.kind = type_kind::unsigned_integer; break;
        case 0x06:            t.kind = type_kind::character; t.is_signed = true; break;
        case 0x08: case 0x10: t.kind = type_kind::character; break;   // plain char is unsigned on the PPU
        default:              break;
        }
        break;
    case DW_TAG_pointer_type: case DW_TAG_reference_type: case DW_TAG_rvalue_reference_type:
        t.kind = e->tag == DW_TAG_pointer_type ? type_kind::pointer : type_kind::reference;
        t.target = type_of(*e);
        if (t.size == 0) t.size = u.address_size;
        break;
    case DW_TAG_subroutine_type:
        t.kind = type_kind::function;
        break;
    case DW_TAG_enumeration_type:
        t.kind = type_kind::enumeration;
        t.target = type_of(*e);
        children(*e, [&](const entry& c) {
            const auto* value = c.tag == DW_TAG_enumerator ? c.find(DW_AT_const_value) : nullptr;
            if (value) t.enumerators.push_back({name_of(c), static_cast<std::int64_t>(value->number)});
            return true;
        });
        // older versions do not say what it is made of
        t.is_signed = t.target != 0 ? read_type(t.target, depth + 1).is_signed
                                    : std::any_of(t.enumerators.begin(), t.enumerators.end(), [](const auto& v) { return v.value < 0; });
        break;
    case DW_TAG_array_type:
        t.kind = type_kind::array;
        t.target = type_of(*e);
        t.is_vector = e->find(DW_AT_GNU_vector) != nullptr;
        children(*e, [&](const entry& c) {
            if (c.tag != DW_TAG_subrange_type) return true;
            const auto known = [&](std::uint16_t name) { const auto* a = c.find(name); return a && !is_block(a->form) && !reference(*a, u); };   // not from a variable
            t.dimensions.push_back(known(DW_AT_count) ? *number(c, DW_AT_count) : known(DW_AT_upper_bound) ? *number(c, DW_AT_upper_bound) + 1 : 0);
            return true;
        });
        if (t.size == 0 && !t.dimensions.empty()) {
            t.size = read_type(t.target, depth + 1).size;
            for (const auto n : t.dimensions) t.size *= n;
        }
        break;
    case DW_TAG_ptr_to_member_type: case DW_TAG_unspecified_type:
        break;
    default:
        if (!is_structure(e->tag)) break;
        t.kind = type_kind::structure;
        t.structure_name = name_of(*e);
        t.is_incomplete = e->find(DW_AT_declaration) != nullptr;
        children(*e, [&](const entry& c) {
            const bool is_static = c.tag == DW_TAG_variable || (c.tag == DW_TAG_member && c.find(DW_AT_external) && c.find(DW_AT_declaration));
            if (c.tag != DW_TAG_member && c.tag != DW_TAG_inheritance && !is_static) return true;
            debug_type::member m;
            m.type = type_of(c);
            m.is_base = c.tag == DW_TAG_inheritance;
            m.name = m.is_base ? type_name(m.type, depth + 1) : name_of(c);
            m.is_virtual = m.is_base && number(c, DW_AT_virtuality).value_or(0) != 0;
            m.is_static = is_static;
            m.entry = c.at;
            if (const auto* at = c.find(DW_AT_data_member_location)) {
                if (!is_block(at->form)) m.offset = at->number;
                else if (!m.is_virtual) {
                    dwarf_reader r{at->block};
                    if (r.u8() == 0x23) m.offset = r.uleb();   // DW_OP_plus_uconst, before DWARF 4
                }
            }
            m.bit_size = static_cast<std::uint32_t>(number(c, DW_AT_bit_size).value_or(0));
            if (m.bit_size != 0) {
                // both count from the most significant bit, as the console is big-endian
                const auto from_start = number(c, DW_AT_data_bit_offset);
                m.bit_offset = static_cast<std::uint32_t>(from_start ? *from_start : 8 * m.offset + number(c, DW_AT_bit_offset).value_or(0));
                m.offset = m.bit_offset / 8;
            }
            t.members.push_back(std::move(m));
            return true;
        });
        break;
    }
    return t;
}

} // namespace opentm::tm_core
