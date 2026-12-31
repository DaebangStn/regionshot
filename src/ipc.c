#define _GNU_SOURCE
#include "ipc.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif

Shared shared_new(size_t n) {
    Shared s = {.fd = memfd_create(APP_NAME, MFD_CLOEXEC), .n = n};
    if (s.fd < 0 || ftruncate(s.fd, n)) die("shared memory: %s", strerror(errno));
    s.p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, s.fd, 0);
    if (s.p == MAP_FAILED) die("shared memory: %s", strerror(errno));
    madvise(s.p, n, MADV_POPULATE_WRITE); /* before Linux 5.14: the first use is slower */
    return s;
}

bool shared_map(int fd, size_t least, Shared *s) {
    struct stat st;
    *s = (Shared){.fd = -1};
    if (fd < 0) return false;
    if (!least || fstat(fd, &st) || st.st_size < 0 || (size_t)st.st_size < least) {
        close(fd);
        return false;
    }
    void *p = mmap(NULL, st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        close(fd);
        return false;
    }
    *s = (Shared){fd, st.st_size, p};
    return true;
}

void shared_free(Shared *s) {
    if (s->fd < 0) return;
    munmap(s->p, s->n);
    close(s->fd);
    *s = (Shared){.fd = -1};
}

static socklen_t address(struct sockaddr_un *a, const char *name) {
    const char *display = getenv("DISPLAY");
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "%s-%d-%s", name, getuid(), display ? display : "");
    if (n >= (int)sizeof a->sun_path - 1) die("DISPLAY is too long");
    return offsetof(struct sockaddr_un, sun_path) + 1 + n;
}

static int open_socket(void) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0); /* one message arrives as one */
    if (s < 0) die("socket: %s", strerror(errno));
    return s;
}

int ipc_listen(const char *name) {
    struct sockaddr_un a;
    socklen_t n = address(&a, name);
    int s = open_socket();
    if (!bind(s, (struct sockaddr *)&a, n) && !listen(s, 8)) return s;
    close(s);
    return -1;
}

int ipc_accept(int listener) {
    int s = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
    struct ucred who;
    socklen_t n = sizeof who;
    if (s < 0) return -1;
    struct timeval patience = {.tv_sec = 1}; /* nobody who connects and then says nothing may hold this process up */
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    if (!getsockopt(s, SOL_SOCKET, SO_PEERCRED, &who, &n) && who.uid == getuid()) return s; /* names are open to all users */
    close(s);
    return -1;
}

int ipc_connect(const char *name) {
    struct sockaddr_un a;
    socklen_t n = address(&a, name);
    int s = open_socket();
    if (!connect(s, (struct sockaddr *)&a, n)) return s;
    close(s);
    return -1;
}

bool ipc_send(int s, const Message *m, int fd) {
    struct iovec body = {(void *)m, offsetof(Message, text) + strnlen(m->text, sizeof m->text - 1) + 1};
    struct msghdr h = {.msg_iov = &body, .msg_iovlen = 1};
    union {
        char room[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } control = {0};
    if (fd >= 0) {
        h.msg_control = control.room;
        h.msg_controllen = sizeof control.room;
        struct cmsghdr *c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t n;
    do n = sendmsg(s, &h, MSG_NOSIGNAL);
    while (n < 0 && errno == EINTR);
    return n == (ssize_t)body.iov_len;
}

bool ipc_receive(int s, Message *m, int *fd) {
    struct iovec body = {m, sizeof *m};
    union {
        char room[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } control;
    struct msghdr h = {.msg_iov = &body, .msg_iovlen = 1,
                       .msg_control = control.room, .msg_controllen = sizeof control.room};
    ssize_t n;
    *fd = -1;
    do n = recvmsg(s, &h, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    if (n < 0) return false;
    struct cmsghdr *c = CMSG_FIRSTHDR(&h);
    if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof(int)))
        memcpy(fd, CMSG_DATA(c), sizeof *fd);
    if (n > (ssize_t)offsetof(Message, text) && !((char *)m)[n - 1]) return true;
    if (*fd >= 0) close(*fd); /* not one of our messages */
    *fd = -1;
    return false;
}

bool ipc_tell(const char *name, const Message *m, int fd) {
    int s = ipc_connect(name);
    if (s < 0) return false;
    bool sent = ipc_send(s, m, fd);
    close(s);
    return sent;
}
