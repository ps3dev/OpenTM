/* A PPU program with SPU programs in it, as bin2o or .incbin put them there */
extern const unsigned char first[], second[], stripped[];

int start(const unsigned char* program) {
	return program[0];
}

int _start(void) {
	return start(first) + start(second) + start(stripped);
}
