#include "rt.h"
int main(void) {
    puts_("hello from x86-64\n");
    uint64_t f = 1;
    for (int i = 1; i <= 20; i++) f *= (uint64_t)i;
    puts_("20! = "); putdec((int64_t)f); putch('\n');
    return 0;
}
