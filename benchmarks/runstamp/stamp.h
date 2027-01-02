/* On-screen run identification for Wii test programs. */
#ifndef RUNSTAMP_H
#define RUNSTAMP_H
#include <stdint.h>

#define STAMP_W 640
#define STAMP_H 80
#define STAMP_ROWS 5
#define STAMP_COLS 76
#define STAMP_TEXT 160 /* "author: text" must fit two rows of STAMP_COLS */

/* Reads --run=ID --task=NAME --utc=EPOCH_MS passed by wiiload. */
void stamp_init(int argc, char **argv, const char *task);
void stamp_phase(const char *phase);
/* Show a caption for ttl_ms. Non-ASCII bytes become '?'. */
void stamp_caption(const char *author, const char *text, uint32_t ttl_ms);
const char *stamp_run_id(void);
/* Version, repo, commit, build time, and build ID compiled into this binary. */
const char *stamp_build(void);
/* Apply one command: "P|phase", "C|ttl_ms|author|text" or "T|epoch_ms". Returns 0 if accepted. */
int stamp_command(const char *line);
/* Advance the frame counter and refresh changed cells. Returns a bit mask of changed rows. */
int stamp_frame(void);
/* Accumulate and report the cost of drawing the stamp, in microseconds. */
void stamp_cost(uint32_t us);
uint32_t stamp_cost_mean(void);
uint32_t stamp_cost_max(void);
/* STAMP_W x STAMP_H bytes: 0 background, 1 text, 2 accent. */
extern uint8_t stamp_px[STAMP_H][STAMP_W];
/* Draw into a YUYV framebuffer at the bottom. */
void stamp_blit_xfb(uint32_t *fb, int width, int height);

#ifdef GEKKO
/* Start an optional TCP listener for live captions and phases. */
void stamp_listen(int port);
/* Release the network stack so the Homebrew Channel can reconnect. */
void stamp_shutdown(void);
/* Draw over the current GX frame. Clobbers GX state; restore yours afterwards. */
void stamp_draw_gx(int width, int height);
#endif
#endif
