#include "recorded_stop.h"

#include <tm_core/elf_symbols.h>
#include <tm_core/variable_rows.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <string>

using namespace opentm::tm_core;

namespace {

struct rows_of {
    debug_info                info;
    recorded_stop             at;
    variable_query            query;
    std::vector<variable_row> rows;

    rows_of(const std::string& build, const std::string& place) : at(OPENTM_SOURCE_DIR "/tests/data/variables-" + place + ".stop") {
        REQUIRE(info.load(OPENTM_SOURCE_DIR "/tests/data/variables-" + build + ".elf"));
        query.memory = [this](std::uint64_t address, std::span<std::byte> bytes) {
            for (std::size_t i = 0; i < bytes.size(); ++i) {
                const auto b = at.read(address + i, 1);
                if (!b) return false;
                bytes[i] = static_cast<std::byte>(*b);
            }
            return true;
        };
        make();
    }
    void make() { rows = variable_rows(info, at.frame, query); }

    static const variable_row& in(const std::vector<variable_row>& where, const std::string& name) {
        const auto it = std::find_if(where.begin(), where.end(), [&](const auto& r) { return r.name == name; });
        INFO(name);
        REQUIRE(it != where.end());
        return *it;
    }
    const variable_row& operator[](const std::string& name) const { return in(rows, name); }
    void open(const std::string& key) { query.opened.insert(key); make(); }
};

std::vector<std::string> values(const std::vector<variable_row>& rows) {
    std::vector<std::string> out;
    for (const auto& r : rows) out.push_back(r.name + "=" + (r.what == variable_row::state::known ? r.value : "?"));
    return out;
}

using strings = std::vector<std::string>;

} // namespace

TEST_CASE("variable rows: a value is shown by its type", "[variable_rows]") {
    for (const char* build : {"O0", "O0-dwarf4"}) {
        INFO(build);
        const rows_of r(build, "O0-simple");
        CHECK(r["small"].value == "-3");
        CHECK(r["letter"].value == "65 'A'");
        CHECK(r["middle"].value == "-300");
        CHECK(r["large"].value == "1311768467463790320");
        CHECK(r["half"].value == "2");
        CHECK(r["factor"].value == "1.25");
        CHECK(r["on"].value == "true");
        CHECK(r["paint"].value == "blue");
        CHECK(r["text"].value.ends_with(" \"hello\""));
        CHECK(r["numbers"].value == "{1, 2, 3, 4, 4}");
        CHECK(r["grid"].value == "{{1, 2, 3}, {4, 5, 6}}");
        CHECK(r["here"].value == "{x = 4, y = -4, weight = 1.5}");
        CHECK(r["bits"].value == "{ready = 1, mode = 5, level = -100, rest = 48879}");
        CHECK(r["four"].value == "{1, 2, 3, 4}");
        CHECK(r["here"].type == "point");
        CHECK(r["here"].can_open);
        CHECK(r["here"].children.empty());
        CHECK_FALSE(r["small"].can_open);
        CHECK_FALSE(r["run"].can_open);   // a function

        // the argument, and the one that hides it
        CHECK(r.rows.front().value == "4");
        CHECK(r.rows.back().name == "number");
        CHECK(r.rows.back().value == "1004");
        CHECK(r.rows.back().key != r.rows.front().key);
    }
}

TEST_CASE("variable rows: what is opened has rows of its own", "[variable_rows]") {
    rows_of r("O0", "O0-simple");
    r.open("simple/first");
    CHECK(rows_of::in(r["first"].children, "value").value == "1");
    r.open("simple/first/next");   // a pointer to a structure shows the members right away
    CHECK(values(rows_of::in(r["first"].children, "next").children) == strings{"value=2", "next=0x0"});
    CHECK_FALSE(rows_of::in(rows_of::in(r["first"].children, "next").children, "next").can_open);

    r.open("simple/grid");
    CHECK(values(r["grid"].children) == strings{"[0]={1, 2, 3}", "[1]={4, 5, 6}"});
    CHECK(r["grid"].children[1].type == "short int[3]");
    r.open("simple/grid/[1]");
    CHECK(values(r["grid"].children[1].children) == strings{"[0]=4", "[1]=5", "[2]=6"});

    r.open("simple/bits");
    CHECK(values(r["bits"].children) == strings{"ready=1", "mode=5", "level=-100", "rest=48879"});
    CHECK(r["bits"].children[2].type == "int : 12");
    r.open("simple/text");
    CHECK(values(r["text"].children) == strings{"*text=104 'h'"});

    r.query.hexadecimal = {"simple/bits", "simple/middle"};
    r.make();
    CHECK(r["middle"].value == "0xfed4");
    CHECK(values(r["bits"].children) == strings{"ready=0x1", "mode=0x5", "level=0xf9c", "rest=0xbeef"});
    CHECK(r["small"].value == "-3");
}

