// USB Audio Class 1 microphone capture over IOS58's /dev/usb/ven. See deck_hw.h for the contract.
//
// The first half (descriptor parser and rate converter) is pure C and is tested on Linux by
// wiillama/tools/audio_mic_test.c, which includes this file. The second half needs libogc and is
// cross-compiled cleanly with devkitPPC; physical Wii UAC1 hardware validation remains pending.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include "deck_hw.h"
#include <math.h>
#include <string.h>

// ================================================================ descriptor parser
typedef struct {
    uint8_t  iface, alt, ep;   // AudioStreaming interface, alternate setting, isochronous IN endpoint (with 0x80)
    uint8_t  channels;         // 1 or 2, always 16-bit PCM
    uint8_t  freq_ctrl;        // the endpoint takes SET_CUR sampling frequency
    uint8_t  fixed_rate;       // the alternate setting offers one rate only
    uint16_t max_packet;
    uint32_t rate;             // chosen device rate in Hz
} UacFormat;

// Rates we accept, best first: 16 kHz needs no conversion, then the higher rates.
static const uint32_t uac_rates[] = {16000, 48000, 44100, 32000, 24000, 22050, 11025, 8000};
#define UAC_NRATES ((int)(sizeof uac_rates / sizeof uac_rates[0]))

static uint32_t uac_le24(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; }

// Index into uac_rates of the best rate in a type I format descriptor of length n, or -1.
static int uac_best_rate(const uint8_t *p, int n) {
    int nr = p[7];
    if (n < (nr ? 8 + 3 * nr : 14)) return -1;
    for (int r = 0; r < UAC_NRATES; r++) {
        if (!nr) {  // continuous range
            if (uac_rates[r] >= uac_le24(p + 8) && uac_rates[r] <= uac_le24(p + 11)) return r;
        } else {
            for (int i = 0; i < nr; i++) if (uac_le24(p + 8 + 3 * i) == uac_rates[r]) return r;
        }
    }
    return -1;
}

// Find the best capture format in a full configuration descriptor. want_iface < 0 accepts any interface.
// The input is untrusted: every read is bounded by both bLength and len. Returns 1 and fills *out, else 0.
static int uac_find_mic(const uint8_t *d, size_t len, int want_iface, UacFormat *out) {
    UacFormat cur = {0};
    int found = 0, best = 0, in_as = 0, pcm = 0, rate = -1, have_ep = 0;

    if (len >= 4 && d[1] == 0x02) {  // honor wTotalLength when it is shorter than what was read
        size_t total = d[2] | (size_t)d[3] << 8;
        if (total < len) len = total;
    }
    for (size_t pos = 0;;) {
        const uint8_t *p = d + pos;
        size_t left = len - pos;
        int n = left >= 2 ? p[0] : 0;
        int ok = n >= 2 && (size_t)n <= left;

        if (!ok || p[1] == 0x04) {  // an interface descriptor or the end closes the current alternate setting
            if (in_as && pcm && rate >= 0 && have_ep &&
                (uint32_t)cur.max_packet >= ((uac_rates[rate] + 999u) / 1000u) * 2u * cur.channels) {
                int score = 1000 - 10 * rate - cur.channels;
                if (score > best) {
                    best = score;
                    found = 1;
                    *out = cur;
                    out->rate = uac_rates[rate];
                }
            }
            if (!ok) return found;
            memset(&cur, 0, sizeof cur);
            pcm = have_ep = 0;
            rate = -1;
            // Audio, AudioStreaming, protocol 0 (protocol 0x20 is Audio Class 2, which this parser does not speak)
            in_as = n >= 9 && p[5] == 0x01 && p[6] == 0x02 && p[7] == 0x00 && p[3] != 0 &&
                    (want_iface < 0 || p[2] == want_iface);
            if (in_as) {
                cur.iface = p[2];
                cur.alt = p[3];
            }
        } else if (in_as && p[1] == 0x24 && n >= 7 && p[2] == 0x01) {  // AS_GENERAL: wFormatTag 1 = PCM
            pcm = p[5] == 0x01 && p[6] == 0x00;
        } else if (in_as && p[1] == 0x24 && n >= 8 && p[2] == 0x02) {  // FORMAT_TYPE
            rate = -1;
            if (p[3] == 1 && (p[4] == 1 || p[4] == 2) && p[5] == 2 && p[6] == 16) {
                cur.channels = p[4];
                cur.fixed_rate = p[7] == 1;
                rate = uac_best_rate(p, n);
            }
        } else if (in_as && !have_ep && p[1] == 0x05 && n >= 7) {
            uint16_t mp = p[4] | (uint16_t)p[5] << 8;
            // isochronous IN data endpoint (not feedback), one transaction per interval
            if ((p[2] & 0x80) && (p[3] & 0x03) == 1 && (p[3] & 0x30) != 0x10 && !(mp & 0x1800) && (mp & 0x7ff)) {
                cur.ep = p[2];
                cur.max_packet = mp & 0x7ff;
                have_ep = 1;
            }
        } else if (in_as && have_ep && p[1] == 0x25 && n >= 4 && p[2] == 0x01) {
            cur.freq_ctrl = p[3] & 1;
        }
        pos += (size_t)n;
    }
}

