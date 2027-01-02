// What containers.cpp needs of the C and C++ libraries.
#include <cstddef>
#include <string>

template class std::basic_string<char>;

extern "C" {
void* __dso_handle = nullptr;
int __cxa_atexit(void (*)(void*), void*, void*) { return 0; }
// volatile, or the compiler would call these here
void* memcpy(void* to, const void* from, std::size_t n) { for (std::size_t i = 0; i < n; ++i) static_cast<volatile char*>(to)[i] = static_cast<const char*>(from)[i]; return to; }
void* memmove(void* to, const void* from, std::size_t n) { return memcpy(to, from, n); }
void* memset(void* to, int c, std::size_t n) { for (std::size_t i = 0; i < n; ++i) static_cast<volatile char*>(to)[i] = static_cast<char>(c); return to; }
int memcmp(const void* a, const void* b, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) if (const int d = static_cast<const volatile unsigned char*>(a)[i] - static_cast<const volatile unsigned char*>(b)[i]) return d;
    return 0;
}
void* memchr(const void* s, int c, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) if (static_cast<const volatile char*>(s)[i] == static_cast<char>(c)) return const_cast<char*>(static_cast<const char*>(s)) + i;
    return nullptr;
}
std::size_t strlen(const char* s) { std::size_t n = 0; while (static_cast<const volatile char*>(s)[n]) ++n; return n; }
}

namespace std {
void __throw_length_error(const char*) { for (;;) {} }
void __throw_logic_error(const char*) { for (;;) {} }
void __throw_out_of_range_fmt(const char*, ...) { for (;;) {} }
void __throw_bad_alloc() { for (;;) {} }
void __throw_bad_array_new_length() { for (;;) {} }
}
