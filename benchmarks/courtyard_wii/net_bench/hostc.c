#include "core.h"
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    core_set_info("host client");
    core_start(argc > 1 ? atoi(argv[1]) : 14311);
    uint64_t prev = core_now(), next = prev;
    while (!core_done()) {
        View v; core_view(&v);
        uint64_t a = core_now();
        next += 16683;
        if (next > a) usleep(next - a); else next = a;
        uint64_t t = core_now();
        core_frame(&v, 100, t - prev);
        prev = t;
    }
    core_stop();
}
