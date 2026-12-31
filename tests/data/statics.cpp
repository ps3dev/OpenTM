// Each of the two files has variables with the same names. Never run, only read by the tests.

struct place { int x, y; };
static volatile int count = 1;
static volatile place where = {10, 20};

int other();

extern "C" int start_here() {
    count = count + 1;
    return count + where.x + other();
}
