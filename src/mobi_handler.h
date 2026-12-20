#ifndef IFCOVER_MOBI_HANDLER_H
#define IFCOVER_MOBI_HANDLER_H

#include "susie.h"

int ifcover_is_mobi_magic(const uint8_t *buf, size_t len);
int ifcover_mobi_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_mobi_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

#endif /* IFCOVER_MOBI_HANDLER_H */
