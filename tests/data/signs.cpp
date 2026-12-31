// Types that are signed or not without a word about it. Never run, only read by test_variable_rows.cpp.

typedef unsigned char u8;
typedef unsigned int  u32;
typedef signed char   s8;

enum big : u32 { one = 1 };
enum tiny : u8 { two = 2 };
enum below { minus = -1, plus = 1 };
struct colour { u8 r, g; u8 hi : 4; s8 low : 4; };

extern "C" void start_here() {
    unsigned char written;
    u8            byte;
    const u8      fixed = 1;
    char          letter;
    signed char   small;
    s8            small_too;
    char16_t      wide;
    char32_t      wider;
    big           flags;
    tiny          flag;
    below         level;
    colour        paint;
    u8            row[2][2];
    asm volatile("" : : "m"(written), "m"(byte), "m"(fixed), "m"(letter), "m"(small), "m"(small_too), "m"(wide), "m"(wider), "m"(flags), "m"(flag), "m"(level), "m"(paint), "m"(row));
}
