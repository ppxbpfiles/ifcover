#ifndef IFCOVER_BADGE_H
#define IFCOVER_BADGE_H

#include "susie.h"

/* Draws a compact format badge (no outer border) at bottom-right of a 24/32bpp Susie DIB */
void ifcover_draw_format_badge(HLOCAL hInfo, HLOCAL hBm, const char *label);

#endif /* IFCOVER_BADGE_H */
