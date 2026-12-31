#define _GNU_SOURCE
#include "base.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void say(const char *format, va_list args) {
    char line[1024];
    vsnprintf(line, sizeof line, format, args);
    fprintf(stderr, APP_NAME ": %s\n", line);
}

void warn(const char *format, ...) {
    va_list args;
    va_start(args, format);
    say(format, args);
    va_end(args);
}

void die(const char *format, ...) {
    va_list args;
    va_start(args, format);
    say(format, args);
    va_end(args);
    exit(1);
}

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory (%zu bytes)", n);
    return p;
}

double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

void trace(const char *format, ...) {
    static int on = -1;
    if (on < 0) on = getenv("REGIONSHOT_TRACE") != NULL;
    if (!on) return;
    char what[PATH_MAX + 64];
    va_list args;
    va_start(args, format);
    vsnprintf(what, sizeof what, format, args);
    va_end(args);
    fprintf(stderr, "trace %.3f %s\n", now_ms(), what);
}

/* ---- threads ---- */

int parts_for(size_t work, size_t least) {
    static long cpus;
    if (!cpus) cpus = sysconf(_SC_NPROCESSORS_ONLN);
    size_t n = work / least;
    if (n > MAX_PARTS) n = MAX_PARTS;
    if (cpus > 0 && n > (size_t)cpus) n = cpus;
    return n ? (int)n : 1;
}

typedef struct {
    void (*part)(void *ctx, int i);
    void *ctx;
    int i;
} Job;

static void *run_job(void *arg) {
    const Job *job = arg;
    job->part(job->ctx, job->i);
    return NULL;
}

void parallel(int parts, void (*part)(void *ctx, int i), void *ctx) {
    pthread_t thread[MAX_PARTS];
    Job job[MAX_PARTS];
    bool started[MAX_PARTS] = {false};
    if (parts > MAX_PARTS) die("parallel: %d parts", parts);
    for (int i = 1; i < parts; i++) {
        job[i] = (Job){part, ctx, i};
        started[i] = pthread_create(&thread[i], NULL, run_job, &job[i]) == 0;
    }
    part(ctx, 0);
    for (int i = 1; i < parts; i++) {
        if (started[i]) pthread_join(thread[i], NULL);
        else part(ctx, i); /* no thread to be had: slower, not wrong */
    }
}

/* ---- the other program ---- */

bool start_program(const char *name, const char *arg) {
    char path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n < 0) {
        warn("/proc/self/exe: %s", strerror(errno));
        return false;
    }
    path[n] = 0;
    /* Only the folder counts: once a new version is installed over a running one, the name ends in " (deleted)". */
    char *base = strrchr(path, '/') + 1;
    if ((size_t)snprintf(base, path + sizeof path - base, "%s", name) >= (size_t)(path + sizeof path - base)) return false;

    posix_spawnattr_t attr;
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGCHLD); /* ignored here, which a child would inherit */
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
    char *argv[] = {path, (char *)arg, NULL};
    pid_t pid;
    int e = posix_spawn(&pid, path, NULL, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    if (e) warn("%s: %s", path, strerror(e));
    return e == 0;
}
