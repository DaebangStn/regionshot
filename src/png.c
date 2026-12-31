#include "png.h"

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

typedef struct {
    int y0, y1;
    bool last;
    uint8_t *out;
    size_t n, raw;
    uLong adler, crc;
} Strip;

typedef struct {
    const uint32_t *px;
    int stride, w;
    Strip strip[MAX_PARTS];
} Encoding;

/* One row as PNG wants it: the filter's number, then each byte minus the one above it. */
static uint8_t *filter_row(uint8_t *out, const uint32_t *row, const uint32_t *above, int w) {
    enum { UP = 2 };
    *out++ = UP;
    if (above && !memcmp(row, above, (size_t)w * 4)) { /* most rows of most screens */
        memset(out, 0, (size_t)w * 3);
        return out + (size_t)w * 3;
    }
    for (int x = 0; x < w; x++) {
        uint32_t a = row[x], b = above ? above[x] : 0;
        *out++ = (a >> 16) - (b >> 16);
        *out++ = (a >> 8) - (b >> 8);
        *out++ = a - b;
    }
    return out;
}

/* A few rows at a time, so that the filtered bytes stay in the cache and never need memory of their own. */
static void deflate_strip(void *ctx, int i) {
    Encoding *e = ctx;
    Strip *s = &e->strip[i];
    size_t row = 1 + (size_t)e->w * 3;
    int batch = 65536 / row + 1;
    uint8_t *raw = xmalloc(row * batch);
    z_stream z = {0};
    if (deflateInit2(&z, 1, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK) die("deflateInit2");
    s->raw = row * (s->y1 - s->y0);
    size_t room = deflateBound(&z, s->raw) + 64;
    s->out = xmalloc(room);
    z.next_out = s->out;
    s->adler = adler32(0, NULL, 0);
    for (int y = s->y0; y < s->y1;) {
        int end = y + batch < s->y1 ? y + batch : s->y1;
        uint8_t *o = raw;
        for (; y < end; y++) {
            const uint32_t *px = e->px + (size_t)y * e->stride;
            o = filter_row(o, px, y ? px - e->stride : NULL, e->w);
        }
        s->adler = adler32(s->adler, raw, o - raw);
        z.next_in = raw;
        z.avail_in = o - raw;
        size_t left = room - (z.next_out - s->out);
        z.avail_out = left > UINT32_MAX ? UINT32_MAX : left;
        bool end_of_strip = y == s->y1;
        int r = deflate(&z, !end_of_strip ? Z_NO_FLUSH : s->last ? Z_FINISH : Z_FULL_FLUSH);
        if (r != (end_of_strip && s->last ? Z_STREAM_END : Z_OK) || z.avail_in) die("deflate");
    }
    s->n = z.next_out - s->out;
    s->crc = crc32(crc32(0, NULL, 0), s->out, s->n);
    deflateEnd(&z);
    free(raw);
}

static uint8_t *put32(uint8_t *p, uint32_t v) {
    v = htonl(v);
    memcpy(p, &v, 4);
    return p + 4;
}

static uint8_t *put_chunk(uint8_t *p, const char *type, const uint8_t *data, size_t n) {
    p = put32(p, n);
    uint8_t *start = p;
    memcpy(p, type, 4);
    if (n) memcpy(p + 4, data, n);
    return put32(p + 4 + n, crc32(0, start, n + 4));
}

/* The strips as one zlib stream. The threads have summed their own parts, so here nothing is gone through again. */
static uint8_t *put_image(uint8_t *p, const Strip *strip, int strips, size_t n) {
    p = put32(p, n);
    uint8_t *start = p;
    memcpy(p, "IDAT\x78\x01", 6);
    p += 6;
    uLong crc = crc32(0, start, 6), adler = adler32(0, NULL, 0);
    for (int i = 0; i < strips; i++) {
        memcpy(p, strip[i].out, strip[i].n);
        p += strip[i].n;
        crc = crc32_combine(crc, strip[i].crc, strip[i].n);
        adler = adler32_combine(adler, strip[i].adler, strip[i].raw);
    }
    put32(p, adler);
    return put32(p + 4, crc32(crc, p, 4));
}

Buf png_encode(const uint32_t *px, int stride, int w, int h, int dpi) {
    Encoding e = {.px = px, .stride = stride, .w = w};
    int strips = parts_for((size_t)w * h, 40000);
    if (strips > h) strips = h;
    for (int i = 0; i < strips; i++)
        e.strip[i] = (Strip){.y0 = (long)h * i / strips, .y1 = (long)h * (i + 1) / strips, .last = i == strips - 1};
    parallel(strips, deflate_strip, &e);

    size_t stream = 2 + 4; /* zlib's header and checksum */
    for (int i = 0; i < strips; i++) stream += e.strip[i].n;
    Buf png = {.p = xmalloc(stream + 128)};
    uint8_t *p = png.p, header[13], density[9];
    memcpy(p, "\x89PNG\r\n\x1a\n", 8);
    p += 8;
    put32(put32(header, w), h);
    memcpy(header + 8, "\x08\x02\0\0", 5); /* 8 bits, RGB, not interlaced */
    p = put_chunk(p, "IHDR", header, sizeof header);
    uint32_t per_metre = dpi / 0.0254 + 0.5;
    put32(put32(density, per_metre), per_metre);
    density[8] = 1;
    p = put_chunk(p, "pHYs", density, sizeof density);
    p = put_image(p, e.strip, strips, stream);
    p = put_chunk(p, "IEND", NULL, 0);
    png.n = p - png.p;
    for (int i = 0; i < strips; i++) free(e.strip[i].out);
    return png;
}
