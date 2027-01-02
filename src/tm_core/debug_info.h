#pragma once

#include "elf_image.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace opentm::tm_core {

// where the type is described in .debug_info; 0 is void
using type_id = std::uint64_t;
// The type is somewhere this does not look, as with -fdebug-types-section. Its kind is unknown, its name "?" and its size 0.
inline constexpr type_id unknown_type = ~type_id{0};

enum class type_kind { none, boolean, character, signed_integer, unsigned_integer, floating, enumeration, pointer, reference, structure, array, function, unknown };

// what a type is, without typedef, const and volatile, but with the name it has in the source
struct debug_type {
    struct member {
        std::string   name;             // of a base class, the name of that class
        type_id       type = 0;
        std::uint64_t offset = 0;       // in bytes
        std::uint32_t bit_offset = 0;   // of a bit field, from the first bit of the structure on
        std::uint32_t bit_size = 0;     // 0 if it is none
        bool          is_base = false;
        bool          is_virtual = false;   // a virtual base class, which has no fixed offset
        bool          is_static = false;    // not in the object
        std::uint64_t entry = 0;            // of a static one, for locate()
    };
    struct enumerator { std::string name; std::int64_t value = 0; };

    type_kind                  kind = type_kind::unknown;
    std::string                name;
    std::string                structure_name;   // of a structure itself, also if name is from a typedef; without the namespace
    std::uint64_t              size = 0;
    type_id                    target = 0;    // of a pointer, a reference, an array or an enumeration
    std::vector<std::uint64_t> dimensions;    // of an array, 0 if not known
    bool                       is_signed = false;       // of an integer, a character or an enumeration
    bool                       is_vector = false;
    bool                       is_incomplete = false;   // only declared here
    std::vector<member>        members;
    std::vector<enumerator>    enumerators;
};

struct debug_variable {
    std::string   name;
    type_id       type = 0;
    std::uint32_t line = 0;
    bool          is_argument = false;
    bool          is_this = false;
    std::uint64_t entry = 0;   // in .debug_info
};

// Registers have their numbers from the ABI: 0 to 31 are r0 to r31, 32 to 63 are f0 to f31, and 77 to 108 are v0 to v31.
// Some compilers use 1124 to 1155 for the vector registers.
constexpr std::optional<unsigned> vector_register(std::uint64_t number) {
    if (number >= 77 && number <= 108) return static_cast<unsigned>(number - 77);
    if (number >= 1124 && number <= 1155) return static_cast<unsigned>(number - 1124);
    return std::nullopt;
}

// What locate() asks for.
struct frame_state {
    std::uint64_t                pc = 0;
    std::optional<std::uint64_t> cfa;   // the stack pointer of the caller
    std::function<std::optional<std::uint64_t>(unsigned number)>                      register_value;
    std::function<std::optional<std::array<std::uint64_t, 2>>(unsigned number)>       vector_value;   // of v0 to v31, by 0 to 31
    std::function<std::optional<std::uint64_t>(std::uint64_t address, unsigned size)> memory;
    // The frame this one was called from, if it is known. Its pc is the last byte of the call, which can be the end of the
    // block it is in, and pc + 1 is where it goes on.
    std::function<const frame_state*()> caller;
};

// A function at an address: the one that is called, or one that the compiler has put into it instead of a call.
struct debug_scope {
    std::string   name;            // as in the source, with that of its class if there is one
    bool          is_inlined = false;
    std::uint64_t line_unit = 0;   // where it is inlined, for line_table::file_name
    std::uint64_t file = 0;
    std::uint32_t line = 0;
    std::uint64_t entry = 0;       // in .debug_info
};

struct value_location {
    enum class state {
        known,
        optimized_out,   // it has no value at this place
        needs_memory,    // ask again when memory() can give needed_size bytes at needed_address
        not_supported,
    };
    enum class where { nowhere, memory, in_register, constant };
    // A part is bit_size bits long, or as long as the whole value if that is 0.
    // - in memory it is there as the program has it, big-endian
    // - in a register, and as a constant in number, it is in the lowest bits. What is above them can be anything, so cut it
    //   to its size, and extend the sign from there. A float in f0 to f31 is kept as a double and has to be converted.
    // - a constant in bytes is as it would be in memory
    // More than one part: the first one has the first bytes of the value.
    struct part {
        where                  place = where::nowhere;
        std::uint64_t          number = 0;    // the address, the register or the value
        std::vector<std::byte> bytes;         // of a constant that is given as such
        std::uint64_t          bit_size = 0;  // 0 for all of it
        std::uint64_t          bit_offset = 0;
    };

    state             result = state::optimized_out;
    std::vector<part> parts;
    std::uint64_t     needed_address = 0;
    unsigned          needed_size = 0;
};

// The variables and types of a program that was built with -g: DWARF 2 to 5, from .debug_info.
class debug_info {
public:
    debug_info() = default;
    debug_info(debug_info&&) = default;
    debug_info& operator=(debug_info&&) = default;

    bool load(const std::string& path, std::string* error = nullptr);
    bool parse(const elf_image& elf, std::string* error = nullptr);

    bool empty() const noexcept { return units_.empty(); }

    // is there a function that is described here
    bool has_function(std::uint64_t address) const;
    // The innermost inlined one first, and the one they are all in last.
    std::vector<debug_scope> functions_at(std::uint64_t address) const;

