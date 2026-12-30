#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace opentm::tm_core {

// Reads what DWARF sections are made of. Past the end everything is 0.
struct dwarf_reader {
    std::span<const std::byte> d;
    std::size_t at = 0;

    bool ok(std::size_t n = 1) const { return at <= d.size() && n <= d.size() - at; }
    std::uint8_t u8() { return ok() ? std::to_integer<std::uint8_t>(d[at++]) : 0; }

    std::uint16_t be16() {
        std::uint16_t v = 0;
        for (int i = 0; i < 2; ++i) v = static_cast<std::uint16_t>((v << 8) | u8());
        return v;
    }
    std::uint32_t be32() {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v = (v << 8) | u8();
        return v;
    }
    std::uint64_t be64() {
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v = (v << 8) | u8();
        return v;
    }

    std::uint64_t uleb() {
        std::uint64_t v = 0;
        int shift = 0;
        while (ok()) {
            const auto b = u8();
            if (shift < 64) v |= static_cast<std::uint64_t>(b & 0x7f) << shift;
            shift += 7;
            if ((b & 0x80) == 0) break;
        }
        return v;
    }
    std::int64_t sleb() {
        std::int64_t v = 0;
        int shift = 0;
        std::uint8_t b = 0;
        while (ok()) {
            b = u8();
            if (shift < 64) v |= static_cast<std::int64_t>(b & 0x7f) << shift;
            shift += 7;
            if ((b & 0x80) == 0) break;
        }
        if (shift < 64 && (b & 0x40)) v |= -(static_cast<std::int64_t>(1) << shift);
        return v;
    }
    std::string cstr() {
        std::string s;
        while (ok()) {
            const auto c = static_cast<char>(u8());
            if (c == '\0') break;
            s.push_back(c);
        }
        return s;
    }
};

} // namespace opentm::tm_core
