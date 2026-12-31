// Variables that are easy to miss, and types that are hard to name. Never run, only read by test_debug_info.cpp.

enum colour { red, green };
struct tail { int value; };

struct holder {
    int m;
    int call(int q) {
        auto f = [this, q](int z) {
            int inside = m + q + z;
            return inside;
        };
        return f(1);
    }
};

int plain(int number) {
    union { int whole; char part[4]; };
    whole = number;
    const int         fixed[2][3] = {{1, 2, 3}, {4, 5, 6}};
    int               (*calls[3])(int) = {plain, plain, plain};
    int               (*(*to_calls)[3])(int) = &calls;
    int               (*to_array)[4] = nullptr;
    int*              pointers[4] = {};
    const char* const words[2] = {"a", "b"};
    const char* const* to_words = words;
    char* const*      constant = nullptr;
    volatile int      changing = 0;
    int               (*(*maker)(char))(int) = nullptr;
    int               (&same)[2][3] = const_cast<int (&)[2][3]>(fixed);
    colour            c = green;
    tail              t = {number};
    tail*             to_tail = &t;
    return whole + part[0] + fixed[1][2] + (*to_calls)[0](0) + (to_array != nullptr) + (pointers[0] != nullptr) + (to_words != nullptr) + (constant != nullptr) + changing + (maker != nullptr) + same[0][0] + c + to_tail->value;
}

extern "C" void start_here() {
    holder h{1};
    h.call(2);
    plain(3);
}
