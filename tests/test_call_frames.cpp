#include "recorded_stop.h"

#include <tm_core/call_frames.h>
#include <tm_core/dwarf_line.h>
#include <tm_core/variable_rows.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

using namespace opentm::tm_core;

namespace {

using strings = std::vector<std::string>;

struct calls_of {
    debug_info              info;
    call_frame_info         calls;
    recorded_stop           at;
    variable_query          query;
    std::optional<call_chain> chain;

    calls_of(const std::string& build, const std::string& place) : at(OPENTM_SOURCE_DIR "/tests/data/" + build + "-" + place + ".stop") {
        const auto path = OPENTM_SOURCE_DIR "/tests/data/" + build + ".elf";
        REQUIRE(info.load(path));
        REQUIRE(calls.load(path));
        query.memory = [this](std::uint64_t address, std::span<std::byte> bytes) {
            for (std::size_t i = 0; i < bytes.size(); ++i) {
                const auto b = at.read(address + i, 1);
                if (!b) return false;
                bytes[i] = static_cast<std::byte>(*b);
            }
            return true;
        };
        chain.emplace(calls, at.frame);
    }

    strings functions() {
        strings out;
        for (std::size_t level = 0; const auto* f = chain->at(level); ++level) {
            for (const auto& s : info.functions_at(f->pc)) out.push_back(s.name + (s.is_inlined ? "*" : ""));
        }
        return out;
    }
    strings values(std::size_t level, std::size_t scope = 0) {
        const auto* f = chain->at(level);
        REQUIRE(f);
        strings out;
        for (const auto& r : variable_rows(info, *f, query, scope)) {
            const char* what = r.what == variable_row::state::optimized_out ? "optimized out" : r.what == variable_row::state::known ? "" : "not available";
            out.push_back(r.name + "=" + what + r.value + (r.at_entry.empty() ? "" : ", was " + r.at_entry));
        }
        return out;
    }
};

} // namespace

TEST_CASE("call frames: variables of the callers", "[call_frames]") {
    calls_of c("callers-Og", "leaf");
    CHECK(c.functions() == strings{"leaf", "forgets", "middle", "run_all", "start_here"});
    CHECK(c.values(0) == strings{"a=1432778743", "b=1432778748"});
    // the values are in registers that the functions further down have saved, or only their callers know them
    CHECK(c.values(1) == strings{"value=12", "text=optimized out", "wide=1234605616436508552", "sum=1432778743"});
    CHECK(c.values(2) == strings{"number=4", "extra=7", "kept=12", "inside=optimized out"});
    CHECK(c.values(3) == strings{"count=4", "total=optimized out"});
    CHECK(c.chain->at(1)->cfa == 0x100000800be0u);
    CHECK(c.chain->at(1)->pc + 1 == 0x1024cu);
    CHECK_FALSE(c.chain->at(5));
}

TEST_CASE("call frames: an inlined function is like one that was called", "[call_frames]") {
    calls_of c("callers-Og", "moved");
    CHECK(c.functions() == strings{"game::player::moved*", "middle", "run_all", "start_here"});
    CHECK(c.values(0) == strings{"this=0x10010000", "by=7", "to=optimized out"});
    CHECK(c.values(0, 1) == strings{"number=4", "extra=7", "kept=12", "inside=-1429409805"});
    CHECK(c.values(0, 2).empty());

    line_table lines;
    REQUIRE(lines.load(OPENTM_SOURCE_DIR "/tests/data/callers-Og.elf"));
    const auto functions = c.info.functions_at(c.at.frame.pc);
    CHECK(functions[0].line == 53);
    CHECK(lines.file_name(functions[0].line_unit, functions[0].file).ends_with("callers.cpp"));
    CHECK(lines.file_name(functions[0].line_unit, 1000).empty());
    CHECK(lines.file_name(12345, 1).empty());
}

TEST_CASE("call frames: what an argument was at function entry", "[call_frames]") {
    calls_of c("callers-Og", "changes");
    CHECK(c.values(0) == strings{"value=optimized out, was 4", "sum=-1429409304"});

    // The function was not called but jumped to, by one that was called with another value: 4 would be wrong here.
    calls_of jumped("callers-O2", "jumped");
    CHECK(jumped.functions() == strings{"forgets", "run_all", "start_here"});
    CHECK(jumped.values(0) == strings{"value=optimized out", "text=optimized out", "wide=optimized out", "sum=115"});
}

TEST_CASE("call frames: the global variables of the source file", "[call_frames]") {
    calls_of c("callers-Og", "leaf");
    auto row = global_variables_row(c.info, c.at.frame.pc, c.query);
    REQUIRE(row);
    CHECK(row->type == "callers.cpp");
    CHECK(row->can_open);
    CHECK(row->children.empty());
    c.query.opened.insert(row->key);
    row = global_variables_row(c.info, c.at.frame.pc, c.query);
    strings found;
    for (const auto& r : row->children) found.push_back(r.name + "=" + r.value);
    CHECK(found == strings{"counter=1432778748", "game::first={x = 4, y = 6}", "game::lives=3", "game::player::count=2", "ratio=0.25", "title=0x10000010 \"callers\""});
    CHECK_FALSE(global_variables_row(c.info, 0x500, c.query));
}

TEST_CASE("call frames: where registers are saved", "[call_frames]") {
    call_frame_info calls;
    REQUIRE(calls.load(OPENTM_SOURCE_DIR "/tests/data/callers-Og.elf"));
    const auto start = calls.at(0x10218);   // forgets(), before it has made room
    REQUIRE(start);
    CHECK(start->base == 1u);
    CHECK(start->offset == 0);
    CHECK(start->registers.empty());
    const auto later = calls.at(0x1024c);
    REQUIRE(later);
    CHECK(later->offset == 0x80);
    REQUIRE(later->registers.contains(65));
    CHECK(later->registers.at(65).number == 16);
    CHECK_FALSE(calls.at(0x500));

    std::string error;
    CHECK_FALSE(calls.load(OPENTM_SOURCE_DIR "/tests/data/callers.cpp", &error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("call frames: without memory there is no caller", "[call_frames]") {
    calls_of c("callers-Og", "leaf");
    auto top = c.at.frame;
    std::set<std::uint64_t> asked;
    top.memory = [&](std::uint64_t address, unsigned) { asked.insert(address); return std::optional<std::uint64_t>(); };
    call_chain chain(c.calls, top);
    CHECK(chain.at(0));
    CHECK(chain.at(1));         // leaf() calls nothing, so lr still has the way back
    CHECK_FALSE(chain.at(2));
    CHECK_FALSE(asked.empty());
}
