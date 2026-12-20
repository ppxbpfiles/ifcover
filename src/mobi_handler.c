#include "mobi_handler.h"
#include "config.h"
#include "dib.h"
#include <stdlib.h>
#include <string.h>

#define MOBI_MAX_HEADER_REC (4ULL * 1024ULL * 1024ULL)
#define MOBI_MAX_IMAGE_REC  (64ULL * 1024ULL * 1024ULL)
#define MOBI_UNSET_U32      0xFFFFFFFFu

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

int ifcover_is_mobi_magic(const uint8_t *buf, size_t len)
{
    return (buf && len >= 68 && memcmp(buf + 60, "BOOKMOBI", 8) == 0);
}

static int has_valid_image_magic(const uint8_t *buf, size_t len)
{
    if (!buf || len < 12) return 0;
    /* JPEG */
    if (buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF)
        return 1;
    /* PNG */
    if (memcmp(buf, "\x89PNG\r\n\x1a\n", 8) == 0)
        return 1;
    /* GIF */
    if (memcmp(buf, "GIF87a", 6) == 0 || memcmp(buf, "GIF89a", 6) == 0)
        return 1;
    /* BMP */
    if (buf[0] == 'B' && buf[1] == 'M')
        return 1;
    /* WebP */
    if (memcmp(buf, "RIFF", 4) == 0 && memcmp(buf + 8, "WEBP", 4) == 0)
        return 1;
    /* TIFF */
    if ((buf[0] == 'I' && buf[1] == 'I' && buf[2] == 42 && buf[3] == 0) ||
        (buf[0] == 'M' && buf[1] == 'M' && buf[2] == 0  && buf[3] == 42))
        return 1;
    return 0;
}

typedef struct MobiReader {
    int            is_memory;
    HANDLE         hFile;
    uint64_t       base_offset;
    uint64_t       length;
    const uint8_t *mem;
} MobiReader;

