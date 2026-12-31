#include "dpi.h"

#include <X11/Xatom.h>
#include <stdlib.h>
#include <string.h>

/* From the root window, as XGetDefault() goes on answering what was set when the display was opened. */
int screen_dpi(Display *d) {
    static const char KEY[] = "Xft.dpi:";
    Atom type;
    int format, dpi = 0;
    unsigned long n, left;
    unsigned char *all = NULL;
    XGetWindowProperty(d, DefaultRootWindow(d), XA_RESOURCE_MANAGER, 0, 1 << 20, False, XA_STRING, &type, &format, &n, &left,
                       &all);
    if (!all) return 96;
    for (const char *line = (const char *)all; line && !dpi; line = strchr(line, '\n')) {
        line += *line == '\n';
        if (!strncmp(line, KEY, sizeof KEY - 1)) dpi = atoi(line + sizeof KEY - 1);
    }
    XFree(all);
    return dpi > 0 ? dpi : 96;
}
