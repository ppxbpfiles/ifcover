#ifndef IFCOVER_AUDIO_HANDLER_H
#define IFCOVER_AUDIO_HANDLER_H

#include "susie.h"

/* Returns non-zero if extension (without dot) is a supported audio format */
int ifcover_is_supported_audio_ext(const wchar_t *ext);

/* Returns non-zero if header matches a supported audio container with potential cover art */
int ifcover_is_audio_magic(const uint8_t *buf, size_t len, int has_audio_ext);

int ifcover_audio_get_info(const IfCoverInput *in, PictureInfo *lpInfo);
int ifcover_audio_render(const IfCoverInput *in, int is_preview, HLOCAL *pHBInfo, HLOCAL *pHBm);

#endif /* IFCOVER_AUDIO_HANDLER_H */
