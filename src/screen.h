/* The frozen screen, and reading pixels back from the graphics card.
 *
 * XGetImage and XShmGetImage read at ~55 MB/s on the NVIDIA X driver, 1.2 s for two 4K monitors. So the screen is
 * copied into a pixmap on the card, which takes no time, and the wanted part is read back through GL
 * (GLX_EXT_texture_from_pixmap), which takes 10-20 ms. Between captures only the GL context is kept. Where the X server
 * has no such GL (some virtual machines), it is XGetImage after all, which is fast enough there. */
#pragma once
#include "x11.h"

extern Layer screen; /* every monitor, between screen_freeze() and screen_release() */

void screen_open(void);
void screen_freeze(void);
void screen_release(void);
void layer_read(const Layer *l, Rect part, uint32_t *out); /* of a layer of the screen's depth; part.w pixels a row */
