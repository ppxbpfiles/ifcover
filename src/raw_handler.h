#ifndef IFCOVER_RAW_HANDLER_H
#define IFCOVER_RAW_HANDLER_H

#include "susie.h"

/* Returns non-zero if extension (without dot) is a supported camera RAW format */
int ifcover_is_supported_raw_ext(const wchar_t *ext);

/* Returns non-zero if header matches a camera RAW container.
   If has_raw_ext is non-zero, standard TIFF headers (II* / MM*) are also accepted.
   If has_raw_ext is zero, only unambiguous RAW signatures (CR3/RAF/CRW/MRW/X3F/ORF/RW2/CR2/DNG) match. */
int ifcover_is_raw_magic(const uint8_t *buf, size_t len, int has_raw_ext);

int ifcover_raw_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_raw_render(const IfCoverInput *in, int is_preview, HLOCAL *pHBInfo, HLOCAL *pHBm);

#endif /* IFCOVER_RAW_HANDLER_H */
