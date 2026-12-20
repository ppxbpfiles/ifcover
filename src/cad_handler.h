#ifndef IFCOVER_CAD_HANDLER_H
#define IFCOVER_CAD_HANDLER_H

#include "susie.h"

int ifcover_is_dwg_magic(const uint8_t *buf, size_t len);
int ifcover_is_dxf_magic(const uint8_t *buf, size_t len);

int ifcover_dwg_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_dwg_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

int ifcover_dxf_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_dxf_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

#endif /* IFCOVER_CAD_HANDLER_H */
