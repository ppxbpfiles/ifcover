#include "thumb_handler.h"
#include "config.h"
#include "dib.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* -------------------------------------------------------------------------
 * Extension & magic detection for PSD / PSB and Blender (.blend)
 * ------------------------------------------------------------------------- */

int ifcover_is_supported_thumb_ext(const wchar_t *ext)
{
    if (!ext || !ext[0])
        return 0;
    return (_wcsicmp(ext, L"psd") == 0 ||
            _wcsicmp(ext, L"psb") == 0 ||
            _wcsicmp(ext, L"blend") == 0);
}

static int is_psd_magic(const uint8_t *buf, size_t len)
{
    if (!buf || len < 6)
        return 0;
    return (memcmp(buf, "8BPS", 4) == 0 &&
            buf[4] == 0 && (buf[5] == 1 || buf[5] == 2));
}

static int is_blend_magic(const uint8_t *buf, size_t len)
{
    if (!buf || len < 12)
        return 0;
    if (memcmp(buf, "BLENDER", 7) != 0)
        return 0;
    if (buf[7] != '_' && buf[7] != '-')
        return 0;
    if (buf[8] != 'v' && buf[8] != 'V')
        return 0;
    return 1;
}

int ifcover_is_thumb_magic(const uint8_t *buf, size_t len, int has_thumb_ext)
{
    (void)has_thumb_ext;
    return is_psd_magic(buf, len) || is_blend_magic(buf, len);
}

/* -------------------------------------------------------------------------
 * Endianness & random-access reader
 * ------------------------------------------------------------------------- */

static uint16_t rd_u16_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint32_t rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct ThumbReader {
    int            is_memory;
    HANDLE         hFile;
    const uint8_t *mem;
    uint64_t       base_offset;
    uint64_t       size;
} ThumbReader;

