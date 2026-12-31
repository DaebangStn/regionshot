/* The two programs talk over abstract Unix sockets: nothing on disk, gone with the process, one per user and display.
 * Pixels and files travel as shared memory, so their size costs nothing. */
#pragma once
#include "base.h"

#define CAPTURE_SOCKET APP_NAME        /* the resident capture process */
#define EDITOR_SOCKET APP_NAME "-edit" /* the editor */

enum {
    MSG_AREA = 'c', MSG_WINDOW = 'w', MSG_SCREEN = 's', MSG_ALL = 'f', /* capture this */
    MSG_CLIPBOARD = 'p', /* put the PNG in the shared memory on the clipboard; answered by MSG_DONE */
    MSG_DONE = 'k',
    MSG_QUIT = 'q',
    MSG_PICTURE = 'o', /* to the editor: open these pixels, text is the file they are being written to */
    MSG_PROBLEM = 'e', /* to the editor: text, the file, could not be written; error says why */
};

typedef struct {
    int32_t what;
    int32_t w, h; /* MSG_PICTURE: the size of the picture in the shared memory */
    int32_t error; /* MSG_PROBLEM: an errno */
    uint32_t time; /* MSG_PICTURE: the X server's, of the event that asked for it; 0: not known */
    char text[4096 + 256]; /* a path, with a few words around it */
} Message;

/* Memory another process can be given. fd < 0: none. */
typedef struct {
    int fd;
    size_t n;
    void *p;
} Shared;
Shared shared_new(size_t n);                    /* with every page in place, so that writing to it is fast */
bool shared_map(int fd, size_t least, Shared *s); /* takes the descriptor over; false if it holds less than that */
void shared_free(Shared *s);

int ipc_listen(const char *name);  /* -1: someone else listens there */
int ipc_accept(int listener);      /* -1: nobody, or another user */
int ipc_connect(const char *name); /* -1: nobody listens */
bool ipc_send(int s, const Message *m, int fd); /* fd: shared memory to go with it, or -1 */
bool ipc_receive(int s, Message *m, int *fd);   /* the caller closes *fd unless it is -1 */
bool ipc_tell(const char *name, const Message *m, int fd); /* connect, send, close */
