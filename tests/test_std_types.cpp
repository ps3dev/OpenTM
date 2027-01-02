#include "recorded_stop.h"

#include <tm_core/std_types.h>
#include <tm_core/variable_rows.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <random>
#include <string>

using namespace opentm::tm_core;

namespace {

struct containers {
    debug_info                info;
    recorded_stop             at;
    variable_query            query;
    std::vector<variable_row> rows;
    std::uint64_t             bytes_read = 0;

    containers(const std::string& build, const std::string& place, const std::string& program = "containers")
        : at(OPENTM_SOURCE_DIR "/tests/data/" + program + "-" + build + "-" + place + ".stop") {
        REQUIRE(info.load(OPENTM_SOURCE_DIR "/tests/data/" + program + "-" + build + ".elf"));
        query.memory = [this](std::uint64_t address, std::span<std::byte> bytes) {
            bytes_read += bytes.size();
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
    void open(const std::string& key) { query.opened.insert(key); make(); }

    static const variable_row& in(const std::vector<variable_row>& where, const std::string& name) {
        const auto it = std::find_if(where.begin(), where.end(), [&](const auto& r) { return r.name == name; });
        INFO(name);
        REQUIRE(it != where.end());
        return *it;
    }
    const variable_row& operator[](const std::string& name) const { return in(rows, name); }
    std::uint64_t address_of(const std::string& name) const {
        for (const auto& v : info.variables_at(at.frame.pc)) {
            if (v.name == name) return info.locate(v, at.frame).parts.at(0).number;
        }
        return 0;
    }
    void set(std::uint64_t address, std::uint64_t value) {
        for (unsigned i = 0; i < 8; ++i) at.memory[address + i] = static_cast<std::uint8_t>(value >> (8 * (7 - i)));
    }
};

std::vector<std::string> values(const std::vector<variable_row>& rows) {
    std::vector<std::string> out;
    for (const auto& r : rows) out.push_back(r.name + "=" + (r.what == variable_row::state::known ? r.value : "?"));
    return out;
}

using strings = std::vector<std::string>;

} // namespace

TEST_CASE("std types: the value is what they contain", "[std_types]") {
    for (const char* build : {"O0", "Og", "O2", "shared-O0"}) {
        INFO(build);
        const containers r(build, "filled");
        CHECK(r["empty"].value == "\"\"");
        CHECK(r["brief"].value == "\"hello\"");
        CHECK(r["lengthy"].value == "\"a text that is too long to be inside\"");
        CHECK(r["lengthy"].type == "title");   // the name it has in the source
        CHECK(r["zero"].value == "\"a\\0b\"");
        CHECK(r["huge"].value.size() == 205);
        CHECK(r["huge"].value.ends_with("xxx\"..."));
        CHECK(r["none"].value == "size 0");
        CHECK(r["numbers"].value == "size 3 {1, -2, 3}");
        CHECK(r["many"].value.starts_with("size 150 {7, 7, "));
        CHECK(r["many"].value.ends_with("...}"));
        CHECK(r["points"].value == "size 2 {{...}, {...}}");
        CHECK(r["words"].value == "size 2 {\"one\", \"a second one that is long\"}");
        CHECK(r["flags"].value.starts_with("size 70 {true, false, true, false, "));
        CHECK(r["four"].value == "{1, 2, 3, 4}");
        CHECK(r["nothing"].value == "{}");
        CHECK(r["pair"].value == "{\"left\", \"right\"}");
        CHECK(r["one"].value == "{name = \"Ann\", scores = size 2 {...}, lives = 3}");
    }
}

TEST_CASE("std types: opened, they have their elements and then their own members", "[std_types]") {
    for (const char* build : {"O0", "Og", "O2", "shared-O0"}) {
        INFO(build);
        containers r(build, "filled");
        const auto  f = std::string("filled/");
        for (const char* name : {"brief", "numbers", "points", "words", "flags", "four", "nothing", "pair", "none", "many", "one"}) {
            CHECK(r[name].can_open);
            CHECK(r[name].children.empty());
            r.open(f + name);
        }
        REQUIRE(r["brief"].children.size() == 2);
        CHECK(r["brief"].children[0].name == "length");
        CHECK(r["brief"].children[0].value == "5");
        CHECK(r["brief"].children[1].name == "(raw)");
        CHECK(r["brief"].children[1].can_open);
        CHECK(r["brief"].children[1].children.empty());
        r.open(f + "brief/(raw)");
        CHECK_FALSE(containers::in(r["brief"].children[1].children, "_M_dataplus").value.empty());

        auto numbers = values(r["numbers"].children);
        REQUIRE(numbers.size() == 4);
        CHECK(numbers.back().starts_with("(raw)="));
        numbers.pop_back();
        CHECK(numbers == strings{"[0]=1", "[1]=-2", "[2]=3"});
        CHECK(r["numbers"].children[1].type == "int");
        r.open(f + "points/[1]");
        CHECK(values(r["points"].children[1].children) == strings{"x=3", "y=4"});
        CHECK(r["words"].children[1].value == "\"a second one that is long\"");
        r.open(f + "words/[0]");
        CHECK(r["words"].children[0].children[0].value == "3");

        // as for an array, a row for each hundred
        REQUIRE(r["many"].children.size() == 3);
        CHECK(r["many"].children[1].name == "[100 - 149]");
        r.open(f + "many/[100 - 149]");
        CHECK(r["many"].children[1].children.size() == 50);
        CHECK(r["many"].children[1].children[49].value == "7");

        REQUIRE(r["flags"].children.size() == 71);
        CHECK(r["flags"].children[2].value == "true");
        CHECK(r["flags"].children[68].value == "false");
        CHECK(r["flags"].children[69].value == "true");   // in the second word
        CHECK(r["flags"].children[69].type == "bool");

        CHECK(r["four"].children.size() == 5);
        CHECK(r["pair"].children[1].value == "\"right\"");
        CHECK(r["nothing"].children.size() == 1);
        CHECK(r["none"].children.size() == 1);
        r.open(f + "one/scores");
        CHECK(containers::in(r["one"].children, "scores").children[1].value == "20");

        r.query.hexadecimal = {f + "numbers"};
        r.make();
        CHECK(r["numbers"].value == "size 3 {0x1, 0xfffffffe, 0x3}");
        CHECK(r["numbers"].children[1].value == "0xfffffffe");
    }
}

TEST_CASE("std types: a vector of bytes has numbers, also after a zero", "[std_types]") {
    containers r("O0", "filled", "bytes");
    CHECK(r["bytes"].value == "size 5 {0, 1, 2, 200, 5}");
    CHECK(r["letters"].value == "size 5 {97, 98, 0, 99, 100}");
    CHECK(r["small"].value == "size 3 {-1, 0, 1}");
    CHECK(r["text"].value == "\"ab\"");   // as for char[4]
    CHECK(r["one"].value == "{id = 7, body = size 2 {...}}");
    r.open("filled/one");
    CHECK(r["one"].children[1].value == "size 2 {0, 9}");
    r.open("filled/bytes");
    REQUIRE(r["bytes"].children.size() == 6);
    CHECK(r["bytes"].children[3].value.starts_with("200"));
    CHECK(r["bytes"].children[4].value.starts_with("5"));

    r.query.hexadecimal.insert("filled/bytes");
    r.make();
    CHECK(r["bytes"].value == "size 5 {0x0, 0x1, 0x2, 0xc8, 0x5}");
}

TEST_CASE("std types: behind a pointer or a reference, and as a global variable", "[std_types]") {
    containers r("O0", "called");
    CHECK(r["text"].value == "\"hello\"");
    CHECK(r["numbers"].value.starts_with("0x"));
    for (const char* name : {"text", "numbers", "other"}) r.open("called/" + std::string(name));
    CHECK(r["text"].children[0].value == "5");
    REQUIRE(r["numbers"].children.size() == 1);
    CHECK(r["numbers"].children[0].name == "*numbers");
    CHECK(r["numbers"].children[0].value == "size 3 {1, -2, 3}");
    CHECK(r["other"].children[0].value == "\"a text that is too long to be inside\"");

    r.query.opened.insert(global_variables_key);
    const auto globals = global_variables_row(r.info, r.at.frame.pc, r.query);
    REQUIRE(globals);
    CHECK(containers::in(globals->children, "everywhere").value == "size 1 {4}");
}

TEST_CASE("std types: one whose constructor has not run yet is not valid", "[std_types]") {
    for (const char* build : {"O0", "shared-O0"}) {
        INFO(build);
        containers r(build, "start");
        for (const char* name : {"brief", "lengthy", "huge", "numbers", "words", "flags"}) {
            INFO(name);
            // that of the old string can be what cannot be read
            const auto what = r[name].what;
            CHECK((what == variable_row::state::not_valid || (what == variable_row::state::not_readable && std::string(build) == "shared-O0")));
            CHECK(r[name].can_open);
            r.open("filled/" + std::string(name));
            REQUIRE(r[name].children.size() == 1);
            CHECK(r[name].children[0].name == "(raw)");
            CHECK(r[name].children[0].can_open);
        }
        CHECK(r.bytes_read < 0x10000);
    }
    const containers r("O0", "start");
    CHECK(r["one"].value.starts_with("{name = <not valid>, scores = <not valid>, lives = "));
}

TEST_CASE("std types: fields that do not fit together", "[std_types]") {
    containers r("O0", "filled");
    const auto text = r.address_of("lengthy"), numbers = r.address_of("numbers"), flags = r.address_of("flags");
    REQUIRE((text != 0 && numbers != 0 && flags != 0));
    const auto what = [&](const char* name) { r.make(); return r[name].what; };
    using state = variable_row::state;
    const auto start = *r.at.read(numbers, 8);

    r.set(text + 8, 1000);                       // longer than there is room for
    CHECK(what("lengthy") == state::not_valid);
    r.set(text + 16, 0xffffffffffffffff);        // and room without an end
    CHECK(what("lengthy") == state::not_valid);
    r.set(numbers + 8, start - 4);               // ends before it starts
    CHECK(what("numbers") == state::not_valid);
    r.set(numbers + 8, start + 6);               // one and a half
    CHECK(what("numbers") == state::not_valid);
    r.set(numbers + 8, start + 64);              // more than there is room for
    CHECK(what("numbers") == state::not_valid);
    r.set(flags + 24, std::uint64_t{64} << 32);  // a word has 64 bits
    CHECK(what("flags") == state::not_valid);

    r.set(numbers, 0x10010000);                  // more than the console has
    r.set(numbers + 8, 0x4000000010010000);
    r.set(numbers + 16, 0x4000000010010000);
    CHECK(what("numbers") == state::not_valid);

    // all fits together, but it is nonsense
    r.set(numbers, 0x10010000);
    r.set(numbers + 8, 0x50010000);
    r.set(numbers + 16, 0x50010000);
    r.query.opened = {"filled/numbers"};
    r.bytes_read = 0;
    r.make();
    CHECK(r["numbers"].children.size() == 1001);
    CHECK(r.bytes_read < 0x10000);
}

TEST_CASE("std types: any values are shown without reading much", "[std_types]") {
    std::mt19937_64 any(1);
    for (const char* build : {"O0", "shared-O0", "O2"}) {
        containers r(build, "filled");
        r.query.opened = {"filled/brief", "filled/numbers", "filled/words", "filled/flags", "filled/many", "filled/pair", "filled/words/[0]", "filled/numbers/[0 - 99]", "filled/flags/[0 - 99]"};
        std::vector<std::uint64_t> addresses;
        for (const auto& [address, b] : r.at.memory) if (address % 8 == 0) addresses.push_back(address);
        std::uint64_t most = 0;
        for (int i = 0; i < 300; ++i) {
            const auto address = addresses[any() % addresses.size()];
            const auto other   = *r.at.read(addresses[any() % addresses.size()], 8);
            r.set(address, any() % 2 ? other + any() % 64 : any() >> (any() % 64));
            r.bytes_read = 0;
            r.make();
            most = std::max(most, r.bytes_read);
        }
        CHECK(most < 0x20000);
    }
}