static int tr_open(ThumbReader *r, const IfCoverInput *in)
{
    memset(r, 0, sizeof(*r));
    r->hFile = INVALID_HANDLE_VALUE;
    if (!in) return 0;

    if (in->is_memory) {
        if (!in->mem || in->mem_size < 12) return 0;
        r->is_memory = 1;
        r->mem = in->mem;
        r->size = (uint64_t)in->mem_size;
        return 1;
    } else {
        LARGE_INTEGER fsize;
        uint64_t off;
        if (!in->path || !in->path[0]) return 0;
        r->hFile = CreateFileW(
            in->path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (r->hFile == INVALID_HANDLE_VALUE) return 0;
        if (!GetFileSizeEx(r->hFile, &fsize) || fsize.QuadPart < 12) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        off = (in->offset > 0) ? (uint64_t)in->offset : 0ULL;
        if (off >= (uint64_t)fsize.QuadPart || (uint64_t)fsize.QuadPart - off < 12) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        r->base_offset = off;
        r->size = (uint64_t)fsize.QuadPart - off;
        return 1;
    }
}

static void tr_close(ThumbReader *r)
{
    if (!r->is_memory && r->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(r->hFile);
        r->hFile = INVALID_HANDLE_VALUE;
    }
}

static int tr_read_at(ThumbReader *r, uint64_t pos, void *dst, size_t len)
{
    if (len == 0) return 1;
    if (pos > r->size || len > r->size - pos) return 0;
    if (r->is_memory) {
        memcpy(dst, r->mem + pos, len);
        return 1;
    } else {
        LARGE_INTEGER li;
        size_t total = 0;
        uint8_t *p = (uint8_t *)dst;
        li.QuadPart = (LONGLONG)(r->base_offset + pos);
        if (!SetFilePointerEx(r->hFile, li, NULL, FILE_BEGIN))
            return 0;
        while (total < len) {
            DWORD chunk = (len - total > 0x1000000u) ? 0x1000000u : (DWORD)(len - total);
            DWORD got = 0;
            if (!ReadFile(r->hFile, p + total, chunk, &got, NULL) || got == 0)
                return 0;
            total += got;
        }
        return 1;
    }
}

/* -------------------------------------------------------------------------
 * PSD / PSB embedded JPEG thumbnail (Image Resource ID 1036 / 1033)
 * ------------------------------------------------------------------------- */

static int extract_psd_thumbnail(
    ThumbReader *r,
    uint8_t **out_jpeg,
    size_t *out_size)
{
    uint8_t hdr[26];
    uint8_t len4[4];
    uint64_t pos, res_end;
    uint32_t cm_len, res_len;

    *out_jpeg = NULL;
    *out_size = 0;

    if (!tr_read_at(r, 0, hdr, 26))
        return 0;
    if (!is_psd_magic(hdr, 26))
        return 0;

    pos = 26;
    /* Color Mode Data section */
    if (!tr_read_at(r, pos, len4, 4))
        return 0;
    cm_len = rd_u32_be(len4);
    pos += 4ULL + (uint64_t)cm_len;

    /* Image Resources section */
    if (!tr_read_at(r, pos, len4, 4))
        return 0;
    res_len = rd_u32_be(len4);
    pos += 4ULL;
    if (res_len == 0 || pos > r->size)
        return 0;
    res_end = pos + (uint64_t)res_len;
    if (res_end > r->size)
        res_end = r->size;

    while (pos + 12 <= res_end) {
        uint8_t blk[8];
        uint16_t res_id;
        uint8_t name_len;
        uint32_t data_size;
        uint64_t name_padded, data_pos, next_pos;

        if (!tr_read_at(r, pos, blk, 7))
            break;
        if (memcmp(blk, "8BIM", 4) != 0)
            break;
        res_id = rd_u16_be(blk + 4);
        name_len = blk[6];
        /* Pascal string (1 + name_len), padded to even length */
        name_padded = (uint64_t)(1u + name_len);
        if (name_padded & 1ULL)
            name_padded++;

        if (pos + 6ULL + name_padded + 4ULL > res_end)
            break;
        if (!tr_read_at(r, pos + 6ULL + name_padded, len4, 4))
            break;
        data_size = rd_u32_be(len4);
        data_pos = pos + 6ULL + name_padded + 4ULL;
        next_pos = data_pos + (uint64_t)data_size + (data_size & 1u);
        if (data_pos > res_end || data_size > res_end - data_pos)
            break;

        /* 1036 (0x040C): Photoshop 5.0+ JPEG RGB thumbnail
         * 1033 (0x0409): Photoshop 4.0 JPEG BGR thumbnail */
        if ((res_id == 1036u || res_id == 1033u) &&
            data_size > 28u && data_size <= 16u * 1024u * 1024u) {
            uint8_t thdr[28];
            if (tr_read_at(r, data_pos, thdr, 28)) {
                uint32_t fmt = rd_u32_be(thdr);
                size_t jsz = (size_t)(data_size - 28u);
                if (fmt == 1u && jsz >= 4) {
                    uint8_t *jbuf = (uint8_t *)malloc(jsz);
                    if (jbuf) {
                        if (tr_read_at(r, data_pos + 28ULL, jbuf, jsz) &&
                            jbuf[0] == 0xFF && jbuf[1] == 0xD8) {
                            *out_jpeg = jbuf;
                            *out_size = jsz;
                            return 1;
                        }
                        free(jbuf);
                    }
                }
            }
        }

        pos = next_pos;
    }

    return 0;
}

/* -------------------------------------------------------------------------
 * Blender (.blend) embedded TEST block RGBA thumbnail (bottom-up)
 * ------------------------------------------------------------------------- */

static int extract_blend_thumbnail(
    ThumbReader *r,
    int *out_w,
    int *out_h,
    uint8_t **out_bgr_topdown,
    int *out_stride)
{
    uint8_t hdr[12];
    int ptr_size, big_endian;
    size_t bhdr_size;
    uint64_t pos;
    int blocks_scanned = 0;

    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (out_bgr_topdown) *out_bgr_topdown = NULL;
    if (out_stride) *out_stride = 0;

    if (!tr_read_at(r, 0, hdr, 12))
        return 0;
    if (!is_blend_magic(hdr, 12))
        return 0;

    ptr_size = (hdr[7] == '-') ? 8 : 4;
    big_endian = (hdr[8] == 'V') ? 1 : 0;
    bhdr_size = (size_t)(4 + 4 + ptr_size + 4 + 4);
    pos = 12;

    /* TEST block is placed right after the header (usually block 0 or 1) */
    while (pos + bhdr_size <= r->size && blocks_scanned < 16) {
        uint8_t bhdr[24];
        uint32_t bsize;
        blocks_scanned++;

        if (!tr_read_at(r, pos, bhdr, bhdr_size))
            break;
        bsize = big_endian ? rd_u32_be(bhdr + 4) : rd_u32_le(bhdr + 4);
        pos += (uint64_t)bhdr_size;
        if (bsize > r->size - pos)
            break;

        if (memcmp(bhdr, "TEST", 4) == 0 && bsize >= 8) {
            uint8_t dims[8];
            uint32_t w, h;
            uint64_t expected;
            if (!tr_read_at(r, pos, dims, 8))
                return 0;
            w = big_endian ? rd_u32_be(dims)     : rd_u32_le(dims);
            h = big_endian ? rd_u32_be(dims + 4) : rd_u32_le(dims + 4);
            if (w == 0 || h == 0 || w > 4096 || h > 4096)
                return 0;
            expected = 8ULL + (uint64_t)w * (uint64_t)h * 4ULL;
            if ((uint64_t)bsize < expected)
                return 0;

            if (out_w) *out_w = (int)w;
            if (out_h) *out_h = (int)h;

            if (out_bgr_topdown && out_stride) {
                size_t rgba_bytes = (size_t)w * (size_t)h * 4u;
                int stride = ((int)w * 3 + 3) & ~3;
                uint8_t *rgba = (uint8_t *)malloc(rgba_bytes);
                uint8_t *bgr = (uint8_t *)malloc((size_t)stride * (size_t)h);
                uint32_t y, x;
                if (!rgba || !bgr) {
                    free(rgba);
                    free(bgr);
                    return 0;
                }
                if (!tr_read_at(r, pos + 8ULL, rgba, rgba_bytes)) {
                    free(rgba);
                    free(bgr);
                    return 0;
                }
                /* Blender TEST thumbnail is stored bottom-up RGBA; convert to
                 * top-down BGR24 composited over white background. */
                for (y = 0; y < h; y++) {
                    const uint8_t *src_row = rgba + (size_t)(h - 1 - y) * (size_t)w * 4u;
                    uint8_t *dst_row = bgr + (size_t)y * (size_t)stride;
                    for (x = 0; x < w; x++) {
                        uint32_t rr = src_row[x * 4 + 0];
                        uint32_t gg = src_row[x * 4 + 1];
                        uint32_t bb = src_row[x * 4 + 2];
                        uint32_t aa = src_row[x * 4 + 3];
                        uint32_t inv = 255u - aa;
                        dst_row[x * 3 + 0] = (uint8_t)((bb * aa + 255u * inv + 127u) / 255u);
                        dst_row[x * 3 + 1] = (uint8_t)((gg * aa + 255u * inv + 127u) / 255u);
                        dst_row[x * 3 + 2] = (uint8_t)((rr * aa + 255u * inv + 127u) / 255u);
                    }
                    if ((int)(w * 3) < stride)
                        memset(dst_row + w * 3, 0, (size_t)(stride - (int)(w * 3)));
                }
                free(rgba);
                *out_bgr_topdown = bgr;
                *out_stride = stride;
            }
            return 1;
        }

        if (memcmp(bhdr, "ENDB", 4) == 0)
            break;
        pos += (uint64_t)bsize;
    }

    return 0;
}

/* -------------------------------------------------------------------------
 * Public entry points
 * ------------------------------------------------------------------------- */

int ifcover_thumb_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    ThumbReader r;
    uint8_t hdr[12];
    int ret = SPI_NOT_SUPPORT;

    if (!in || !lpInfo)
        return SPI_OTHER_ERROR;
    if (!tr_open(&r, in))
        return SPI_FILE_READ_ERROR;

    if (tr_read_at(&r, 0, hdr, 12)) {
        if (is_psd_magic(hdr, 12)) {
            uint8_t *jbuf = NULL;
            size_t jsz = 0;
            if (extract_psd_thumbnail(&r, &jbuf, &jsz)) {
                ret = ifcover_decode_image_info(jbuf, jsz, L"thumb.jpg", lpInfo);
                free(jbuf);
            }
        } else if (is_blend_magic(hdr, 12)) {
            int w = 0, h = 0;
            if (extract_blend_thumbnail(&r, &w, &h, NULL, NULL)) {
                memset(lpInfo, 0, sizeof(*lpInfo));
                lpInfo->width = w;
                lpInfo->height = h;
                lpInfo->colorDepth = 24;
                ret = SPI_ALL_RIGHT;
            }
        }
    }

    tr_close(&r);
    return ret;
}

