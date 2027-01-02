// Minimal blocking TCP and UDP echo for diagnosing stalls.
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <gccore.h>
#include <network.h>
static volatile int quit;
static u8 tb[1024] __attribute__((aligned(32))), ub[1024] __attribute__((aligned(32)));
static int bindto(int type, int port) {
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = INADDR_ANY;
    int s = net_socket(AF_INET, type, IPPROTO_IP);
    u32 one = 1; net_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, 4);
    if (net_bind(s, (struct sockaddr *)&a, sizeof a) < 0) return -1;
    return s;
}
static void *udp(void *x) {
    int s = bindto(SOCK_DGRAM, 4312);
    if (s < 0) return 0;
    for (;;) {
        struct sockaddr_in p; socklen_t l = sizeof p;
        int n = net_recvfrom(s, ub, 512, 0, (struct sockaddr *)&p, &l);
        if (n > 0) net_sendto(s, ub, n, 0, (struct sockaddr *)&p, l); else usleep(1000);
    }
}
static void *tcp(void *x) {
    int ls = bindto(SOCK_STREAM, 4311);
    net_listen(ls, 2);
    while (!quit) {
        struct sockaddr_in p; socklen_t l = sizeof p;
        int c = net_accept(ls, (struct sockaddr *)&p, &l);
        if (c < 0) { usleep(10000); continue; }
        u32 one = 1; net_setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, 4);
        int n;
        while ((n = net_recv(c, tb, 512, 0)) > 0) {
            if (tb[0] == 'Q') { quit = 1; break; }
            net_send(c, tb, n, 0);
        }
        net_close(c);
    }
    return 0;
}
int main(void) {
    VIDEO_Init();
    GXRModeObj *m = VIDEO_GetPreferredMode(NULL);
    void *fb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(m));
    console_init(fb, 40, 40, m->fbWidth - 40, m->xfbHeight - 40, m->fbWidth * 2);
    VIDEO_Configure(m); VIDEO_SetNextFramebuffer(fb); VIDEO_SetBlack(FALSE); VIDEO_Flush(); VIDEO_WaitVSync();
    printf("WAI network echo test\n");
    int r; while ((r = net_init()) == -EAGAIN) usleep(100000);
    for (int i = 0; i < 300 && !net_gethostip(); i++) usleep(100000);
    if (r < 0 || !net_gethostip()) return 1;
    lwp_t a, b;
    LWP_CreateThread(&a, udp, 0, 0, 32768, 60);
    LWP_CreateThread(&b, tcp, 0, 0, 32768, 60);
    printf("ready\n");
    for (int i = 0; i < 60 * 300 && !quit; i++) VIDEO_WaitVSync();
    return 0;
}
