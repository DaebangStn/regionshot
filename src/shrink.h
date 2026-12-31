/* Makes images smaller, each pixel the exact mean of the area it covers, on several threads. */
#pragma once
#include "base.h"

/* The result is w x h with its rows out_stride apart; one of its pixels covers `scale` (>= 1) pixels of the source each
 * way. All strides are in pixels. The fourth byte of a pixel comes out as 255. */
void image_shrink(const uint32_t *px, int stride, int pw, int ph, double scale, uint32_t *out, int out_stride, int w, int h);
