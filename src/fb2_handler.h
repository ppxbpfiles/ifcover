#ifndef IFCOVER_FB2_HANDLER_H
#define IFCOVER_FB2_HANDLER_H

#include "susie.h"

int ifcover_is_fb2_magic(const uint8_t *buf, size_t len);
int ifcover_fb2_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_fb2_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

#endif /* IFCOVER_FB2_HANDLER_H */
