#include "shrink.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { ONE = 1 << 12 }; /* the weights of one output pixel add up to this */

/* For each output pixel along one axis: the source pixels it covers and how much of each. */
typedef struct {
    int most; /* source pixels per output pixel, at most */
    int *first, *count;
    uint16_t *weight; /* `most` for each output pixel */
} Axis;

typedef struct {
    const uint32_t *px;
    uint32_t *out;
    int stride, out_stride, w, h, parts;
    Axis across, down;
} Shrinking;

static Axis axis_new(int from, int to, double scale) {
    Axis a = {.most = (int)ceil(scale) + 1};
    a.first = xmalloc(to * sizeof *a.first);
    a.count = xmalloc(to * sizeof *a.count);
    a.weight = xmalloc((size_t)to * a.most * sizeof *a.weight);
    for (int i = 0; i < to; i++) {
        double begin = fmin(i * scale, from - 1), end = fmin((i + 1) * scale, from);
        if (end <= begin) end = begin + 1;
        int first = begin, n = (int)ceil(end - 1e-9) - first, sum = 0, largest = 0;
        if (n < 1) n = 1;
        if (n > a.most) n = a.most;
        uint16_t *w = a.weight + (size_t)i * a.most;
        for (int k = 0; k < n; k++) {
            double part = fmin(end, first + k + 1) - fmax(begin, first + k);
            w[k] = lround(fmax(part, 0) / (end - begin) * ONE);
            sum += w[k];
            if (w[k] > w[largest]) largest = k;
        }
        w[largest] += ONE - sum; /* exactly ONE, so that a flat colour stays what it is */
        a.first[i] = first;
        a.count[i] = n;
    }
    return a;
}

static void axis_free(Axis *a) {
    free(a->first);
    free(a->count);
    free(a->weight);
}

static void shrink_row(const Shrinking *s, const uint32_t *in, uint16_t *out) { /* three channels, 8.8 bits each */
    const Axis *a = &s->across;
    for (int i = 0; i < s->w; i++) {
        const uint32_t *p = in + a->first[i];
        const uint16_t *weight = a->weight + (size_t)i * a->most;
        uint32_t r = 0, g = 0, b = 0;
        for (int k = 0, n = a->count[i]; k < n; k++) {
            r += (p[k] >> 16 & 255) * weight[k];
            g += (p[k] >> 8 & 255) * weight[k];
            b += (p[k] & 255) * weight[k];
        }
        *out++ = r >> 4;
        *out++ = g >> 4;
        *out++ = b >> 4;
    }
}

static void shrink_part(void *ctx, int part) {
    const Shrinking *s = ctx;
    size_t n = (size_t)s->w * 3;
    uint16_t *row = xmalloc(n * sizeof *row);
    uint32_t *sum = xmalloc(n * sizeof *sum);
    int row_is = -1; /* neighbouring output rows share a source row */
    for (int j = (long)s->h * part / s->parts; j < (long)s->h * (part + 1) / s->parts; j++) {
        const uint16_t *weight = s->down.weight + (size_t)j * s->down.most;
        memset(sum, 0, n * sizeof *sum);
        for (int k = 0; k < s->down.count[j]; k++) {
            int y = s->down.first[j] + k;
            uint32_t w = weight[k];
            if (!w) continue;
            if (y != row_is) shrink_row(s, s->px + (size_t)y * s->stride, row);
            row_is = y;
            for (size_t i = 0; i < n; i++) sum[i] += row[i] * w;
        }
        uint32_t *out = s->out + (size_t)j * s->out_stride;
        for (int i = 0; i < s->w; i++) {
            const uint32_t *c = sum + (size_t)i * 3, half = 1 << 19;
            out[i] = 0xff000000 | (c[0] + half) >> 20 << 16 | (c[1] + half) >> 20 << 8 | (c[2] + half) >> 20;
        }
    }
    free(row);
    free(sum);
}

void image_shrink(const uint32_t *px, int stride, int pw, int ph, double scale, uint32_t *out, int out_stride, int w, int h) {
    Shrinking s = {.px = px, .out = out, .stride = stride, .out_stride = out_stride, .w = w, .h = h,
                   .parts = parts_for((size_t)pw * ph, 200000), .across = axis_new(pw, w, scale), .down = axis_new(ph, h, scale)};
    if (s.parts > h) s.parts = h;
    parallel(s.parts, shrink_part, &s);
    axis_free(&s.across);
    axis_free(&s.down);
}
