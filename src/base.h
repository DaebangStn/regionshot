/* What every part of both programs uses: errors, memory, time, threads, starting the other program. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A build with another name (make bench) runs beside the installed one: its own sockets, window and D-Bus name. */
#ifndef APP_NAME
#define APP_NAME "regionshot"
#endif
#ifndef VERSION
#define VERSION "(development)"
#endif

typedef struct {
    uint8_t *p;
    size_t n;
} Buf;

_Noreturn void die(const char *format, ...) __attribute__((format(printf, 1, 2)));
void warn(const char *format, ...) __attribute__((format(printf, 1, 2)));
void *xmalloc(size_t n);

double now_ms(void);
/* "trace <ms> <what>" on stderr when REGIONSHOT_TRACE is set; tests/bench.py reads it. */
void trace(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* Runs part(ctx, 0 .. parts-1) at the same time and returns when all are done. */
enum { MAX_PARTS = 8 };
int parts_for(size_t work, size_t least); /* how many parts are worth it for that much work, at least `least` each */
void parallel(int parts, void (*part)(void *ctx, int i), void *ctx);

/* Starts a program from this program's own folder; nobody waits for its end. */
bool start_program(const char *name, const char *arg);
