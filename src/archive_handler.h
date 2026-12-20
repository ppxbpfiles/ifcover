#ifndef IFCOVER_ARCHIVE_HANDLER_H
#define IFCOVER_ARCHIVE_HANDLER_H

#include "susie.h"

void ifcover_archive_init(void);
void ifcover_archive_shutdown(void);

int ifcover_archive_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_archive_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

#endif /* IFCOVER_ARCHIVE_HANDLER_H */
