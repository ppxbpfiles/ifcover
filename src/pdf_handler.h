#ifndef IFCOVER_PDF_HANDLER_H
#define IFCOVER_PDF_HANDLER_H

#include "susie.h"

void ifcover_pdf_init(void);
void ifcover_pdf_shutdown(void);

int ifcover_pdf_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_pdf_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm);

#endif /* IFCOVER_PDF_HANDLER_H */