// ================================================================ rate converter: s16le mono or stereo -> 16 kHz mono
#define RS_TAPS   64
#define RS_PHASES 64
typedef struct {
    uint32_t rate, acc;  // acc: next output's position after the current sample, in 1/16000 of an input sample
    int      channels, at;
    int16_t  hist[2 * RS_TAPS];  // written twice, so the last RS_TAPS samples are always contiguous
    int16_t  coef[RS_PHASES + 1][RS_TAPS];
} Resampler;

// Windowed-sinc low-pass, cut below the lower of the two Nyquist limits. Every phase sums to exactly 1.0 (Q15).
static void rs_init(Resampler *r, uint32_t rate, int channels) {
    const double pi = 3.14159265358979323846;
    double fc = 0.43 * (rate < MIC_RATE ? rate : MIC_RATE) / rate;  // cycles per input sample
    memset(r, 0, sizeof *r);
    r->rate = rate;
    r->channels = channels;
    if (rate == MIC_RATE) return;
    for (int ph = 0; ph <= RS_PHASES; ph++) {
        double c[RS_TAPS], sum = 0;
        int isum = 0;
        for (int k = 0; k < RS_TAPS; k++) {
            double t = k - (RS_TAPS / 2 - 1) - (double)ph / RS_PHASES;
            double w = 0.5 + 0.5 * cos(2 * pi * t / RS_TAPS);
            double s = fabs(t) < 1e-9 ? 2 * fc : sin(2 * pi * fc * t) / (pi * t);
            sum += c[k] = s * w;
        }
        for (int k = 0; k < RS_TAPS; k++) isum += r->coef[ph][k] = (int16_t)lrint(c[k] / sum * 32768.0);
        r->coef[ph][RS_TAPS / 2 - 1 + (ph > RS_PHASES / 2)] += (int16_t)(32768 - isum);
    }
}

