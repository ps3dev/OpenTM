// Strings, vectors and arrays of the C++ library. It has its own memory, as there is no system where the .stop files are
// recorded. What it needs of the library itself is in containers.library.cpp, which is built without debug information.
#include <array>
#include <cstddef>
#include <string>
#include <vector>

#define NOINLINE __attribute__((noinline))

alignas(16) char heap[0x600];
char*            unused = heap;

void* operator new(std::size_t size) {
    void* out = unused;
    unused += (size + 15) & ~std::size_t{15};
    return out;
}
void operator delete(void*) noexcept {}
void operator delete(void*, std::size_t) noexcept {}

struct point { int x, y; };
struct player {
    std::string      name;
    std::vector<int> scores;
    int              lives;
};
using title = std::string;

std::vector<int> everywhere;

// what it points to can be read and changed
template <typename T> void keep(T& v) { asm volatile("" : : "r"(&v) : "memory"); }

// leaves values on the stack that fit to nothing
NOINLINE void dirty() {
    volatile unsigned long room[200];
    for (unsigned i = 0; i < 200; ++i) room[i] = 0x1111111111111111ul * (i % 15 + 1);
}

NOINLINE int called(const std::string& text, std::vector<int>* numbers, const title* other) {
    asm volatile("" : : "r"(&text), "r"(numbers), "r"(other) : "memory");
    return static_cast<int>(text.size() + numbers->size());   // STOP called
}

NOINLINE int filled(int count) {
    keep(count);   // STOP start
    std::string empty;
    std::string brief = "hello";
    title lengthy = "a text that is too long to be inside";
    std::string zero("a\0b", 3);
    std::string huge(300, 'x');
    std::vector<int> none;
    std::vector<int> numbers{1, -2, 3};
    numbers.reserve(8);
    std::vector<int> many(150, 7);
    std::vector<point> points{{1, 2}, {3, 4}};
    std::vector<std::string> words{"one", "a second one that is long"};
    std::vector<bool> flags(70, false);
    flags[0] = flags[2] = flags[69] = true;
    std::array<int, 4> four{1, 2, 3, count};
    std::array<int, 0> nothing;
    std::array<std::string, 2> pair{"left", "right"};
    player one{"Ann", {10, 20}, 3};
    everywhere.push_back(count);
    keep(empty); keep(brief); keep(lengthy); keep(zero); keep(huge); keep(none); keep(numbers); keep(many); keep(points);
    keep(words); keep(flags); keep(four); keep(nothing); keep(pair); keep(one);
    int sum = called(brief, &numbers, &lengthy);   // STOP filled
    keep(sum);
    return sum;
}

extern "C" int run_all(int count) {
    dirty();
    return filled(count);
}

#ifdef TO_RUN
extern "C" void start_here() {
    const long result = run_all(4) & 0x7f;
    register long number asm("r0") = 1;
    register long code asm("r3") = result;
    asm volatile("sc" : : "r"(number), "r"(code));
    for (;;) {}
}
#else
int main() { return run_all(4); }
#endif
