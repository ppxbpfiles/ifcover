#ifndef IFCOVER_DIB_H
#define IFCOVER_DIB_H

#include "susie.h"

void ifcover_dib_init(void);
void ifcover_dib_shutdown(void);

/* Allocates bottom-up 24bpp BI_RGB Susie DIB from a top-down 24bpp BGR buffer */
int ifcover_dib_from_bgr24_topdown(
    const uint8_t *src_bgr,
    int width,
    int height,
    int src_stride,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

/* Decodes an encoded image from memory into Susie DIB.
   Tries built-in libjpeg-turbo (for JPEG), then WIC, then sibling Susie 00IN plugins.
   If max_size > 0, downscales preserving aspect ratio where supported. */
int ifcover_decode_image_dib(
    const uint8_t *data,
    size_t size,
    int max_size,
    const wchar_t *hint_name,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

/* Reads image dimensions without full decode (for GetPictureInfo) */
int ifcover_decode_image_info(
    const uint8_t *data,
    size_t size,
    const wchar_t *hint_name,
    PictureInfo *lpInfo);

#endif /* IFCOVER_DIB_H */