TEST_CASE("variable rows: this has the members of the class", "[variable_rows]") {
    for (const auto& [build, place] : {std::pair("O0", "O0-area"), std::pair("Og-dwarf4", "Og-area"), std::pair("O2-dwarf2", "O2-area")}) {
        INFO(build);
        rows_of r(build, place);
        REQUIRE_FALSE(r.rows.empty());
        CHECK(r.rows[0].name == "this");
        CHECK(r.rows[0].can_open);
        CHECK(r.rows[0].children.empty());   // not opened at first
        r.open("box::area/this");
        const auto& members = r.rows[0].children;
        REQUIRE(members.size() == 5);
        CHECK(members[0].name == "shape");   // the base classes
        CHECK(members[1].name == "named");
        CHECK(members[2].name == "width_");
        CHECK(members[2].value == "6");
        CHECK(members[4].value == "{x = 1, y = 2, weight = 0.5}");
        r.open("box::area/this/shape");
        CHECK(values(r.rows[0].children[0].children) == strings{"count=1", "id_=42"});   // without the pointer to the vtable
    }
}

TEST_CASE("variable rows: values that are not there", "[variable_rows]") {
    rows_of r("O2", "O2-simple");
    CHECK(r["factor"].what == variable_row::state::optimized_out);
    CHECK(r["square"].value == "4");   // in a register
    CHECK(r["bits"].value == "{ready = 1, mode = 5, level = -100, rest = 48879}");   // nowhere but in the debug information

    rows_of without("O0", "O0-simple");
    without.query.memory = [](std::uint64_t, std::span<std::byte>) { return false; };
    without.make();
    CHECK(without["small"].what == variable_row::state::not_readable);
    without.at.frame.pc = 0x500;
    without.make();
    CHECK(without.rows.empty());
}

TEST_CASE("variable rows: captured variables, and types that are somewhere else", "[variable_rows]") {
    // all memory is zero but for the pointer to what the lambda captured, and that is this and q
    const auto rows_in = [](const std::string& program, const std::string& a_variable, const std::set<std::string>& opened) {
        const auto path = OPENTM_SOURCE_DIR "/tests/data/" + program + ".elf";
        debug_info   info;
        symbol_table symbols;
        REQUIRE(info.load(path));
        REQUIRE(symbols.load(path));
        frame_state frame;
        frame.cfa = 0xd0001000;
        variable_query query;
        query.opened = opened;
        query.memory = [](std::uint64_t address, std::span<std::byte> bytes) {
            const std::map<std::uint64_t, std::uint8_t> memory{{0xd0001034, 0xd0}, {0xd0001036, 0x20}, {0xd0002004, 0xd0}, {0xd0002006, 0x30}, {0xd000200b, 7}, {0xd0003003, 5}};
            for (std::size_t i = 0; i < bytes.size(); ++i) {
                const auto it = memory.find(address + i);
                bytes[i] = static_cast<std::byte>(it == memory.end() ? 0 : it->second);
            }
            return true;
        };
        for (const auto& f : symbols.functions()) {
            frame.pc = f.address + f.size / 2;
            auto rows = variable_rows(info, frame, query);
            if (std::any_of(rows.begin(), rows.end(), [&](const auto& r) { return r.name == a_variable; })) return rows;
        }
        return std::vector<variable_row>{};
    };
    const auto closed = rows_in("names", "inside", {});
    CHECK(values(closed) == strings{"z=0", "q=7", "this=0xd0003000", "inside=0"});
    REQUIRE(closed.size() == 4);
    CHECK(closed[2].can_open);
    const auto open = rows_in("names", "inside", {closed[2].key});
    REQUIRE(open.size() == 4);
    CHECK(values(open[2].children) == strings{"m=5"});

    const auto unknown = rows_in("names-signatures", "to_tail", {});
    const auto c = rows_of::in(unknown, "c");
    CHECK(c.what == variable_row::state::not_available);
    CHECK(c.type == "?");
    CHECK_FALSE(c.can_open);
    CHECK(rows_of::in(unknown, "to_tail").value == "0x0");
}

TEST_CASE("variable rows: the debug information says what is signed, not the name of the type", "[variable_rows]") {
    for (const char* build : {"signs", "signs-dwarf2"}) {
        INFO(build);
        const auto path = std::string(OPENTM_SOURCE_DIR "/tests/data/") + build + ".elf";
        debug_info   info;
        symbol_table symbols;
        REQUIRE(info.load(path));
        REQUIRE(symbols.load(path));
        REQUIRE(symbols.functions().size() == 1);
        const auto& f = symbols.functions()[0];
        frame_state frame;
        frame.pc  = f.address + f.size / 2;
        frame.cfa = 0xd0001000;
        frame.register_value = [](unsigned) { return std::optional<std::uint64_t>(0xd0000f00); };
        variable_query query;
        query.opened = {"start_here/paint"};
        query.memory = [](std::uint64_t, std::span<std::byte> bytes) { std::fill(bytes.begin(), bytes.end(), std::byte{0xc8}); return true; };
        const auto rows = variable_rows(info, frame, query);
        const auto value = [&](const char* name) { return rows_of::in(rows, name).value; };
        CHECK(value("written") == "200");
        CHECK(value("byte") == "200");
        CHECK(value("fixed") == "200");
        CHECK(value("letter") == "200");
        CHECK(value("small") == "-56");
        CHECK(value("small_too") == "-56");
        CHECK(value("wide") == "51400");
        CHECK(value("wider") == "3368601800");
        CHECK(value("flags") == "3368601800");
        CHECK(value("flag") == "200");
        CHECK(value("level") == "-926365496");
        CHECK(value("paint") == "{r = 200, g = 200, hi = 12, low = -8}");
        CHECK(values(rows_of::in(rows, "paint").children) == strings{"r=200", "g=200", "hi=12", "low=-8"});
    }
}
