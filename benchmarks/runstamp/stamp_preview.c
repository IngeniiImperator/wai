/* Host preview: stamp_preview [--run=.. --utc=..] [cmd ...] writes a PPM to stdout. */
#include "stamp.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    int i = 0, rc = 0;
    argv++; argc--;
    while (i < argc && (!strncmp(argv[i], "--", 2) || strstr(argv[i], ".dol"))) i++;
    stamp_init(i, argv, "preview");
    for (; i < argc; i++) if (stamp_command(argv[i])) rc = 1;
    stamp_frame();
    static const unsigned char col[3][3] = {{0, 0, 0}, {255, 255, 255}, {255, 255, 0}};
    printf("P6 %d %d 255\n", STAMP_W, STAMP_H);
    for (int y = 0; y < STAMP_H; y++)
        for (int x = 0; x < STAMP_W; x++) fwrite(col[stamp_px[y][x]], 1, 3, stdout);
    return rc;
}
