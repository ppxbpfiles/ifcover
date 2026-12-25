#ifndef IFCOVER_DIB_H
#define IFCOVER_DIB_H

#include "susie.h"
#include "config.h"

typedef struct IfCoverSusieDesc {
    wchar_t name[MAX_PATH];
    wchar_t default_exts[160];
    wchar_t custom_exts[160];
    int     enabled;
} IfCoverSusieDesc;

/* Enumerates detected sibling Susie 00IN plugins ordered by cfg->susie_priority. */
int ifcover_list_sibling_plugins(const IfCoverConfig *cfg, IfCoverSusieDesc *out, int max_out);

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

/* Applies EXIF Orientation (2..8) in-place to a 24bpp/32bpp Susie DIB */
int ifcover_dib_apply_orientation(HLOCAL *pHBInfo, HLOCAL *pHBm, int orientation);

/* Fallback decoder for RAW files when no embedded preview is usable:
   tries WIC, then configured sibling Susie 00IN plugins and/or ImageMagick. */
int ifcover_decode_raw_fallback(
    const IfCoverInput *in,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

#endif /* IFCOVER_DIB_H */
