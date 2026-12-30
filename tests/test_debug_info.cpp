#include <tm_core/debug_info.h>
#include <tm_core/elf_symbols.h>
#include <tm_core/source_lookup.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

using namespace opentm::tm_core;

namespace {

const std::string data = std::string(OPENTM_SOURCE_DIR) + "/tests/data/variables-";

debug_info info_of(const std::string& build) {
    debug_info info;
    std::string error;
    const bool ok = info.load(data + build + ".elf", &error);
    INFO(error);
    REQUIRE(ok);
    return info;
}

// a place in the program, as build-variables.sh describes it
struct stop {
    frame_state                           frame;
    std::map<unsigned, std::uint64_t>     registers;
    std::map<std::uint64_t, std::uint8_t> memory;

    explicit stop(const std::string& name) {
        std::ifstream in(data + name + ".stop");
        REQUIRE(in);
        for (std::string line; std::getline(in, line);) {
            std::istringstream words(line);
            std::string what;
            words >> what;
            if (what == "stop") {
                std::uint64_t cfa = 0;
                words >> std::hex >> frame.pc >> cfa;
                frame.cfa = cfa;
            } else if (what == "register") {
                unsigned number = 0;
                words >> number >> std::hex >> registers[number];
            } else if (what == "memory") {
                std::uint64_t at = 0, word = 0;
                words >> std::hex >> at;
                for (; words >> word; at += 8) {
                    for (unsigned i = 0; i < 8; ++i) memory[at + i] = static_cast<std::uint8_t>(word >> (8 * (7 - i)));
                }
            }
        }
        frame.register_value = [this](unsigned number) -> std::optional<std::uint64_t> {
            const auto it = registers.find(number);
            return number < 64 ? std::optional(it == registers.end() ? 0 : it->second) : std::nullopt;
        };
        frame.memory = [this](std::uint64_t address, unsigned size) { return read(address, size); };
    }
    stop(const stop&) = delete;

    std::optional<std::uint64_t> read(std::uint64_t address, std::uint64_t size) const {
        std::uint64_t v = 0;
        for (std::uint64_t i = 0; i < size; ++i) {
            const auto it = memory.find(address + i);
            if (it == memory.end()) return std::nullopt;
            v = (v << 8) | it->second;
        }
        return v;
    }
};

struct program {
    debug_info info;
    stop       at;

    program(const std::string& build, const std::string& place) : info(info_of(build)), at(place) {}

    std::vector<std::string> names(bool arguments) const {
        std::vector<std::string> out;
        for (const auto& v : info.variables_at(at.frame.pc)) {
            if (v.is_argument == arguments) out.push_back(v.name);
        }
        return out;
    }
    // the innermost one of that name
    debug_variable variable(const std::string& name) const {
        const auto all = info.variables_at(at.frame.pc);
        const auto it = std::find_if(all.rbegin(), all.rend(), [&](const auto& v) { return v.name == name; });
        REQUIRE(it != all.rend());
        return *it;
    }
    const debug_type& type(const std::string& name) const { return info.type(variable(name).type); }

    std::uint64_t address(const debug_variable& v) const {
        const auto found = info.locate(v, at.frame);
        REQUIRE(found.result == value_location::state::known);
        REQUIRE(found.parts.size() == 1);
        REQUIRE(found.parts[0].place == value_location::where::memory);
        return found.parts[0].number;
    }
    std::uint64_t raw(const debug_variable& v) const {
        INFO(v.name);
        const auto size = info.type(v.type).size;
        REQUIRE((size > 0 && size <= 8));
        const auto found = info.locate(v, at.frame);
        REQUIRE(found.result == value_location::state::known);
        REQUIRE(found.parts.size() == 1);
        const auto& p = found.parts[0];
        const auto cut = [size](std::uint64_t x) { return size == 8 ? x : x & ((std::uint64_t(1) << (8 * size)) - 1); };
        if (p.place == value_location::where::memory) {
            const auto value = at.read(p.number, size);
            REQUIRE(value);
            return *value;
        }
        if (p.place == value_location::where::constant && !p.bytes.empty()) {
            std::uint64_t x = 0;
            for (const auto b : p.bytes) x = (x << 8) | std::to_integer<std::uint8_t>(b);
            return cut(x);
        }
        if (p.place == value_location::where::constant) return cut(p.number);
        REQUIRE(p.place == value_location::where::in_register);
        const auto x = *at.frame.register_value(static_cast<unsigned>(p.number));
        // a float is in the register as a double
        if (p.number >= 32 && size == 4) return std::bit_cast<std::uint32_t>(static_cast<float>(std::bit_cast<double>(x)));
        return cut(x);
    }
    std::int64_t number(const debug_variable& v) const {
        const auto shift = 64 - 8 * info.type(v.type).size;
        return static_cast<std::int64_t>(raw(v) << shift) >> shift;
    }
    std::int64_t number(const std::string& name) const { return number(variable(name)); }

