#ifndef IFCOVER_ZIP_READER_H
#define IFCOVER_ZIP_READER_H

#include "susie.h"
#include <stddef.h>
#include <stdint.h>

typedef struct ZipEntry {
    wchar_t  *path;
    uint64_t  local_hdr_offset;
    uint64_t  comp_size;
    uint64_t  uncomp_size;
    uint16_t  method;
    uint16_t  flags;
    int       is_dir;
    int       is_encrypted;
} ZipEntry;

typedef struct ZipArchive ZipArchive;

/* Returns 1 if the input starts with a ZIP local header or EOCD signature. */
int ifcover_zip_is_input(const IfCoverInput *in);

/* Opens a ZIP/CBZ/EPUB/Office archive and parses its Central Directory.
 * Returns NULL if the file is not a valid ZIP or cannot be parsed. */
ZipArchive *ifcover_zip_open(const IfCoverInput *in);

void ifcover_zip_close(ZipArchive *z);

size_t ifcover_zip_num_entries(const ZipArchive *z);

const ZipEntry *ifcover_zip_get_entry(const ZipArchive *z, size_t index);

/* Extracts entry at index into a newly malloc'd buffer.
 * Supports Store (0) and Deflate (8). Returns 1 on success, 0 on failure
 * (caller may fall back to 7z.dll when returning 0 for unsupported methods). */
int ifcover_zip_extract(
    ZipArchive *z,
    size_t index,
    size_t max_bytes,
    uint8_t **out_buf,
    size_t *out_size);

#endif /* IFCOVER_ZIP_READER_H */
