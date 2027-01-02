// Vectors of bytes, with zeros in them. It has what it needs of the library itself, as there is no system where the
// .stop file is recorded.
#include <array>
#include <cstddef>
#include <vector>

alignas(16) char heap[0x80];
char*            unused = heap;

void* operator new(std::size_t size) {
    void* out = unused;
    unused += (size + 15) & ~std::size_t{15};
    return out;
}
void operator delete(void*) noexcept {}
void operator delete(void*, std::size_t) noexcept {}

extern "C" {
void* memmove(void* to, const void* from, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) static_cast<char*>(to)[i] = static_cast<const char*>(from)[i];
    return to;
}
void* memcpy(void* to, const void* from, std::size_t n) { return memmove(to, from, n); }
}
namespace std {
void __throw_length_error(const char*) { for (;;) {} }
void __throw_bad_alloc() { for (;;) {} }
void __throw_bad_array_new_length() { for (;;) {} }
}

struct packet {
    int                        id;
    std::vector<unsigned char> body;
};

extern "C" int filled() {
    std::vector<unsigned char> bytes{0, 1, 2, 200, 5};
    std::vector<char>          letters{'a', 'b', 0, 'c', 'd'};
    std::vector<signed char>   small{-1, 0, 1};
    std::array<char, 4>        text{'a', 'b', 0, 'c'};
    packet                     one{7, {0, 9}};
    return static_cast<int>(bytes.size() + letters.size() + small.size() + text.size() + one.body.size());   // STOP filled
}

extern "C" void start_here() {
    filled();
    for (;;) {}
}
