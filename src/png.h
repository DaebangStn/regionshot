/* A PNG writer for screens: 8-bit RGB, rows Up-filtered, strips deflated in parallel and joined into one stream. */
#pragma once
#include "base.h"

/* px: 0x??RRGGBB, `stride` pixels from one row to the next. dpi goes into the file, so that a capture from a 200 %
 * screen pastes at the size it was seen. The caller frees the result. */
Buf png_encode(const uint32_t *px, int stride, int w, int h, int dpi);