    std::uint64_t member(const debug_type& t, std::uint64_t base, const std::string& name) const {
        const auto it = std::find_if(t.members.begin(), t.members.end(), [&](const auto& m) { return m.name == name; });
        REQUIRE(it != t.members.end());
        const auto value = at.read(base + it->offset, info.type(it->type).size);
        REQUIRE(value);
        return *value;
    }
};

const debug_type::member& member_of(const debug_type& t, const std::string& name) {
    const auto it = std::find_if(t.members.begin(), t.members.end(), [&](const auto& m) { return m.name == name; });
    INFO(name);
    REQUIRE(it != t.members.end());
    return *it;
}

using strings = std::vector<std::string>;

std::map<std::string, type_id> variables_of(const debug_info& info, const symbol_table& symbols, const std::string& function) {
    std::map<std::string, type_id> out;
    const auto named = functions_named(symbols, function);
    REQUIRE_FALSE(named.empty());
    for (const auto& v : info.variables_at(named[0]->address + 12)) out.emplace(v.name, v.type);
    return out;
}

} // namespace

TEST_CASE("debug info: the variables of an inner block and their values", "[debug_info]") {
    for (const char* build : {"O0", "O0-dwarf4"}) {
        INFO(build);
        const program p(build, "O0-simple");
        CHECK(p.info.has_function(p.at.frame.pc));
        CHECK(p.info.function_name(p.at.frame.pc) == "simple");
        CHECK(p.names(true) == strings{"number", "text", "where", "factor", "on", "paint"});
        // __func__ and such are not there, and the inner "number" comes last
        CHECK(p.names(false) == strings{"small", "letter", "middle", "large", "half", "scaled", "numbers", "grid", "here", "bits", "mixed", "last", "first", "run", "kept", "four", "sum", "i", "square", "number"});

        const auto all = p.info.variables_at(p.at.frame.pc);
        CHECK(p.number(all.front()) == 4);    // the argument
        CHECK(p.number("number") == 1004);    // the one that hides it
        CHECK(p.number("i") == 2);
        CHECK(p.number("square") == 4);
        CHECK(p.number("small") == -3);
        CHECK(p.raw(p.variable("letter")) == 'A');
        CHECK(p.number("middle") == -300);
        CHECK(p.raw(p.variable("large")) == 0x123456789abcdef0u);
        CHECK(std::bit_cast<float>(static_cast<std::uint32_t>(p.raw(p.variable("half")))) == 2.0f);
        CHECK(std::bit_cast<double>(p.raw(p.variable("scaled"))) == 5.0);
        CHECK(std::bit_cast<double>(p.raw(p.variable("factor"))) == 1.25);
        CHECK(p.raw(p.variable("on")) == 1);
        CHECK(p.number("paint") == -2);
        CHECK(p.number("kept") == 11);        // a static one
        CHECK(p.at.read(p.raw(p.variable("text")), 5) == 0x68656c6c6fu);   // hello

        const auto here = p.address(p.variable("here"));
        CHECK(static_cast<std::int32_t>(p.member(p.type("here"), here, "y")) == -4);
        const auto last = p.address(p.variable("last"));
        CHECK(p.member(p.type("first"), p.address(p.variable("first")), "next") == last);
        CHECK(p.member(p.type("last"), last, "value") == 2);
    }
}

TEST_CASE("debug info: variables in registers, and those without a value", "[debug_info]") {
    for (const auto& [build, place] : {std::pair("Og-dwarf4", "Og-simple"), std::pair("O2", "O2-simple"), std::pair("O2-dwarf2", "O2-simple")}) {
        INFO(build);
        const program p(build, place);
        CHECK(p.number(p.info.variables_at(p.at.frame.pc).front()) == 4);
        CHECK(p.number("i") == 2);
        CHECK(p.number("square") == 4);
        CHECK(p.number("small") == -3);   // not stored anywhere
        CHECK(std::bit_cast<float>(static_cast<std::uint32_t>(p.raw(p.variable("half")))) == 2.0f);
        CHECK(p.info.locate(p.variable("i"), p.at.frame).parts[0].place == value_location::where::in_register);
        CHECK(p.info.locate(p.variable("factor"), p.at.frame).result == value_location::state::optimized_out);
    }
}

