#include <catch2/catch_test_macros.hpp>

#include <tm_core/ppc_stack.h>

#include <cstdint>
#include <vector>

using opentm::tm_core::walk_stack;

namespace {

// a block of stack with frames linked the way PPC64 lays them out
struct fake_stack {
    std::uint64_t base = 0xd0100000;
    std::vector<std::byte> bytes;

    explicit fake_stack(std::size_t size) : bytes(size, std::byte{0}) {}

    void put(std::uint64_t address, std::uint64_t value) {
        auto offset = static_cast<std::size_t>(address - base);
        for (int i = 7; i >= 0; --i) {
            bytes[offset + static_cast<std::size_t>(7 - i)] =
                std::byte{static_cast<std::uint8_t>((value >> (i * 8)) & 0xff)};
        }
    }

    // link `frame` to `caller`, with the return address into the caller
    void frame(std::uint64_t frame_sp, std::uint64_t caller_sp, std::uint64_t return_to) {
        put(frame_sp, caller_sp);
        put(caller_sp + 16, return_to);
    }

    opentm::tm_core::stack_reader reader() const {
        return [this](std::uint64_t address) -> std::optional<std::uint64_t> {
            if (address < base || address - base + 8 > bytes.size()) return std::nullopt;
            std::uint64_t v = 0;
            for (std::size_t i = 0; i < 8; ++i) v = (v << 8) | std::to_integer<std::uint64_t>(bytes[address - base + i]);
            return v;
        };
    }
};

} // namespace

TEST_CASE("a call stack is the back chain plus the saved LRs", "[stack]") {
    fake_stack s(0x400);
    // three frames: 0xd0100000 -> 0xd0100100 -> 0xd0100200
    s.frame(0xd0100000, 0xd0100100, 0x3b094);
    s.frame(0xd0100100, 0xd0100200, 0x390f4);
    s.put(0xd0100200, 0);   // chain ends

    const auto frames = walk_stack(s.reader(), 0x48530, 0xd0100000).frames;

    REQUIRE(frames.size() == 3);
    CHECK(frames[0].address == 0x48530);    // the pc we stopped on
    CHECK(frames[1].address == 0x3b094);
    CHECK(frames[2].address == 0x390f4);
    CHECK(frames[0].frame == 0xd0100000);
    CHECK(frames[1].frame == 0xd0100100);
}

TEST_CASE("a walk stops rather than running off the end", "[stack]") {
    SECTION("a chain that does not climb is not a chain") {
        fake_stack s(0x400);
        s.put(0xd0100000, 0xd0100000);   // points at itself
        const auto frames = walk_stack(s.reader(), 0x48530, 0xd0100000).frames;
        CHECK(frames.size() == 1);
    }

    SECTION("a chain pointing outside the block we read") {
        fake_stack s(0x400);
        s.put(0xd0100000, 0xd0900000);   // far above what we hold
        const auto frames = walk_stack(s.reader(), 0x48530, 0xd0100000).frames;
        CHECK(frames.size() == 1);
    }

    SECTION("a null return address ends it") {
        fake_stack s(0x400);
        s.frame(0xd0100000, 0xd0100100, 0);
        const auto frames = walk_stack(s.reader(), 0x48530, 0xd0100000).frames;
        CHECK(frames.size() == 1);
    }

    SECTION("a loop cannot outlast the frame limit") {
        fake_stack s(0x400);
        for (std::uint64_t at = 0xd0100000; at < 0xd01003c0; at += 0x40) {
            s.frame(at, at + 0x40, 0x1000);
        }
        const auto walk = walk_stack(s.reader(), 0x48530, 0xd0100000, {}, 4);
        CHECK(walk.frames.size() == 4);
        CHECK(walk.has_more);
        CHECK_FALSE(walk.missing);
    }

    SECTION("an sp outside the block yields just the pc") {
        fake_stack s(0x400);
        const auto frames = walk_stack(s.reader(), 0x48530, 0xd0200000).frames;
        REQUIRE(frames.size() == 1);
        CHECK(frames[0].address == 0x48530);
    }
}

TEST_CASE("stack data that is not a return address ends the walk", "[stack]") {
    fake_stack s(0x400);
    s.frame(0xd0100000, 0xd0100100, 0x726b2f63656c6b00);

    const auto frames = walk_stack(s.reader(), 0x48530, 0xd0100000).frames;
    REQUIRE(frames.size() == 1);
    CHECK(frames[0].address == 0x48530);
}

TEST_CASE("a walk says what it needs to go on", "[stack]") {
    fake_stack s(0x400);
    s.frame(0xd0100000, 0xd0100100, 0x3b094);
    s.put(0xd0100100, 0xd0109000);   // a caller with a large frame

    auto walk = walk_stack(s.reader(), 0x48530, 0xd0100000);
    CHECK(walk.frames.size() == 2);
    CHECK(walk.missing == 0xd0109010);
    CHECK_FALSE(walk.has_more);

    // exactly as many as fit are not too many
    s.put(0xd0100100, 0);
    walk = walk_stack(s.reader(), 0x48530, 0xd0100000, {}, 2);
    CHECK(walk.frames.size() == 2);
    CHECK_FALSE(walk.missing);
    CHECK_FALSE(walk.has_more);
}