int ifcover_thumb_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    ThumbReader r;
    uint8_t hdr[12];
    int max_size = 0;
    int ret = SPI_NOT_SUPPORT;

    if (!in || !pHBInfo || !pHBm)
        return SPI_OTHER_ERROR;
    ifcover_get_config(&cfg);
    if (is_preview)
        max_size = cfg.max_preview_size;

    if (!tr_open(&r, in))
        return SPI_FILE_READ_ERROR;

    if (tr_read_at(&r, 0, hdr, 12)) {
        if (is_psd_magic(hdr, 12)) {
            uint8_t *jbuf = NULL;
            size_t jsz = 0;
            if (extract_psd_thumbnail(&r, &jbuf, &jsz)) {
                ret = ifcover_decode_image_dib(jbuf, jsz, max_size, L"thumb.jpg", pHBInfo, pHBm);
                free(jbuf);
            }
        } else if (is_blend_magic(hdr, 12)) {
            int w = 0, h = 0, stride = 0;
            uint8_t *bgr = NULL;
            if (extract_blend_thumbnail(&r, &w, &h, &bgr, &stride)) {
                ret = ifcover_dib_from_bgr24_topdown(bgr, w, h, stride, pHBInfo, pHBm);
                free(bgr);
            }
        }
    }

    tr_close(&r);
    return ret;
}
