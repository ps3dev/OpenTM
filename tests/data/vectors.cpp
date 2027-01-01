// Vector variables that are kept in registers, in a function and in the one that has called it.
// build-variables.sh makes the .elf files beside it.

typedef vector float          floats;
typedef vector signed int     ints;
typedef vector signed short   shorts;
typedef vector unsigned char  bytes;

#define NOINLINE __attribute__((noinline, noclone))
#define KEEP(v) asm volatile("" : "+v"(v))   // it is in a register here, and can have another value from here on

struct moving { floats place, speed; };

floats together = {0, 0, 0, 0};

// what its caller has in v30 and v31 is on the stack while it runs, and something else is in there
NOINLINE floats leaf(floats a, floats b) {
    floats sum = __builtin_vec_add(a, b);
    asm volatile("vspltisw 30,6\n\tvspltisw 31,7" : : : "v30", "v31", "memory");
    KEEP(sum);
    KEEP(sum);   // STOP leaf
    return sum;
}

NOINLINE floats middle(floats start, int count) {
    ints   numbers = {1, -2, 3, count};
    shorts small   = {1, 2, 3, 4, -5, -6, -7, -8};
    bytes  raw     = {65, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 255};
    moving object  = {start, {0.5f, 0.25f, -1.5f, 100}};
    KEEP(numbers); KEEP(small); KEEP(raw); KEEP(object.place); KEEP(object.speed);
    floats result = leaf(start, object.speed);
    KEEP(result);
    KEEP(numbers);   // STOP middle
    KEEP(small); KEEP(raw); KEEP(object.place); KEEP(object.speed);
    return __builtin_vec_add(result, __builtin_vec_add(object.place, object.speed));
}

extern "C" void start_here() {
    floats start = {1, 2, 3, 4.5f};
    KEEP(start);
    together = middle(start, 4);
    register long number asm("r0") = 1;
    register long code asm("r3") = 0;
    asm volatile("sc" : : "r"(number), "r"(code));
    for (;;) {}
}
