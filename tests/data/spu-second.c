/* The other one */
#include "spu-shared.h"

volatile int total __attribute__((aligned(16)));

__attribute__((noinline)) int add_up(int n) {
	int sum = 0;
	for (int i = 0; i < n; ++i) {
		sum += twice(i);
	}
	return sum;
}

void _start(void) {
	for (;;) {
		total = add_up(total & 15);
	}
}
