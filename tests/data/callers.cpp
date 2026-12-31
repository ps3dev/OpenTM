// Calls, for the variables of callers: what they pass on, what they keep in registers and what is inlined into them.
// build-variables.sh makes the .elf files beside it.

typedef unsigned int  u32;
typedef unsigned long u64;

#define NOINLINE __attribute__((noinline, noclone))

int         counter = 5;
static u32  hidden = 0xabcd;
const char* title = "callers";
float       ratio = 0.25f;

namespace game {
int lives = 3;
namespace { int secret = 77; }
struct player {
    static int count;
    int        x, y;
    int        moved(int by) const { const int to = x + by; return to * y; }
};
int    player::count = 2;
player first = {4, 6};
}

NOINLINE int leaf(int a, int b) {
    counter += a;
    b = counter;
    asm volatile("" : : : "memory", "r3", "r4", "r5");
    return b;
}

// its arguments are not kept: after the first use only the caller knows them
NOINLINE int forgets(int value, const char* text, u64 wide) {
    int sum = value + text[0] + (int)wide;
    asm volatile("" : "+r"(sum) : : "r3", "r4", "r5", "memory");
    sum += leaf(sum, 1);
    asm volatile("" : "+r"(sum) : : "r3", "r4", "r5", "memory");
    return sum;
}

// its argument is another value later on, and then gone: what it was at first is still known
NOINLINE int changes(int value) {
    value += counter;
    int sum = leaf(value, 3);
    asm volatile("" : "+r"(sum) : : "memory");
    return sum + 1;
}

NOINLINE int middle(int number, int extra) {
    int kept = number * 3;
    int inside = forgets(kept, title, 0x1122334455667788ul);
    inside += game::first.moved(extra);
    asm volatile("" : : "r"(kept) : "memory");
    inside += forgets(number, "again", 9);
    return inside + kept + extra;
}

// calls itself at the end, which the compiler makes a loop
NOINLINE int goes_round(int left, int sum) {
    asm volatile("" : : : "r5", "memory");
    if (left == 0) return leaf(sum, 2) + 1;
    counter += left;
    int next = left - 1;
    asm volatile("" : "+r"(next) : : "r3", "memory");
    return goes_round(next, sum + left);
}
// with -O2 it jumps to forgets(), so the call that is on the stack does not tell the arguments of that one
NOINLINE int jumps(int value) {
    asm volatile("" : : : "memory");
    return forgets(value + 1, "jumped", 4);
}

NOINLINE int through(int (*what)(int, int), int with) { return what(with, 8) + 1; }

extern "C" int run_all(int count) {
    int total = middle(count, 7);
    total += goes_round(count, 1);
    total += jumps(count);
    total += changes(count);
    total += through(leaf, total);
    total += game::lives + game::secret + game::player::count + (int)hidden + (int)(ratio * 8);
    return total;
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