TEST_CASE("debug info: this and the members of a class", "[debug_info]") {
    for (const auto& [build, place] : {std::pair("O0", "O0-area"), std::pair("O0-dwarf4", "O0-area"), std::pair("Og-dwarf4", "Og-area"), std::pair("O2", "O2-area"), std::pair("O2-dwarf2", "O2-area")}) {
        INFO(build);
        const program p(build, place);
        CHECK(p.info.function_name(p.at.frame.pc) == "area");
        REQUIRE(p.names(true) == strings{"this"});
        const auto self = p.variable("this");
        CHECK(self.is_this);
        CHECK(p.info.type(self.type).kind == type_kind::pointer);
        if (std::string(build).starts_with("O2")) CHECK(p.info.locate(p.variable("result"), p.at.frame).result == value_location::state::optimized_out);   // not yet
        else CHECK(p.number("result") == 42);

        const auto box = p.info.type(p.info.type(self.type).target);
        CHECK(box.kind == type_kind::structure);
        const auto at = p.raw(self);
        CHECK(p.member(box, at, "width_") == 6);
        CHECK(p.member(box, at, "height_") == 7);

        const auto base = member_of(box, "shape");
        CHECK(base.is_base);
        CHECK_FALSE(base.is_virtual);
        const auto shape = p.info.type(base.type);
        CHECK(p.member(shape, at + base.offset, "id_") == 42);
        const auto second = member_of(box, "named");
        CHECK(second.offset == 16);
        const auto label = p.member(p.info.type(second.type), at + second.offset, "label");
        // nobody reads it, so with -O2 it is never written
        if (!std::string(build).starts_with("O2")) CHECK(p.at.read(label, 5) == 0x6120626f78u);   // a box

        const auto count = member_of(shape, "count");
        CHECK(count.is_static);
        const auto found = p.info.locate_static(count);
        REQUIRE(found.result == value_location::state::known);
        CHECK(p.at.read(found.parts[0].number, 4) == 1);
    }
}

TEST_CASE("debug info: types", "[debug_info]") {
    for (const char* build : {"O0", "O0-dwarf4", "O2-dwarf2"}) {
        INFO(build);
        const program p(build, std::string(build).starts_with("O0") ? "O0-simple" : "O2-simple");
        CHECK(p.type("text").name == "const char *");
        CHECK(p.type("text").size == 8);
        CHECK(p.info.type(p.type("text").target).kind == type_kind::character);
        CHECK(p.type("large").name == "u64");   // as in the source
        CHECK(p.type("large").kind == type_kind::unsigned_integer);
        CHECK(p.type("on").kind == type_kind::boolean);
        CHECK(p.type("half").kind == type_kind::floating);
        CHECK(p.type("run").kind == type_kind::pointer);
        CHECK(p.info.type(p.type("run").target).name == "int (int, int)");

        const auto paint = p.type("paint");
        CHECK(paint.kind == type_kind::enumeration);
        REQUIRE(paint.enumerators.size() == 3);
        CHECK(paint.enumerators[1].name == "green");
        CHECK(paint.enumerators[1].value == 5);
        CHECK(static_cast<std::int32_t>(paint.enumerators[2].value) == -2);

        const auto grid = p.type("grid");
        CHECK(grid.kind == type_kind::array);
        CHECK(grid.dimensions == std::vector<std::uint64_t>{2, 3});
        CHECK(grid.name == "short int[2][3]");
        CHECK(grid.size == 12);
        CHECK(p.type("four").is_vector);
        CHECK(p.type("four").name == "vector float");

        const auto next = p.info.type(member_of(p.type("first"), "next").type);
        CHECK(next.name == "node *");
        CHECK(p.info.type(next.target).members.size() == 2);   // refers to itself
        CHECK(member_of(p.type("mixed"), "bytes").offset == 0);

        // ready : 1, mode : 3, level : 12, rest : 16, from the most significant bit on
        const auto bits = p.type("bits");
        CHECK(member_of(bits, "ready").bit_offset == 0);
        CHECK(member_of(bits, "mode").bit_offset == 1);
        CHECK(member_of(bits, "mode").bit_size == 3);
        CHECK(member_of(bits, "level").bit_offset == 4);
        CHECK(member_of(bits, "level").bit_size == 12);
        CHECK(member_of(bits, "rest").bit_offset == 16);
    }
    CHECK(info_of("O0").type(0).name == "void");
}

TEST_CASE("debug info: memory that is needed is asked for", "[debug_info]") {
    program p("O0", "O0-simple");
    p.at.frame.cfa.reset();
    CHECK(p.info.locate(p.variable("i"), p.at.frame).result == value_location::state::not_supported);   // rather than a wrong place
    CHECK(p.number("kept") == 11);   // does not depend on it
    CHECK(p.info.variables_at(0x500).empty());
    CHECK_FALSE(p.info.has_function(0x500));
}

