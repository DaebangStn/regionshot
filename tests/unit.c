/* The parts that need no display: the PNG writer, the shrinking, the messages. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include "ipc.h"
#include "png.h"
#include "shrink.h"

#define CHECK(ok, ...) \
    do { \
        if (!(ok)) { \
            warn("unit.c:%d: %s", __LINE__, #ok); \
            die(__VA_ARGS__); \
        } \
    } while (0)

static uint32_t read32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return ntohl(v);
}

/* Reads a PNG as strictly as a stranger would: every checksum, every row. */
static void check_png(const uint32_t *px, int stride, int w, int h) {
    Buf png = png_encode(px, stride, w, h, 192);
    CHECK(png.n > 8 && !memcmp(png.p, "\x89PNG\r\n\x1a\n", 8), "%dx%d", w, h);
    size_t row = 1 + (size_t)w * 3, n = 0;
    uint8_t *raw = xmalloc(row * h);
    int density = 0;
    for (const uint8_t *p = png.p + 8, *end = png.p + png.n; p < end; p += n + 12) {
        n = read32(p);
        CHECK(p + n + 12 <= end, "%dx%d", w, h);
        CHECK(read32(p + 8 + n) == crc32(0, p + 4, n + 4), "%.4s of %dx%d", p + 4, w, h);
        if (!memcmp(p + 4, "IHDR", 4)) CHECK(read32(p + 8) == (uint32_t)w && read32(p + 12) == (uint32_t)h, "%dx%d", w, h);
        if (!memcmp(p + 4, "pHYs", 4)) density = read32(p + 8);
        if (!memcmp(p + 4, "IDAT", 4)) {
            uLongf got = row * h;
            CHECK(uncompress(raw, &got, p + 8, n) == Z_OK && got == row * h, "%dx%d", w, h);
        }
    }
    CHECK(density == 7559, "%d", density);
    for (int y = 0; y < h; y++) {
        uint8_t *r = raw + y * row;
        CHECK(r[0] == 2, "row %d", y);
        for (size_t i = 1; i < row; i++)
            if (y) r[i] += r[i - row];
        for (int x = 0; x < w; x++) {
            uint32_t c = r[1 + x * 3] << 16 | r[2 + x * 3] << 8 | r[3 + x * 3];
            CHECK(c == (px[(size_t)y * stride + x] & 0xffffff), "%dx%d at %d,%d", w, h, x, y);
        }
    }
    free(raw);
    free(png.p);
}

static void test_png(void) {
    enum { W = 1500, H = 900 };
    uint32_t *px = xmalloc(W * H * 4);
    for (int i = 0; i < W * H; i++) px[i] = i / W % 7 < 3 ? 0xff204060 : (uint32_t)rand(); /* equal rows and noise */
    static const int SIZES[][2] = {{1, 1}, {1, 900}, {1500, 1}, {3, 2}, {333, 121}, {1499, 899}, {1500, 900}};
    for (size_t k = 0; k < sizeof SIZES / sizeof *SIZES; k++) check_png(px, W, SIZES[k][0], SIZES[k][1]);
    free(px);
}

/* Against the plain definition: the mean of the area, computed in floating point. */
static void test_shrink(void) {
    enum { W = 211, H = 97 };
    uint32_t px[W * H], out[W * H];
    for (int i = 0; i < W * H; i++) px[i] = rand();
    static const double SCALES[] = {1, 1.25, 1.7, 2, 3.33, 11, 60};
    for (size_t s = 0; s < sizeof SCALES / sizeof *SCALES; s++) {
        double scale = SCALES[s];
        int w = ceil(W / scale), h = ceil(H / scale);
        image_shrink(px, W, W, H, scale, out, W, w, h);
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) {
                double sum[3] = {0}, area = 0;
                for (int y = j * scale; y < H && y < (j + 1) * scale; y++)
                    for (int x = i * scale; x < W && x < (i + 1) * scale; x++) {
                        double a = (fmin(x + 1, (i + 1) * scale) - fmax(x, i * scale)) * (fmin(y + 1, (j + 1) * scale) - fmax(y, j * scale));
                        for (int c = 0; c < 3; c++) sum[c] += a * (px[y * W + x] >> 8 * c & 255);
                        area += a;
                    }
                for (int c = 0; c < 3; c++) {
                    double got = out[j * W + i] >> 8 * c & 255;
                    CHECK(fabs(got - sum[c] / area) <= 1.1, "scale %g at %d,%d: %g, not %g", scale, i, j, got, sum[c] / area);
                }
                CHECK(out[j * W + i] >> 24 == 255, "alpha");
            }
    }
    for (int i = 0; i < W * H; i++) px[i] = 0xff17a3fe;
    image_shrink(px, W, W, H, 1.37, out, W, 154, 71);
    for (int i = 0; i < 154; i++) CHECK(out[i] == 0xff17a3fe, "a flat colour stays what it is: %08x", out[i]);
}

static void test_ipc(void) {
    char name[64];
    snprintf(name, sizeof name, "regionshot-unit-%d", getpid());
    CHECK(ipc_connect(name) < 0, "nobody listens yet");
    int listener = ipc_listen(name);
    CHECK(listener >= 0 && ipc_listen(name) < 0, "one listener");
    pid_t child = fork();
    if (!child) {
        Shared s = shared_new(100000);
        memset(s.p, 7, s.n);
        Message m = {.what = MSG_PICTURE, .w = 100, .h = 250};
        strcpy(m.text, "/a path/with 한글.png");
        _exit(!ipc_tell(name, &m, s.fd) || !ipc_tell(name, &(Message){.what = MSG_QUIT}, -1));
    }
    Message m;
    Shared s;
    int fd, c = ipc_accept(listener);
    CHECK(ipc_receive(c, &m, &fd) && fd >= 0, "a message with memory");
    CHECK(m.what == MSG_PICTURE && m.h == 250 && !strcmp(m.text, "/a path/with 한글.png"), "%s", m.text);
    CHECK(shared_map(fd, 100000, &s) && ((char *)s.p)[99999] == 7, "the memory");
    CHECK(!ipc_receive(c, &m, &fd) && fd < 0, "then nothing");
    CHECK(!shared_map(dup(s.fd), s.n + 1, &(Shared){0}), "less than it is said to be");
    shared_free(&s);
    close(c);
    c = ipc_accept(listener);
    CHECK(ipc_receive(c, &m, &fd) && m.what == MSG_QUIT && fd < 0 && !*m.text, "a message without");
    int status;
    waitpid(child, &status, 0);
    CHECK(!status, "the sender");
}

int main(void) {
    test_png();
    test_shrink();
    test_ipc();
    puts("unit: ok");
    return 0;
}
