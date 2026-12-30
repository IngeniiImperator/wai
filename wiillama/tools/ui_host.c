// Render WiiLlama UI screens on the host to PNG (same pixels the Wii produces).
#include "../wii/source/ui.h"
#include "../wii/source/gfx.h"
#include "../wii/source/llm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc32_buf(uint32_t crc, const unsigned char *buf, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (-(int)(crc & 1)));
    }
    return ~crc;
}

static size_t zlib_store(unsigned char *dst, const unsigned char *src, size_t n) {
    size_t o = 0;
    dst[o++] = 0x78; dst[o++] = 0x01;
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < n;) {
        size_t blk = (n - i > 65535) ? 65535 : (n - i);
        dst[o++] = (i + blk >= n) ? 1 : 0;
        dst[o++] = blk & 255; dst[o++] = (blk >> 8) & 255;
        uint16_t nl = (uint16_t)~blk;
        dst[o++] = nl & 255; dst[o++] = (nl >> 8) & 255;
        memcpy(dst + o, src + i, blk); o += blk;
        for (size_t k = 0; k < blk; k++) { s1 = (s1 + src[i + k]) % 65521u; s2 = (s2 + s1) % 65521u; }
        i += blk;
    }
    uint32_t ad = (s2 << 16) | s1;
    dst[o++] = ad >> 24; dst[o++] = ad >> 16; dst[o++] = ad >> 8; dst[o++] = ad;
    return o;
}

