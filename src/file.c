#define _GNU_SOURCE
#include "file.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static bool too_long(void) {
    errno = ENAMETOOLONG;
    return false;
}

bool file_name(char *path, size_t room) {
    const char *dir = getenv("REGIONSHOT_DIR"), *home = getenv("HOME");
    char folder[PATH_MAX - 64], stamp[32], again[16] = "";
    int n = dir ? snprintf(folder, sizeof folder, "%s", dir) : snprintf(folder, sizeof folder, "%s/Pictures", home ? home : "");
    if (n >= (int)sizeof folder) return too_long();
    mkdir(folder, 0755); /* usually there already */
    time_t now = time(NULL);
    struct tm t;
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime_r(&now, &t));
    for (int i = 2;; i++) { /* several within one second get -2, -3, ... */
        if ((size_t)snprintf(path, room, "%s/%s%s.png", folder, stamp, again) >= room) return too_long();
        if (access(path, F_OK)) return errno == ENOENT;
        snprintf(again, sizeof again, "-%d", i);
    }
}

bool file_save(const char *path, Buf data) {
    char part[PATH_MAX];
    int base = strrchr(path, '/') + 1 - path, e = 0;
    if (snprintf(part, sizeof part, "%.*s.%s.part", base, path, path + base) >= (int)sizeof part) return too_long();
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    for (size_t at = 0; at < data.n && !e;) {
        ssize_t n = write(fd, data.p + at, data.n - at);
        if (n > 0) at += n;
        else if (n < 0 && errno != EINTR) e = errno;
    }
    if (close(fd) && !e) e = errno;
    if (!e && rename(part, path)) e = errno;
    if (e) unlink(part);
    errno = e;
    return !e;
}
