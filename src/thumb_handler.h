#ifndef IFCOVER_THUMB_HANDLER_H
#define IFCOVER_THUMB_HANDLER_H

#include "susie.h"

/* Returns non-zero if extension (without dot) is a supported PSD/PSB or Blender file */
int ifcover_is_supported_thumb_ext(const wchar_t *ext);

/* Returns non-zero if header matches PSD/PSB or Blender (.blend) */
int ifcover_is_thumb_magic(const uint8_t *buf, size_t len, int has_thumb_ext);

int ifcover_thumb_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_thumb_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

#endif /* IFCOVER_THUMB_HANDLER_H */