// Convert whole input frames. Returns samples written; *used gets the bytes consumed (it stops when out is full).
static size_t rs_run(Resampler *r, const uint8_t *in, size_t bytes, int16_t *out, size_t cap, size_t *used) {
    size_t frame = 2u * (size_t)r->channels, n = 0, pos = 0;
    size_t burst = r->rate < MIC_RATE ? MIC_RATE / r->rate + 1 : 1;  // most outputs one input frame can cause
    for (; bytes - pos >= frame && cap - n >= burst; pos += frame) {
        int s = (int16_t)(in[pos] | in[pos + 1] << 8);
        if (r->channels == 2) s = (s + (int16_t)(in[pos + 2] | in[pos + 3] << 8)) / 2;
        if (r->rate == MIC_RATE) {
            out[n++] = (int16_t)s;
            continue;
        }
        r->hist[r->at] = r->hist[r->at + RS_TAPS] = (int16_t)s;
        r->at = (r->at + 1) % RS_TAPS;
        const int16_t *h = r->hist + r->at;  // oldest first
        for (; r->acc < MIC_RATE; r->acc += r->rate) {
            uint32_t f = r->acc * RS_PHASES;  // phase, then the remainder interpolates between two phases
            const int16_t *a = r->coef[f / MIC_RATE], *b = a + RS_TAPS;
            int64_t sa = 0, sb = 0;
            for (int k = 0; k < RS_TAPS; k++) {
                sa += h[k] * a[k];
                sb += h[k] * b[k];
            }
            int64_t v = (sa + (sb - sa) * (int32_t)(f % MIC_RATE) / MIC_RATE + 16384) >> 15;
            out[n++] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        r->acc -= MIC_RATE;
    }
    *used = pos;
    return n;
}

#ifdef __wii__
// ================================================================ capture
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/machine/processor.h>
#include <ogc/usb.h>

#define XFERS      2          // transfers in flight
#define PACKETS    8          // packets (1 ms each at full speed) per transfer
#define PKT_MAX    1024
#define RING_BYTES 131072u    // raw device samples: 0.68 s at 48 kHz stereo
#define CTL_BYTES  4096       // webcams with a microphone have configuration descriptors of several KB
#define MAX_ERRORS 8          // consecutive failed transfers before giving up
#define STALL_MS   1000

#define IOCTL_SETALTERNATE   7
#define IOCTL_CANCELENDPOINT 17

typedef struct { uint16_t *sizes; uint8_t *data; } Xfer;  // both 32-byte aligned, in MEM2

static s32 ven_fd = -1;     // libogc's own /dev/usb/ven descriptor, seen by __wrap_IOS_Open
static uint8_t *ring, *ctl;
static int16_t *pcm;
static Xfer xf[XFERS];
static Resampler rs;

static MicState state;
static char err[112];
static s32 dev = -1;        // open v5 device id (negative for /dev/usb/ven devices), valid while have_dev
static int have_dev, streaming_alt;
static s32 dev_id;
static UacFormat fmt;
static uint32_t seen_sig;
static uint64_t next_scan, last_data;
static uint32_t last_head;
static size_t out_n;
static int level;

// Shared with the completion callbacks, which run in interrupt context.
static volatile int running, removed, in_flight, errors, last_error;
static volatile uint32_t head, tail;  // free-running byte counters
static uint32_t pkt_req, frame_mask;

#define BARRIER() __asm__ volatile("" ::: "memory")  // keep ring data and its counter in order for the compiler

static uint64_t now_ms(void) { return ticks_to_millisecs(gettime()); }

static int set_error(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    vsnprintf(err, sizeof err, f, ap);
    va_end(ap);
    state = MIC_ERROR;
    return -1;
}

// libogc opens /dev/usb/ven itself and keeps the descriptor private, but it has no call for the v5 SETALTERNATE
// request that tells IOS about the isochronous endpoint. The Makefile links with --wrap=IOS_Open and
// --wrap=IOS_Close so that we track the live descriptor cleanly.
s32 __real_IOS_Open(const char *path, u32 mode);
s32 __wrap_IOS_Open(const char *path, u32 mode);
s32 __wrap_IOS_Open(const char *path, u32 mode) {
    s32 fd = __real_IOS_Open(path, mode);
    if (fd >= 0 && path && strcmp(path, "/dev/usb/ven") == 0) {
        u32 irq;
        _CPU_ISR_Disable(irq);
        ven_fd = fd;
        _CPU_ISR_Restore(irq);
    }
    return fd;
}

s32 __real_IOS_Close(s32 fd);
s32 __wrap_IOS_Close(s32 fd);
s32 __wrap_IOS_Close(s32 fd) {
    u32 irq;
    _CPU_ISR_Disable(irq);
    if (fd >= 0 && fd == ven_fd) ven_fd = -1;
    _CPU_ISR_Restore(irq);
    return __real_IOS_Close(fd);
}

static u32 dma_len32(u32 n) { return (n + 31u) & ~31u; }

// A v5 ioctl whose 32-byte input is { device id, 0, one byte at offset 8 }.
static s32 ven_ioctl(int cmd, uint8_t arg) {
    if (ven_fd < 0) return -1;
    memset(ctl, 0, 32);
    memcpy(ctl, &dev, 4);
    ctl[8] = arg;
    DCFlushRange(ctl, 32);
    return IOS_Ioctl(ven_fd, cmd, ctl, 32, NULL, 0);
}

// ---------------------------------------------------------------- completion side (interrupt context: no floats)
static s32 on_iso(s32 result, void *ud);

static s32 submit(Xfer *x) {
    for (int i = 0; i < PACKETS; i++) x->sizes[i] = (uint16_t)pkt_req;  // IOS overwrites these with actual sizes
    DCFlushRange(x->sizes, 32);
    DCInvalidateRange(x->data, dma_len32(PACKETS * pkt_req));
    in_flight++;
    s32 r = USB_ReadIsoMsgAsync(dev, fmt.ep, PACKETS, x->sizes, x->data, on_iso, x);
    if (r < 0) {
        in_flight--;
        last_error = r;
    }
    return r;
}

static s32 on_iso(s32 result, void *ud) {
    Xfer *x = ud;
    in_flight--;
    if (!running) return 0;
    if (result < 0) {
        last_error = result;
        errors++;
    } else {
        errors = 0;
        DCInvalidateRange(x->sizes, 32);
        DCInvalidateRange(x->data, dma_len32(PACKETS * pkt_req));
        for (int i = 0; i < PACKETS; i++) {
            uint32_t n = x->sizes[i], h = head;
            if (n > pkt_req) continue;  // per-packet error code
            n &= ~frame_mask;           // whole frames only, so channels can never swap
            if (!n || RING_BYTES - (h - tail) < n) continue;
            uint32_t o = h % RING_BYTES, a = RING_BYTES - o < n ? RING_BYTES - o : n;
            memcpy(ring + o, x->data + (uint32_t)i * pkt_req, a);
            memcpy(ring, x->data + (uint32_t)i * pkt_req + a, n - a);
            BARRIER();
            head = h + n;
        }
    }
    if (removed || errors >= MAX_ERRORS || submit(x) < 0) running = 0;
    return 0;
}

static s32 on_removed(s32 result, void *ud) {
    (void)result;
    (void)ud;
    removed = 1;
    running = 0;
    return 0;
}

// ---------------------------------------------------------------- device side (main thread)
static int wait_idle(int ms) {
    while (in_flight > 0 && ms-- > 0) usleep(1000);
    return in_flight <= 0;
}

// 0 once the device is on the alternate setting.
static int set_alt(uint8_t alt) {
    s32 r = ven_ioctl(IOCTL_SETALTERNATE, alt);
    if (r >= 0) {
        DCInvalidateRange(ctl, 32);
        s32 g = USB_ReadCtrlMsg(dev, 0x81, USB_REQ_GETINTERFACE, 0, fmt.iface, 1, ctl);
        if (g >= 0) DCInvalidateRange(ctl, 32);
        if (g < 0 || ctl[0] == alt) return 0;
    }
    return USB_SetAlternativeInterface(dev, fmt.iface, alt) < 0 ? -1 : 0;
}

// Stop streaming. Safe at any time; late completions only ever touch our permanent buffers.
static void quiesce(void) {
    running = 0;
    if (!wait_idle(60) && !removed) {
        ven_ioctl(IOCTL_CANCELENDPOINT, fmt.ep);
        wait_idle(200);
    }
    if (streaming_alt && !removed) set_alt(0);
    streaming_alt = 0;
}

static void drop_device(void) {
    if (!have_dev) return;
    quiesce();
    USB_CloseDevice(&dev);  // also fires and clears on_removed
    have_dev = 0;
}

// Set and read back the sampling frequency. Returns the rate the device really runs at, 0 if it cannot be known.
static uint32_t set_rate(void) {
    if (!fmt.freq_ctrl) return fmt.fixed_rate ? fmt.rate : 0;
    memset(ctl, 0, 32);
    ctl[0] = (uint8_t)fmt.rate;
    ctl[1] = (uint8_t)(fmt.rate >> 8);
    ctl[2] = (uint8_t)(fmt.rate >> 16);
    DCFlushRange(ctl, 32);
    s32 w = USB_WriteCtrlMsg(dev, 0x22, 0x01, 0x0100, fmt.ep, 3, ctl);
    memset(ctl, 0, 32);
    DCFlushRange(ctl, 32);
    s32 r = USB_ReadCtrlMsg(dev, 0xA2, 0x81, 0x0100, fmt.ep, 3, ctl);
    if (r >= 0) DCInvalidateRange(ctl, 32);
    uint32_t got = uac_le24(ctl);
    if (r >= 0 && got >= 8000 && got <= 48000) return got;
    return w >= 0 || fmt.fixed_rate ? fmt.rate : 0;
}

// Read the configuration descriptor of an opened device and look for a microphone on this interface.
static int parse_device(int iface) {
    DCInvalidateRange(ctl, 32);
    if (USB_ReadCtrlMsg(dev, 0x80, USB_REQ_GETDESCRIPTOR, 0x0200, 0, 9, ctl) < 0) return -1;
    DCInvalidateRange(ctl, 32);
    if (ctl[1] != 0x02) return -1;
    int total = ctl[2] | ctl[3] << 8;
    uint8_t cfg = ctl[5];
    if (total > CTL_BYTES) total = CTL_BYTES;
    if (total < 9) return -1;
    DCInvalidateRange(ctl, dma_len32((u32)total));
    if (USB_ReadCtrlMsg(dev, 0x80, USB_REQ_GETDESCRIPTOR, 0x0200, 0, (u16)total, ctl) < 0) return -1;
    DCInvalidateRange(ctl, dma_len32((u32)total));
    if (!uac_find_mic(ctl, (size_t)total, iface, &fmt)) return 0;
    // Another driver may share this composite device: configure it only if nobody has.
    DCInvalidateRange(ctl, 32);
    s32 gc = USB_ReadCtrlMsg(dev, 0x80, USB_REQ_GETCONFIG, 0, 0, 1, ctl);
    if (gc >= 0) DCInvalidateRange(ctl, 32);
    if (gc >= 0 && ctl[0] == 0) USB_SetConfiguration(dev, cfg);
    return 1;
}

// 1 = AudioStreaming, 0 = something else, -1 = IOS would not say. Does not open or resume the device.
static int is_audio_stream(s32 id) {
    usb_devdesc dd;
    if (USB_GetDescriptors(id, &dd) < 0) return -1;
    int yes = 0;
    if (dd.configurations && dd.bNumConfigurations && dd.configurations[0].interfaces) {
        const usb_interfacedesc *u = &dd.configurations[0].interfaces[0];
        yes = u->bInterfaceClass == 0x01 && u->bInterfaceSubClass == 0x02;
    }
    USB_FreeDescriptors(&dd);
    return yes;
}

static void scan(void) {
    static usb_device_entry list[32] ATTRIBUTE_ALIGN(32);
    u8 n = 0;
    // Asking for the audio class leaves out /dev/usb/hid, so keyboards are never even looked at.
    if (USB_GetDeviceList(list, 32, 0x01, &n) < 0) return;
    uint32_t sig = 2166136261u ^ n;
    int still = 0;
    for (int i = 0; i < n; i++) {
        sig = (sig ^ (uint32_t)list[i].device_id) * 16777619u;
        if (have_dev && list[i].device_id == dev_id) still = 1;
    }
    if (sig == seen_sig && !removed) return;
    seen_sig = sig;
    if (have_dev && still && !removed) return;
    drop_device();
    removed = 0;
    state = MIC_NONE;
    err[0] = 0;

    for (int i = 0; i < n && !have_dev; i++) {
        const usb_device_entry *e = &list[i];
        if (e->vid == 0x0b95 || (e->vid == 0x05ac && e->pid == 0x1402)) continue;  // the Ethernet adapter
        int iface = (e->token >> 8) & 0xff, alts = e->token & 0xff;
        int as = is_audio_stream(e->device_id);
        if (as < 0 && alts >= 2) {  // some devices answer only after a resume
            USB_ResumeDevice(e->device_id);
            as = is_audio_stream(e->device_id);
            if (as <= 0) USB_SuspendDevice(e->device_id);
        }
        if (as <= 0 || USB_OpenDevice(e->device_id, e->vid, e->pid, &dev) < 0) continue;
        int r = parse_device(iface);
        if (r > 0) {
            have_dev = 1;
            dev_id = e->device_id;
            USB_DeviceRemovalNotifyAsync(dev, on_removed, NULL);
            state = MIC_READY;
            err[0] = 0;
        } else {
            USB_CloseDevice(&dev);
            if (r < 0) set_error("USB audio device does not answer descriptor requests");
            else if (state != MIC_ERROR) set_error("USB audio device has no 16-bit PCM microphone format");
        }
    }
}

// Convert whatever has arrived.
static void drain(void) {
    int peak = 0;
    while (head != tail) {
        uint32_t t = tail, o = t % RING_BYTES, n = head - t;
        size_t used = 0;
        BARRIER();
        if (n > RING_BYTES - o) n = RING_BYTES - o;
        size_t made = rs_run(&rs, ring + o, n, pcm + out_n, MIC_MAX_BYTES / 2 - out_n, &used);
        for (size_t i = 0; i < made; i++) {
            int v = pcm[out_n + i];
            if (v < 0) v = -v;
            if (v > peak) peak = v;
        }
        out_n += made;
        tail = t + (uint32_t)used;
        if (!used) {  // full: 5 seconds are in. Pad the last few samples so mic_bytes() reaches MIC_MAX_BYTES.
            running = 0;
            while (out_n < MIC_MAX_BYTES / 2) pcm[out_n++] = 0;
            break;
        }
    }
    peak = peak * 100 / 32768;
    level = peak > level ? peak : level * 7 / 8;
}

// ================================================================ API
int mic_init(void *(*mem2_alloc)(size_t)) {
    if (ring) return 0;
    if (!mem2_alloc) return set_error("mic_init: missing allocator");
    uint8_t *p = mem2_alloc(RING_BYTES + MIC_MAX_BYTES + CTL_BYTES + XFERS * (PACKETS * PKT_MAX + 32));
    if (!p || ((u32)p & 31)) return set_error("no MEM2 for the microphone buffers");
    pcm = (int16_t *)(p + RING_BYTES);
    ctl = p + RING_BYTES + MIC_MAX_BYTES;
    for (int i = 0; i < XFERS; i++) {
        uint8_t *q = ctl + CTL_BYTES + i * (PACKETS * PKT_MAX + 32);
        xf[i].sizes = (uint16_t *)q;
        xf[i].data = q + 32;
    }
    ring = p;
    if (USB_Initialize() < 0) return set_error("USB_Initialize failed");
    return 0;
}

MicState mic_poll(void) {
    if (!ring) return state;
    uint64_t now = now_ms();
    if (state == MIC_RECORDING) {
        drain();
        if (removed) {
            set_error("microphone unplugged");
        } else if (out_n < MIC_MAX_BYTES / 2) {
            if (head != last_head) {
                last_head = head;
                last_data = now;
            }
            if (!running) set_error("isochronous USB transfers failed (IOS error %d)", last_error);
            else if (now - last_data > STALL_MS) set_error("microphone sent no audio for %d ms", STALL_MS);
        }
        if (state == MIC_ERROR) quiesce();
        return state;
    }
    if (now >= next_scan) {
        next_scan = now + 1000;
        scan();
    }
    return state;
}

int mic_start(void) {
    if (state == MIC_RECORDING) return 0;
    if (!ring || !have_dev || removed) return err[0] ? -1 : set_error("no USB microphone");
    if (in_flight > 0) return set_error("a USB transfer never finished: restart the app to record");
    out_n = 0;
    level = 0;
    head = tail = last_head = 0;
    errors = last_error = 0;
    err[0] = 0;

    streaming_alt = 1;
    if (set_alt(fmt.alt) != 0) {
        quiesce();
        return set_error("microphone refused alternate setting %d", fmt.alt);
    }
    uint32_t rate = set_rate();
    if (!rate) {
        quiesce();
        return set_error("microphone refused %u Hz", (unsigned)fmt.rate);
    }
    rs_init(&rs, rate, fmt.channels);
    pkt_req = fmt.max_packet < PKT_MAX ? fmt.max_packet : PKT_MAX;
    frame_mask = 2u * fmt.channels - 1;

    u32 irq;
    s32 r = 0;
    running = 1;
    for (int i = 0; i < XFERS && r >= 0; i++) {
        _CPU_ISR_Disable(irq);
        r = running ? submit(&xf[i]) : -1;
        _CPU_ISR_Restore(irq);
    }
    if (r < 0) {
        int code = last_error;
        quiesce();
        return set_error("IOS refused isochronous USB transfers (error %d)", code);
    }
    last_data = now_ms();
    state = MIC_RECORDING;
    return 0;
}

size_t mic_stop(const int16_t **out) {
    if (state == MIC_RECORDING) {
        quiesce();
        drain();
        state = removed ? MIC_NONE : MIC_READY;
    }
    level = 0;
    if (out) *out = pcm;
    return out_n * 2;
}

size_t mic_bytes(void) { return out_n * 2; }
int mic_level(void) { return level; }
const char *mic_error(void) { return err; }

void mic_shutdown(void) {
    drop_device();
    ring = NULL;  // mic_poll and mic_start do nothing from here on
    state = MIC_NONE;
}
#endif
