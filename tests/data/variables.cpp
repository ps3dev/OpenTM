// The program test_debug_info.cpp reads. build-variables.sh makes the .elf files beside it, which are part of the
// repository, because the compiler for the PS3 is not there when the tests are built.

typedef unsigned int  u32;
typedef unsigned long u64;

enum colour { red, green = 5, blue = -2 };

struct point { int x, y; float weight; };

struct flags { u32 ready : 1; u32 mode : 3; int level : 12; u32 rest : 16; };

struct node { int value; node* next; };

union word { u32 whole; unsigned char bytes[4]; };

typedef int (*operation)(int, int);

static int calls;
int        total = 100;

class shape {
public:
    explicit shape(int id) : id_(id) { ++count; }
    virtual int area() const { return id_; }
    static int count;
protected:
    int id_;
};
int shape::count = 0;

struct named { const char* label; };

class box : public shape, public named {
public:
    box(int id, int width, int height) : shape(id), width_(width), height_(height) { label = "a box"; }
    int area() const override;
    static int twice(int side);
private:
    int   width_, height_;
    point corner_ = {1, 2, 0.5f};
};

__attribute__((noinline)) int box::area() const {
    int result = width_ * height_;
    result += corner_.x;
    ++calls;
    return result + id_;
}

__attribute__((noinline)) int box::twice(int side) {
    const int doubled = side * 2;
    ++calls;
    return doubled;
}

__attribute__((noinline)) int add(int a, int b) { ++calls; return a + b; }

__attribute__((noinline)) int simple(int number, const char* text, point* where, double factor, bool on, colour paint) {
    signed char   small = -3;
    unsigned char letter = 'A';
    short         middle = -300;
    u64           large = 0x123456789abcdef0ul;
    float         half = number * 0.5f;
    double        scaled = number * factor;
    int           numbers[5] = {1, 2, 3, 4, number};
    short         grid[2][3] = {{1, 2, 3}, {4, 5, 6}};
    point         here = {number, -number, 1.5f};
    flags         bits = {1, 5, -100, 0xbeef};
    word          mixed = {0x01020304};
    node          last = {2, 0}, first = {1, &last};
    operation     run = add;
    static int    kept = 7;
    vector float  four = {1, 2, 3, 4};
    kept += number;
    int sum = 0;
    for (int i = 0; i < number; ++i) {
        int square = i * i;
        if (square > 3) {
            int number = square + 1000;   // hides the argument
            sum += number;
        }
        sum = run(sum, square);
    }
    total += sum + numbers[number & 3] + grid[1][number & 1] + here.x + bits.level + mixed.bytes[3] + first.next->value + where->x + text[0];
    total += small + letter + middle + (int)large + (int)half + (int)scaled + (on ? 1 : 0) + paint + *(int*)&four;
    return sum;
}

extern "C" int run_all(int count) {
    point where = {11, 22, 3.25f};
    box   b(42, 6, 7);
    int   result = simple(count, "hello", &where, 1.25, true, blue);
    result += b.area();
    result += box::twice(result);
    return result;
}

#ifdef TO_RUN   // in an emulator for Linux, to compare with a debugger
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