static int mobi_reader_open(const IfCoverInput *in, MobiReader *r)
{
    memset(r, 0, sizeof(*r));
    r->hFile = INVALID_HANDLE_VALUE;

    if (!in) return 0;
    if (in->is_memory) {
        if (!in->mem || in->mem_size < 78) return 0;
        r->is_memory = 1;
        r->mem = in->mem;
        r->length = in->mem_size;
        return 1;
    } else {
        LARGE_INTEGER fsize;
        uint64_t off;
        if (!in->path || !in->path[0]) return 0;
        r->hFile = CreateFileW(
            in->path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (r->hFile == INVALID_HANDLE_VALUE)
            return 0;
        if (!GetFileSizeEx(r->hFile, &fsize) || fsize.QuadPart < 78) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        off = (in->offset > 0) ? (uint64_t)in->offset : 0ULL;
        if (off + 78 > (uint64_t)fsize.QuadPart) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        r->base_offset = off;
        r->length = (uint64_t)fsize.QuadPart - off;
        return 1;
    }
}

static void mobi_reader_close(MobiReader *r)
{
    if (!r->is_memory && r->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(r->hFile);
        r->hFile = INVALID_HANDLE_VALUE;
    }
}

static int mobi_read_at(MobiReader *r, uint64_t offset, uint8_t *dst, size_t size)
{
    if (size == 0) return 1;
    if (offset > r->length || size > r->length - offset)
        return 0;

    if (r->is_memory) {
        memcpy(dst, r->mem + offset, size);
        return 1;
    } else {
        LARGE_INTEGER li;
        size_t total = 0;
        li.QuadPart = (LONGLONG)(r->base_offset + offset);
        if (!SetFilePointerEx(r->hFile, li, NULL, FILE_BEGIN))
            return 0;
        while (total < size) {
            DWORD chunk = ((size - total) > 0x10000000ULL) ? 0x10000000UL : (DWORD)(size - total);
            DWORD got = 0;
            if (!ReadFile(r->hFile, dst + total, chunk, &got, NULL) || got == 0)
                return 0;
            total += got;
        }
        return 1;
    }
}

static int mobi_record_bounds(
    const uint32_t *offsets,
    uint32_t num_records,
    uint64_t total_len,
    uint32_t idx,
    uint64_t *out_off,
    uint64_t *out_len)
{
    uint64_t start, end;
    if (idx >= num_records) return 0;
    start = offsets[idx];
    end = (idx + 1 < num_records) ? (uint64_t)offsets[idx + 1] : total_len;
    if (start > total_len || end > total_len || end < start)
        return 0;
    *out_off = start;
    *out_len = end - start;
    return 1;
}

typedef struct MobiMeta {
    uint32_t first_image_index;
    uint32_t cover_offset;
    uint32_t thumb_offset;
    uint32_t kf8_boundary;
} MobiMeta;

static int parse_mobi_header_record(
    MobiReader *r,
    const uint32_t *offsets,
    uint32_t num_records,
    uint32_t rec_idx,
    MobiMeta *meta)
{
    uint64_t off = 0, len = 0;
    uint8_t *buf = NULL;
    uint32_t mobi_hdr_len, exth_flags;

    meta->first_image_index = MOBI_UNSET_U32;
    meta->cover_offset      = MOBI_UNSET_U32;
    meta->thumb_offset      = MOBI_UNSET_U32;
    meta->kf8_boundary      = MOBI_UNSET_U32;

    if (!mobi_record_bounds(offsets, num_records, r->length, rec_idx, &off, &len))
        return 0;
    if (len < 132 || len > MOBI_MAX_HEADER_REC)
        return 0;

    buf = (uint8_t *)malloc((size_t)len);
    if (!buf) return 0;
    if (!mobi_read_at(r, off, buf, (size_t)len)) {
        free(buf);
        return 0;
    }

    if (memcmp(buf + 16, "MOBI", 4) != 0) {
        free(buf);
        return 0;
    }

    mobi_hdr_len = read_be32(buf + 20);
    meta->first_image_index = read_be32(buf + 108);
    exth_flags = read_be32(buf + 128);

    if ((exth_flags & 0x40u) != 0 && mobi_hdr_len >= 116) {
        uint64_t exth_off = 16ULL + (uint64_t)mobi_hdr_len;
        if (exth_off + 12ULL <= len && memcmp(buf + exth_off, "EXTH", 4) == 0) {
            uint32_t exth_len = read_be32(buf + exth_off + 4);
            uint32_t exth_cnt = read_be32(buf + exth_off + 8);
            uint64_t exth_end = exth_off + (uint64_t)exth_len;
            uint64_t pos = exth_off + 12ULL;
            uint32_t i;

            if (exth_end > len)
                exth_end = len;
            if (exth_cnt > 4096)
                exth_cnt = 4096;

            for (i = 0; i < exth_cnt && pos + 8ULL <= exth_end; i++) {
                uint32_t etype = read_be32(buf + pos);
                uint32_t elen  = read_be32(buf + pos + 4);
                if (elen < 8 || pos + (uint64_t)elen > exth_end)
                    break;
                if (elen >= 12) {
                    uint32_t val = read_be32(buf + pos + 8);
                    if (etype == 201 && meta->cover_offset == MOBI_UNSET_U32)
                        meta->cover_offset = val;
                    else if (etype == 202 && meta->thumb_offset == MOBI_UNSET_U32)
                        meta->thumb_offset = val;
                    else if (etype == 121 && meta->kf8_boundary == MOBI_UNSET_U32)
                        meta->kf8_boundary = val;
                }
                pos += (uint64_t)elen;
            }
        }
    }

    free(buf);
    return 1;
}

static void add_candidate(uint32_t *cands, int *ncands, int max_cands, uint32_t rec_idx, uint32_t num_records)
{
    int i;
    if (rec_idx == 0 || rec_idx >= num_records || *ncands >= max_cands)
        return;
    for (i = 0; i < *ncands; i++) {
        if (cands[i] == rec_idx)
            return;
    }
    cands[(*ncands)++] = rec_idx;
}

static int try_decode_mobi_record(
    MobiReader *r,
    const uint32_t *offsets,
    uint32_t num_records,
    uint32_t rec_idx,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    uint64_t off = 0, len = 0;
    uint8_t magic[16];
    uint8_t *buf;
    int ret;

    if (!mobi_record_bounds(offsets, num_records, r->length, rec_idx, &off, &len))
        return SPI_NOT_SUPPORT;
    if (len < 16 || len > MOBI_MAX_IMAGE_REC)
        return SPI_NOT_SUPPORT;

    if (!mobi_read_at(r, off, magic, sizeof(magic)))
        return SPI_FILE_READ_ERROR;
    if (!has_valid_image_magic(magic, sizeof(magic)))
        return SPI_NOT_SUPPORT;

    buf = (uint8_t *)malloc((size_t)len);
    if (!buf)
        return SPI_NO_MEMORY;
    if (!mobi_read_at(r, off, buf, (size_t)len)) {
        free(buf);
        return SPI_FILE_READ_ERROR;
    }

    if (want_info_only)
        ret = ifcover_decode_image_info(buf, (size_t)len, L"cover.bin", lpInfo);
    else
        ret = ifcover_decode_image_dib(buf, (size_t)len, max_size, L"cover.bin", pHBInfo, pHBm);

    free(buf);
    return ret;
}

static int process_mobi(
    const IfCoverInput *in,
    int want_info_only,
    int is_preview,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    MobiReader r;
    uint8_t pdb_hdr[78];
    uint32_t num_records;
    uint8_t *raw_tbl = NULL;
    uint32_t *offsets = NULL;
    MobiMeta m0, mkf8;
    int has_kf8 = 0;
    uint32_t cands[16];
    int ncands = 0;
    int max_size = 0;
    int ret = SPI_NOT_SUPPORT;
    uint32_t i;

    ifcover_get_config(&cfg);
    if (!want_info_only && is_preview)
        max_size = cfg.max_preview_size;

    if (!mobi_reader_open(in, &r))
        return SPI_FILE_READ_ERROR;

    if (!mobi_read_at(&r, 0, pdb_hdr, sizeof(pdb_hdr)) ||
        !ifcover_is_mobi_magic(pdb_hdr, sizeof(pdb_hdr))) {
        mobi_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    num_records = read_be16(pdb_hdr + 76);
    if (num_records < 2) {
        mobi_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    raw_tbl = (uint8_t *)malloc((size_t)num_records * 8);
    offsets = (uint32_t *)malloc((size_t)num_records * sizeof(uint32_t));
    if (!raw_tbl || !offsets) {
        free(raw_tbl);
        free(offsets);
        mobi_reader_close(&r);
        return SPI_NO_MEMORY;
    }

    if (!mobi_read_at(&r, 78, raw_tbl, (size_t)num_records * 8)) {
        free(raw_tbl);
        free(offsets);
        mobi_reader_close(&r);
        return SPI_FILE_READ_ERROR;
    }

    for (i = 0; i < num_records; i++)
        offsets[i] = read_be32(raw_tbl + (size_t)i * 8);
    free(raw_tbl);
    raw_tbl = NULL;

    if (!parse_mobi_header_record(&r, offsets, num_records, 0, &m0)) {
        free(offsets);
        mobi_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    /* Check KF8 secondary header in combo MOBI6+KF8 files (EXTH 121 -> BOUNDARY) */
    if (m0.kf8_boundary != MOBI_UNSET_U32 && m0.kf8_boundary + 1 < num_records) {
        uint64_t boff = 0, blen = 0;
        uint8_t bsig[8];
        if (mobi_record_bounds(offsets, num_records, r.length, m0.kf8_boundary, &boff, &blen) &&
            blen >= 8 && mobi_read_at(&r, boff, bsig, 8) &&
            memcmp(bsig, "BOUNDARY", 8) == 0) {
            has_kf8 = parse_mobi_header_record(&r, offsets, num_records, m0.kf8_boundary + 1, &mkf8);
        }
    }

    /* Priority 1: Record 0 CoverOffset (EXTH 201) */
    if (m0.first_image_index != MOBI_UNSET_U32 && m0.cover_offset != MOBI_UNSET_U32) {
        uint64_t idx = (uint64_t)m0.first_image_index + (uint64_t)m0.cover_offset;
        if (idx < num_records)
            add_candidate(cands, &ncands, 16, (uint32_t)idx, num_records);
    }

    /* Priority 2: KF8 CoverOffset (EXTH 201) */
    if (has_kf8 && mkf8.first_image_index != MOBI_UNSET_U32 && mkf8.cover_offset != MOBI_UNSET_U32) {
        uint64_t idx = (uint64_t)mkf8.first_image_index + (uint64_t)mkf8.cover_offset;
        if (idx < num_records)
            add_candidate(cands, &ncands, 16, (uint32_t)idx, num_records);
    }

    /* Priority 3: ThumbOffset (EXTH 202) */
    if (m0.first_image_index != MOBI_UNSET_U32 && m0.thumb_offset != MOBI_UNSET_U32) {
        uint64_t idx = (uint64_t)m0.first_image_index + (uint64_t)m0.thumb_offset;
        if (idx < num_records)
            add_candidate(cands, &ncands, 16, (uint32_t)idx, num_records);
    }
    if (has_kf8 && mkf8.first_image_index != MOBI_UNSET_U32 && mkf8.thumb_offset != MOBI_UNSET_U32) {
        uint64_t idx = (uint64_t)mkf8.first_image_index + (uint64_t)mkf8.thumb_offset;
        if (idx < num_records)
            add_candidate(cands, &ncands, 16, (uint32_t)idx, num_records);
    }

    /* Try metadata-pointed candidates first */
    {
        int c;
        for (c = 0; c < ncands; c++) {
            ret = try_decode_mobi_record(
                &r, offsets, num_records, cands[c],
                want_info_only, max_size, lpInfo, pHBInfo, pHBm);
            if (ret == SPI_ALL_RIGHT)
                goto done;
        }
    }

    /* Fallback: scan up to 64 records from first_image_index for first valid image */
    {
        uint32_t start = (m0.first_image_index != MOBI_UNSET_U32)
                             ? m0.first_image_index
                             : (has_kf8 ? mkf8.first_image_index : MOBI_UNSET_U32);
        if (start != MOBI_UNSET_U32 && start < num_records) {
            uint32_t end = start + 64;
            if (end > num_records) end = num_records;
            for (i = start; i < end; i++) {
                ret = try_decode_mobi_record(
                    &r, offsets, num_records, i,
                    want_info_only, max_size, lpInfo, pHBInfo, pHBm);
                if (ret == SPI_ALL_RIGHT)
                    goto done;
            }
        }
    }

done:
    free(offsets);
    mobi_reader_close(&r);
    return ret;
}

int ifcover_mobi_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    return process_mobi(in, 1, 0, lpInfo, NULL, NULL);
}

int ifcover_mobi_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    return process_mobi(in, 0, is_preview, NULL, pHBInfo, pHBm);
}
