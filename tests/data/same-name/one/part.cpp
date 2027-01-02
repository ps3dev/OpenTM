// Never run, only read by the tests. The other part.cpp has its function at another line.
int other();

extern "C" int start_here() {
    return other();
}
