#pragma once

#include <tm_core/debug_info.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>

// a place in the program, as build-variables.sh describes it
struct recorded_stop {
    opentm::tm_core::frame_state                           frame;
    std::map<unsigned, std::uint64_t>     registers;
    std::map<unsigned, std::array<std::uint64_t, 2>> vectors;
    std::map<std::uint64_t, std::uint8_t> memory;

    explicit recorded_stop(const std::string& path) {
        std::ifstream in(path);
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
            } else if (what == "vector") {
                unsigned number = 0;
                words >> number;
                words >> std::hex >> vectors[number][0] >> vectors[number][1];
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
            if (it != registers.end()) return it->second;
            return number < 64 ? std::optional<std::uint64_t>(0) : std::nullopt;   // 65 is lr
        };
        frame.vector_value = [this](unsigned number) -> std::optional<std::array<std::uint64_t, 2>> {
            const auto it = vectors.find(number);
            return it != vectors.end() ? std::optional(it->second) : std::nullopt;
        };
        frame.memory = [this](std::uint64_t address, unsigned size) { return read(address, size); };
    }
    recorded_stop(const recorded_stop&) = delete;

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