TEST_CASE("debug info: files without it, and damaged ones", "[debug_info]") {
    debug_info info;
    std::string error;
    CHECK_FALSE(info.load(data + "missing.elf", &error));
    CHECK(error.find("cannot open") != std::string::npos);

    std::ifstream in(data + "O2.elf", std::ios::binary);
    std::vector<std::byte> file;
    for (char c; in.get(c);) file.push_back(static_cast<std::byte>(c));
    elf_image elf;
    REQUIRE(elf.parse(file));
    std::uint32_t random = 1;
    const auto next = [&random](std::size_t below) { random = random * 1103515245u + 12345u; return (random >> 8) % below; };
    for (int run = 0; run < 300; ++run) {
        auto damaged = file;
        for (const char* name : {".debug_info", ".debug_abbrev", ".debug_loclists", ".debug_rnglists"}) {
            const auto* section = elf.find_section(name);
            REQUIRE(section);
            damaged[section->offset + next(section->size)] = static_cast<std::byte>(next(256));
        }
        elf_image read;
        REQUIRE(read.parse(damaged));
        if (!info.parse(read)) continue;
        frame_state frame;
        frame.cfa = 0x1000;
        for (frame.pc = 0x10200; frame.pc < 0x10600; frame.pc += 0x40) {
            for (const auto& v : info.variables_at(frame.pc)) {
                info.locate(v, frame);
                info.type(v.type);
            }
        }
    }
    SUCCEED("it came to an end");
}

TEST_CASE("debug info: what a lambda captures, and a union without a name", "[debug_info]") {
    debug_info info;
    REQUIRE(info.load(OPENTM_SOURCE_DIR "/tests/data/names.elf"));
    symbol_table symbols;
    REQUIRE(symbols.load(OPENTM_SOURCE_DIR "/tests/data/names.elf"));
    bool found = false;
    for (const auto& f : symbols.functions()) {
        strings names;
        for (const auto& v : info.variables_at(f.address + f.size / 2)) names.push_back(v.name);
        CHECK(std::find(names.begin(), names.end(), "__closure") == names.end());
        if (std::find(names.begin(), names.end(), "inside") == names.end()) continue;
        found = true;
        CHECK(names == strings{"z", "q", "this", "inside"});
    }
    CHECK(found);
    const auto all = variables_of(info, symbols, "plain");
    CHECK(all.contains("whole"));
    CHECK(all.contains("part"));
}

TEST_CASE("debug info: names of types are written as in C", "[debug_info]") {
    debug_info info;
    REQUIRE(info.load(OPENTM_SOURCE_DIR "/tests/data/names.elf"));
    symbol_table symbols;
    REQUIRE(symbols.load(OPENTM_SOURCE_DIR "/tests/data/names.elf"));
    const auto all = variables_of(info, symbols, "plain");
    const std::map<std::string, std::string> expected{
        {"fixed", "const int[2][3]"}, {"calls", "int (*[3])(int)"}, {"to_calls", "int (*(*)[3])(int)"}, {"to_array", "int (*)[4]"},
        {"pointers", "int *[4]"}, {"words", "const char * const[2]"}, {"to_words", "const char * const *"}, {"constant", "char * const *"},
        {"changing", "volatile int"}, {"maker", "int (*(*)(char))(int)"}, {"same", "int (&)[2][3]"}, {"c", "colour"}, {"to_tail", "tail *"},
    };
    for (const auto& [name, type] : expected) {
        INFO(name);
        REQUIRE(all.contains(name));
        CHECK(info.type(all.at(name)).name == type);
    }
}

TEST_CASE("debug info: a type that is not found is unknown, not void", "[debug_info]") {
    debug_info info;
    REQUIRE(info.load(OPENTM_SOURCE_DIR "/tests/data/names-signatures.elf"));
    symbol_table symbols;
    REQUIRE(symbols.load(OPENTM_SOURCE_DIR "/tests/data/names-signatures.elf"));
    const auto all = variables_of(info, symbols, "plain");
    for (const char* name : {"c", "t"}) {
        INFO(name);
        const auto& type = info.type(all.at(name));
        CHECK(type.kind == type_kind::unknown);
        CHECK(type.name == "?");
        CHECK(type.size == 0);
    }
    CHECK(info.type(all.at("to_tail")).name == "? *");
    CHECK(info.type(all.at("changing")).name == "volatile int");
}
