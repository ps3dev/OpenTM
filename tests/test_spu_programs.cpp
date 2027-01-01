#include <catch2/catch_test_macros.hpp>

#include <tm_core/spu_programs.h>

#include <algorithm>
#include <fstream>
#include <iterator>

using namespace opentm::tm_core;

namespace {

std::vector<std::byte> test_file() {
    std::ifstream in(OPENTM_SOURCE_DIR "/tests/data/spu-programs.elf", std::ios::binary);
    const std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto bytes = std::as_bytes(std::span(raw));
    return {bytes.begin(), bytes.end()};
}

// what the console has there once the program is loaded
std::vector<std::byte> store_with(const spu_program& p, std::size_t size = 0x400) {
    std::vector<std::byte> out(0x400);
    for (const auto& c : p.code) std::copy(c.bytes.begin(), c.bytes.end(), out.begin() + c.address);
    out.resize(size);
    return out;
}

} // namespace

TEST_CASE("the SPU programs in a PPU program are found", "[spu]") {
    const auto programs = find_spu_programs(test_file());
    REQUIRE(programs.size() == 3);
    CHECK(programs[0].name == "first.elf");
    CHECK(programs[1].name == "second.elf");
    CHECK(programs[2].name == "second.elf");
    CHECK(programs[2].symbols.empty());
    CHECK(programs[2].lines.empty());

    const auto leaf = functions_named(programs[0].symbols, "leaf");
    REQUIRE(leaf.size() == 1);
    CHECK(leaf[0]->address == 0x80);
    REQUIRE(programs[0].lines.find(0x88).has_value());
    CHECK(programs[0].lines.find(0x88)->file == "spu-first.c");
    CHECK(programs[0].lines.find(0x88)->line == 8);
    CHECK(programs[0].code_end() > 0x90);
    CHECK(programs[0].code_end() < 0x200);
    CHECK(programs[1].sources.files() == std::vector<std::string>{"spu-second.c", "spu-shared.h"});

    CHECK(load_spu_programs(OPENTM_SOURCE_DIR "/tests/data/variables-Og-dwarf4.elf").empty());
    CHECK(load_spu_programs("/no/such/file").empty());
}

TEST_CASE("an SPU program is recognized by its code", "[spu]") {
    const auto programs = find_spu_programs(test_file());
    REQUIRE(programs.size() == 3);

    CHECK(spu_program_in(programs, store_with(programs[0]), "") == &programs[0]);
    // the same one is there twice, and the one with the lines says more
    CHECK(spu_program_in(programs, store_with(programs[1]), "second.elf") == &programs[1]);
    CHECK(spu_program_in(programs, store_with(programs[1]), "") == &programs[1]);

    // with a breakpoint
    auto store = store_with(programs[0]);
    std::fill_n(store.begin() + 0x88, 4, std::byte{0x28});
    CHECK(spu_program_in(programs, store, "first.elf") == &programs[0]);

    // the name is not enough, and neither is a part of the code
    CHECK(spu_program_in(programs, std::vector<std::byte>(0x400), "first.elf") == nullptr);
    CHECK(spu_program_in(programs, store_with(programs[0], 0xa0), "first.elf") == nullptr);
    CHECK(spu_program_in({}, store, "first.elf") == nullptr);
}

TEST_CASE("damaged files do not harm the search for SPU programs", "[spu]") {
    const auto file = test_file();
    for (std::size_t size = 0; size < file.size(); size += 97) find_spu_programs(std::span(file).first(size));
    const auto first = std::search(file.begin() + 1, file.end(), file.begin(), file.begin() + 4);
    REQUIRE(first != file.end());
    for (std::size_t at = 4; at < 0x74; ++at) {
        for (const auto value : {std::byte{0xff}, std::byte{0x7f}, std::byte{0}}) {
            auto broken = file;
            broken[static_cast<std::size_t>(first - file.begin()) + at] = value;
            find_spu_programs(broken);
        }
    }
    SUCCEED();
}
