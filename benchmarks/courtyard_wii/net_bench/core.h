// Portable networked courtyard client core.
#ifndef CORE_H
#define CORE_H
#include <stdint.h>

#define NENT 3
enum { OP_STATE = 0x100, OP_RECV, OP_SHOWN, OP_INPUT, OP_STATS, OP_QUIT, OP_STAMP, OP_SHOT };
/* Stamped builds: expose the last presented YUYV frame for readback. */
void core_set_frame(const void *fb, int w, int h);
enum { F_CHECK = 1, F_AUTO = 2 };

typedef struct {
    uint32_t tick, ack, load, flags;
    int32_t pos[NENT][3];
} State;

typedef struct {
    State cur;
    float pos[NENT][3]; // metres, interpolated
    int connected, have;
} View;

int core_start(int port);
void core_stop(void);
int core_done(void);
void core_view(View *v);
void core_input(int dx, int dz);
void core_frame(const View *v, uint32_t work_us, uint32_t frame_us);
uint64_t core_now(void);
void core_set_info(const char *s);
#endif