static uint32_t canvas[GW * GH];
static int curx = -1, cury = -1;
static void png(const char *path) {
    const uint32_t *cur = ui_cursor();
    size_t rl = GW * 3 + 1, raw_n = rl * GH;
    unsigned char *raw = malloc(raw_n);
    for (int y = 0; y < GH; y++) { raw[y * rl] = 0;
        for (int x = 0; x < GW; x++) { uint32_t c = canvas[y * GW + x];
            int cx = x - curx + CURSOR_SIZE / 2, cy = y - cury + CURSOR_SIZE / 2;
            if (curx >= 0 && cx >= 0 && cy >= 0 && cx < CURSOR_SIZE && cy < CURSOR_SIZE) {
                uint32_t s = cur[cy * CURSOR_SIZE + cx]; c = mix(c, s & 0xffffff, s >> 24); }
            raw[y * rl + 1 + x * 3] = c >> 16; raw[y * rl + 2 + x * 3] = c >> 8; raw[y * rl + 3 + x * 3] = c; } }
    unsigned char *z = malloc(raw_n + (raw_n / 65535 + 2) * 5 + 8);
    size_t zl = zlib_store(z, raw, raw_n);
    FILE *f = fopen(path, "wb");
    #define CH(t, d, n) do { unsigned char hd[8] = {(n)>>24,(n)>>16,(n)>>8,(n),t[0],t[1],t[2],t[3]}; fwrite(hd,1,8,f); fwrite(d,1,n,f); \
        uint32_t cr = crc32_buf(crc32_buf(0, (const unsigned char*)t, 4), d, n); unsigned char cb[4] = {cr>>24,cr>>16,cr>>8,cr}; fwrite(cb,1,4,f);} while(0)
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    unsigned char ih[13] = {0,0,GW>>8,GW&255,0,0,GH>>8,GH&255,8,2,0,0,0};
    CH("IHDR", ih, 13); CH("IDAT", z, (unsigned)zl); CH("IEND", ih, 0);
    fclose(f); free(raw); free(z);
}
static uint8_t *slurp(const char *p, size_t *n){FILE*f=fopen(p,"rb");fseek(f,0,SEEK_END);*n=ftell(f);rewind(f);uint8_t*b=malloc(*n);fread(b,1,*n,f);fclose(f);return b;}
static void emit(const char *s, void *u){(void)u; ui_story_emit(s);}
static void emit2(const char *s, void *u){(void)u; ui_chat_stream(s);}
int main(int argc, char **argv) {
    const char *out = argv[1];
    char p[1024];
    ui_init(canvas);
    ui_loading("Loading model...", "stories15M  |  int8  |  16.3 MB", 0.62f);
    snprintf(p, sizeof p, "%s/ui_loading.png", out); png(p);
    UI u = {0}; u.temp = 0.8f; u.model_badge = "15M"; u.model_desc = "stories15M (int8) [2/3]"; u.n_models = 3;
    u.hour = 19; u.min = 24; u.wday = 4; u.mon = 11; u.mday = 19; u.hover = H_NONE;
    ui_home(&u);
    ui_home_set(&u, 2, H_NONE); curx = 330; cury = 170;
    snprintf(p, sizeof p, "%s/ui_home.png", out); png(p);
    ui_home_set(&u, 2, H_TEMP); curx = 70; cury = 425;
    snprintf(p, sizeof p, "%s/ui_home_temp.png", out); png(p);
    ui_home_set(&u, TILE_TYPE, H_NONE); curx = 96; cury = 268;
    snprintf(p, sizeof p, "%s/ui_home_type.png", out); png(p);
    curx = -1;
    ui_input_begin(&u, "Write your own story", "How should the story begin?", "Once upon a time, a tiny dragon...", "Start"); ui_input_field(&u, "", 120, 1, 0);
    snprintf(p, sizeof p, "%s/ui_input_empty.png", out); png(p);
    ui_input_field(&u, "The tiny astronaut found a cookie on the moon", 120, 1, 1);
    snprintf(p, sizeof p, "%s/ui_input.png", out); png(p);
    ui_input_field(&u, "Sam the sleepy bear could not find his favorite blanket anywhere, so he asked the owl, the fox and the", 120, 1, 1);
    ui_osk_set(14, 0, 1); curx = 250; cury = 268;
    snprintf(p, sizeof p, "%s/ui_input_long.png", out); png(p);
    curx = -1;
    size_t nm, nt; uint8_t *mb = slurp(argv[2], &nm), *tb = slurp(argv[3], &nt);
    Model m; Tokenizer t; Sampler s = {0};
    llm_load(&m, mb, nm, NULL); tok_load(&t, tb, nt);
    sampler_init(&s, m.c.vocab_size, 0.8f, 0.9f, 1234);
    curx = -1;
    ui_story_begin(&u, 2, ui_story_prompts[2]);
    int n = llm_generate(&m, &t, &s, ui_story_prompts[2], 120, emit, NULL, NULL);
    ui_story_flush(); ui_story_status(&u, n, 256, 22.4f, 1);
    snprintf(p, sizeof p, "%s/ui_story_gen.png", out); png(p);
    ui_story_begin(&u, 0, ui_story_prompts[0]);
    sampler_init(&s, m.c.vocab_size, 0.8f, 0.9f, 99);
    n = llm_generate(&m, &t, &s, ui_story_prompts[0], 0, emit, NULL, NULL);
    ui_story_flush(); ui_story_status(&u, n, 256, 22.4f, 0);
    ui_story_set_hover(&u, H_ACTION, 0); curx = 520; cury = 452;
    ui_story_scroll(99999);
    snprintf(p, sizeof p, "%s/ui_story_done.png", out); png(p);
    ui_story_scroll(-100);
    snprintf(p, sizeof p, "%s/ui_story_top.png", out); png(p);
    const char *mine = "The tiny astronaut found a cookie on the moon";
    ui_story_begin(&u, NPROMPTS, mine);
    sampler_init(&s, m.c.vocab_size, 0.8f, 0.9f, 5);
    n = llm_generate(&m, &t, &s, mine, 0, emit, NULL, NULL);
    ui_story_flush(); ui_story_status(&u, n, 256, 22.4f, 0); ui_story_scroll(-100);
    snprintf(p, sizeof p, "%s/ui_story_custom.png", out); png(p);
    if (argc > 5) {  // chat mode with the chat model
        size_t cm, ct; uint8_t *cb = slurp(argv[4], &cm), *ctb = slurp(argv[5], &ct);
        static Model M; static Tokenizer T; Sampler S = {0}; Chat C;
        llm_load(&M, cb, cm, NULL); tok_load(&T, ctb, ct);
        chat_init(&C, &M, &T, "You are a highly knowledgeable assistant. Help the user as much as you can.");
        u.chat_mode = 1; u.has_chat = 1; u.n_models = 3; u.model_desc = "Llami | Minueza-32M [1/3]"; u.model_badge = "33M"; u.temp = 0.65f;
        ui_home(&u); ui_home_set(&u, H_MODEL, H_MODEL); curx = GW - 56; cury = 436;
        snprintf(p, sizeof p, "%s/chat_home.png", out); png(p); curx = -1;
        ui_chat_clear(); ui_chat_begin(&u); ui_chat_status(&u, "Ready", 0);
        snprintf(p, sizeof p, "%s/chat_empty.png", out); png(p);
        const char *q[] = {"Hi! Who are you?", "Write a short poem about the sea"};
        for (int i = 0; i < 2; i++) {
            ui_chat_add(0, q[i]); ui_chat_add(1, ""); ui_chat_begin(&u); ui_chat_set_hover(&u, H_NONE, 1);
            ui_chat_status(&u, "Thinking...", (float)C.pos / M.c.seq_len);
            if (i == 1) { snprintf(p, sizeof p, "%s/chat_thinking.png", out); png(p); }
            sampler_init(&S, M.c.vocab_size, 0.65f, 0.55f, 7 + i); S.topk = 35; S.rep_penalty = 1.176f;
            chat_send(&C, &M, &T, &S, q[i], 220, emit2, NULL, NULL);
            ui_chat_set_hover(&u, H_NONE, 0);
            char st[64]; snprintf(st, sizeof st, "9.8 tok/s  |  memory %d%%", C.pos * 100 / M.c.seq_len);
            ui_chat_status(&u, st, (float)C.pos / M.c.seq_len);
        }
        snprintf(p, sizeof p, "%s/chat.png", out); png(p);
        ui_input_begin(&u, "New message", "What would you like to ask?", "Ask me anything...", "Send");
        ui_input_field(&u, "What is the biggest animal?", 160, 1, 0); ui_osk_set(-1, 0, 1);
        snprintf(p, sizeof p, "%s/chat_input.png", out); png(p);
    }
    puts("rendered");
}
