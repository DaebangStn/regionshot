/* Shared by the capture process and the editor: the PNG writer, the screen's DPI and the resident's socket. */
#pragma once
#include <X11/Xlib.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <zlib.h>

typedef struct { uint8_t *p; size_t n; } Buf;

static void die(const char *m) { fprintf(stderr, "regionshot: %s\n", m); exit(1); }
static void *xmalloc(size_t n) { void *p = malloc(n); if (!p) die("out of memory"); return p; }

static int screen_dpi(Display *d) {
    const char *v = XGetDefault(d, "Xft", "dpi");
    return v && atoi(v) > 0 ? atoi(v) : 96;
}

static int sock_addr(struct sockaddr_un *a) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX; /* abstract name: nothing on disk, gone with the process */
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "regionshot-%d-%s", getuid(), XDisplayName(NULL));
    return offsetof(struct sockaddr_un, sun_path) + 1 + n;
}

/* ---- PNG: rows Up-filtered, strips deflated in parallel and joined into one zlib stream ---- */

typedef struct { const uint32_t *px; int stride, w, y0, y1, last; uint8_t *out; size_t n, raw; uLong adler; } Strip;

static void *deflate_strip(void *arg) {
    Strip *s = arg;
    size_t row = 1 + (size_t)s->w * 3;
    s->raw = row * (s->y1 - s->y0);
    uint8_t *raw = xmalloc(s->raw), *o = raw;
    for (int y = s->y0; y < s->y1; y++) {
        const uint32_t *c = s->px + (size_t)y * s->stride, *u = y ? c - s->stride : NULL;
        *o++ = 2; /* filter: Up */
        for (int x = 0; x < s->w; x++) {
            uint32_t a = c[x], b = u ? u[x] : 0;
            *o++ = (a >> 16) - (b >> 16); *o++ = (a >> 8) - (b >> 8); *o++ = a - b;
        }
    }
    s->adler = adler32(adler32(0, NULL, 0), raw, s->raw);
    z_stream z = {0};
    if (deflateInit2(&z, 1, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK) die("deflateInit2");
    size_t cap = deflateBound(&z, s->raw) + 64;
    s->out = xmalloc(cap);
    z.next_in = raw; z.avail_in = s->raw; z.next_out = s->out; z.avail_out = cap;
    int r = deflate(&z, s->last ? Z_FINISH : Z_FULL_FLUSH);
    if (r != (s->last ? Z_STREAM_END : Z_OK) || z.avail_in) die("deflate");
    s->n = z.total_out;
    deflateEnd(&z); free(raw);
    return NULL;
}

static uint8_t *put32(uint8_t *p, uint32_t v) { v = htonl(v); memcpy(p, &v, 4); return p + 4; }
static uint8_t *chunk(uint8_t *p, const char *type, const uint8_t *d, size_t n) {
    p = put32(p, n);
    uint8_t *t = p;
    memcpy(p, type, 4);
    if (d) memcpy(p + 4, d, n); /* NULL: the body is already in place */
    return put32(p + 4 + n, crc32(0, t, n + 4));
}

static Buf encode_png(const uint32_t *px, int stride, int w, int h, int dpi) {
    enum { MAX = 16 };
    int n = h / 64 < 1 ? 1 : h / 64 > MAX ? MAX : h / 64;
    Strip s[MAX]; pthread_t th[MAX];
    for (int i = 0; i < n; i++) {
        s[i] = (Strip){.px = px, .stride = stride, .w = w, .y0 = (long)h * i / n, .y1 = (long)h * (i + 1) / n,
                       .last = i == n - 1};
        if (pthread_create(&th[i], NULL, deflate_strip, &s[i])) die("pthread_create");
    }
    size_t z = 2 + 4;
    for (int i = 0; i < n; i++) { pthread_join(th[i], NULL); z += s[i].n; }

    Buf b = {.p = xmalloc(z + 128)};
    uint8_t *p = b.p, hdr[13], phys[9];
    memcpy(p, "\x89PNG\r\n\x1a\n", 8); p += 8;
    put32(put32(hdr, w), h); memcpy(hdr + 8, "\x08\x02\0\0", 5); /* 8-bit RGB */
    p = chunk(p, "IHDR", hdr, 13);
    uint32_t ppm = dpi / 0.0254 + 0.5; /* the screen's real density, so 200 % captures paste at the size seen */
    put32(put32(phys, ppm), ppm); phys[8] = 1;
    p = chunk(p, "pHYs", phys, 9);
    uint8_t *d = p + 8;
    *d++ = 0x78; *d++ = 0x01;
    uLong ad = adler32(0, NULL, 0);
    for (int i = 0; i < n; i++) {
        memcpy(d, s[i].out, s[i].n); d += s[i].n;
        ad = adler32_combine(ad, s[i].adler, s[i].raw);
        free(s[i].out);
    }
    put32(d, ad);
    p = chunk(p, "IDAT", NULL, z);
    p = chunk(p, "IEND", NULL, 0);
    b.n = p - b.p;
    return b;
}
