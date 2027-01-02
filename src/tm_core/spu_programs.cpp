#include "spu_programs.h"

#include "be_io.h"
#include "elf_image.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <optional>

namespace opentm::tm_core {

namespace {

constexpr std::uint64_t local_store_size = 0x40000;

std::uint16_t be16(std::span<const std::byte> d, std::size_t at) {
    return static_cast<std::uint16_t>((std::to_integer<unsigned>(d[at]) << 8) | std::to_integer<unsigned>(d[at + 1]));
}

bool in_file(std::span<const std::byte> d, std::uint64_t at, std::uint64_t size) { return at <= d.size() && size <= d.size() - at; }

std::string linked_name(const elf_image& elf) {
    // sizes of the two parts, a type, "SPUNAME", and the name
    const auto note = elf.section_data(".note.spu_name");
    if (note.size() < 12) return {};
    const std::uint64_t at = 12 + ((std::uint64_t{read_be_u32(note, 0)} + 3) & ~std::uint64_t{3});
    std::string out;
    for (auto i = at; i < note.size() && note[i] != std::byte{0}; ++i) out += static_cast<char>(note[i]);
    return out;
}

// what starts here, if it is a whole SPU program
std::optional<spu_program> program_at(std::span<const std::byte> d) {
    constexpr std::size_t   header = 0x34, entry = 0x20;
    constexpr std::uint16_t executable = 2, spu = 23;
    constexpr std::uint32_t load = 1, execute = 1;
    if (d.size() < header || be16(d, 0x10) != executable || be16(d, 0x12) != spu) return std::nullopt;

    spu_program out;
    const std::uint64_t segments = read_be_u32(d, 0x1c);
    const std::size_t   size = be16(d, 0x2a), count = be16(d, 0x2c);
    if (size < entry || !in_file(d, segments, size * count)) return std::nullopt;
    for (std::size_t i = 0; i < count; ++i) {
        const auto at = static_cast<std::size_t>(segments) + i * size;
        if (read_be_u32(d, at) != load || (read_be_u32(d, at + 24) & execute) == 0) continue;
        const auto offset = read_be_u32(d, at + 4), address = read_be_u32(d, at + 8), length = read_be_u32(d, at + 16);
        if (length == 0) continue;
        if (!in_file(d, offset, length) || std::uint64_t{address} + length > local_store_size) return std::nullopt;
        const auto bytes = d.subspan(offset, length);
        out.code.push_back({address, {bytes.begin(), bytes.end()}});
    }
    if (out.code.empty()) return std::nullopt;

    elf_image elf;
    if (d.size() >= 0x40 && elf.parse(d)) {
        out.name = linked_name(elf);
        out.symbols.parse(d);
        out.lines.parse(elf);
        out.sources.build(out.lines, out.symbols);
    }
    return out;
}

} // namespace

std::uint32_t spu_program::code_end() const noexcept {
    std::uint32_t end = 0;
    for (const auto& c : code) end = std::max(end, c.address + static_cast<std::uint32_t>(c.bytes.size()));
    return end;
}

double spu_program::code_found_in(std::span<const std::byte> local_store) const noexcept {
    std::size_t all = 0, same = 0;
    for (const auto& c : code) {
        for (std::size_t i = 0; i < c.bytes.size(); i += 4) {
            const auto size = std::min<std::size_t>(4, c.bytes.size() - i);
            ++all;
            if (in_file(local_store, c.address + i, size) && std::equal(c.bytes.begin() + static_cast<std::ptrdiff_t>(i), c.bytes.begin() + static_cast<std::ptrdiff_t>(i + size), local_store.begin() + static_cast<std::ptrdiff_t>(c.address + i))) ++same;
        }
    }
    return all == 0 ? 0 : static_cast<double>(same) / static_cast<double>(all);
}

std::vector<spu_program> find_spu_programs(std::span<const std::byte> file) {
    constexpr std::array start{std::byte{0x7f}, std::byte{'E'}, std::byte{'L'}, std::byte{'F'}, std::byte{1}, std::byte{2}};   // 32 bits, big-endian
    std::vector<spu_program> out;
    for (auto at = file.begin(); (at = std::search(at, file.end(), start.begin(), start.end())) != file.end(); ++at) {
        if (auto program = program_at(file.subspan(static_cast<std::size_t>(at - file.begin())))) out.push_back(std::move(*program));
    }
    return out;
}

std::vector<spu_program> load_spu_programs(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    const std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return find_spu_programs(std::as_bytes(std::span(raw)));
}

const spu_program* spu_program_in(const std::vector<spu_program>& programs, std::span<const std::byte> local_store, const std::string& name) {
    constexpr double enough = 0.9;
    const spu_program* best = nullptr;
    double most = 0;
    // of the same program twice, the one with this name, or else the one that tells more
    const auto fits = [&name](const spu_program& p) { return (p.name == name ? 2 : 0) + (p.lines.empty() ? 0 : 1); };
    for (const auto& p : programs) {
        const auto found = p.code_found_in(local_store);
        if (found < enough || found < most) continue;
        if (found == most && best && fits(p) <= fits(*best)) continue;
        best = &p;
        most = found;
    }
    return best;
}

} // namespace opentm::tm_core
