struct place { int x, y; };
static volatile int count = 200;
static volatile place where = {30, 40};

int other() {
    count = count + 1;
    return count + where.y;
}