    // The arguments of one of functions_at(), then its local variables whose block has this address, outer blocks first.
    std::vector<debug_variable> variables_at(std::uint64_t address, std::size_t scope = 0) const;
    value_location locate(const debug_variable& variable, const frame_state& frame) const;
    // What an argument was when the function was called, as far as its caller tells. For one that has no value any more.
    value_location locate_at_entry(const debug_variable& argument, const frame_state& frame) const;

    // the global variables that the source file with this address defines, by name
    std::vector<debug_variable> globals_at(std::uint64_t address) const;
    std::string                 source_name(std::uint64_t address) const;   // of that file, without its directory
    value_location locate_static(const debug_type::member& member) const;

    const debug_type& type(type_id id) const;

    // Where the compiler ran, which names in .debug_line can be relative to. By where the unit's part of it starts.
    std::map<std::uint64_t, std::string> compile_folders() const;

private:
    struct attribute {
        std::uint16_t              name = 0;
        std::uint16_t              form = 0;
        std::uint64_t              number = 0;
        std::span<const std::byte> block;
    };
    struct abbreviation {
        struct field { std::uint16_t name = 0, form = 0; std::int64_t constant = 0; };
        std::uint16_t      tag = 0;
        bool               has_children = false;
        std::vector<field> fields;
    };
    using abbreviations = std::unordered_map<std::uint64_t, abbreviation>;
    using range = std::pair<std::uint64_t, std::uint64_t>;

    struct function {
        std::vector<range> ranges;
        std::uint64_t      entry = 0;
    };
    struct unit {
        std::uint64_t        start = 0, end = 0, first = 0;   // first: its first entry
        std::uint16_t        version = 0;
        std::uint8_t         address_size = 8;
        const abbreviations* names = nullptr;
        std::uint64_t        low_pc = 0, string_offsets = 0, addresses = 0, range_lists = 0, location_lists = 0, lines = 0;
        std::vector<range>   ranges;
        // read when first needed
        bool                                         is_read = false;
        std::vector<function>                        functions;
        std::unordered_map<std::uint64_t, std::uint64_t> definitions;   // of what is declared elsewhere, by declaration
        std::optional<std::vector<debug_variable>>       globals;
    };
    struct entry {
        std::uint64_t          at = 0, next = 0;   // next: the first child, or what follows if it has none
        std::uint16_t          tag = 0;            // 0 at the end of a list of children
        bool                   has_children = false;
        const unit*            in = nullptr;
        std::vector<attribute> attributes;

        const attribute* find(std::uint16_t name) const;
    };

    const abbreviations* abbreviations_at(std::uint64_t offset);
    const unit*          unit_of(std::uint64_t offset) const;
    std::optional<entry> read_entry(const unit& u, std::uint64_t at) const;
    std::optional<entry> read_entry(std::uint64_t at) const;
    // calls back for each child; that one says whether to go on
    void                 children(const entry& parent, const std::function<bool(const entry&)>& each) const;
    std::uint64_t        after(const entry& e) const;

    // also what the entry has from its declaration or, for an inlined function, from the original
    std::optional<std::pair<attribute, const unit*>> inherited(const entry& e, std::uint16_t name) const;
    std::string                  text(const attribute& a, const unit& u) const;
    std::string                  name_of(const entry& e) const;
    std::optional<std::uint64_t> reference(const attribute& a, const unit& u) const;
    type_id                      type_of(const entry& e) const;
    std::uint64_t                address_of(const attribute& a, const unit& u) const;
    std::uint64_t                indexed_address(std::uint64_t index, const unit& u) const;
    std::vector<range>           ranges_of(const entry& e) const;

    const unit&     read_unit(const unit& u) const;
    const function* function_at(std::uint64_t address, const unit** in = nullptr) const;
    void            add_scopes(const entry& parent, std::uint64_t address, int depth, std::vector<entry>& scopes) const;
    std::vector<entry> scopes_at(std::uint64_t address) const;
    void            add_globals(const entry& parent, const std::string& prefix, int depth, std::map<std::uint64_t, std::string>& declared, std::vector<debug_variable>& to) const;
    void            add_variables(const entry& parent, std::uint64_t address, int depth, std::vector<debug_variable>& arguments, std::vector<debug_variable>& locals) const;

    std::optional<std::span<const std::byte>> expression_at(const attribute& a, const unit& u, std::uint64_t pc) const;
    value_location evaluate(std::span<const std::byte> expression, const unit& u, const frame_state& frame, const function* f, int depth) const;
    value_location locate_entry(std::uint64_t at, const frame_state& frame) const;

    // what a register was when the function f of this frame was called
    value_location       value_at_entry(std::uint64_t number, const frame_state& frame, const function& f, int depth) const;
    std::optional<entry> call_site(const entry& parent, std::uint64_t back, int depth) const;
    std::string          identity(const entry& e) const;
    bool                 can_reach_itself(const entry& f) const;

    debug_type  read_type(type_id id, int depth) const;
    std::string type_name(type_id id, int depth) const;
    struct qualifiers { bool is_const = false, is_volatile = false, is_atomic = false; };
    std::string declaration(type_id id, const std::string& inner, qualifiers q, int depth) const;

    std::vector<std::byte> info_, abbrev_, str_, line_str_, str_offsets_, addr_, loc_, loclists_, ranges_, rnglists_;
    std::map<std::uint64_t, abbreviations>          abbreviations_;
    mutable std::vector<unit>                       units_;   // sorted
    mutable std::unordered_map<type_id, debug_type> types_;
};

} // namespace opentm::tm_core
