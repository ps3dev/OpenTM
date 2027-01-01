/* One of the two SPU programs in spu-programs.elf */
#include "spu-shared.h"

volatile int counter __attribute__((aligned(16)));

__attribute__((noinline)) int leaf(int n) {
	return twice(n) + 1;
}

void _start(void) {
	for (;;) {
		counter = leaf(counter);
	}
}
