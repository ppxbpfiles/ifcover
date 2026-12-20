#include "raw_handler.h"
#include "config.h"
#include "dib.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* -------------------------------------------------------------------------
 * Supported camera RAW extensions & magic detection
 * ------------------------------------------------------------------------- */

int ifcover_is_supported_raw_ext(const wchar_t *ext)
{
    static const wchar_t *const exts[] = {
        L"dng", L"cr2", L"cr3", L"crw",
        L"nef", L"nrw",
        L"arw", L"sr2", L"srf",
        L"orf", L"rw2", L"raf", L"pef", L"rwl", L"srw",
        L"x3f", L"mrw", L"mdc",
        L"dcr", L"k25", L"kdc", L"erf",
        L"iiq", L"3fr", L"fff", L"mef", L"mos", L"rmf", L"sti", L"raw"
    };
    size_t i;
    if (!ext || !ext[0])
        return 0;
    for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (_wcsicmp(ext, exts[i]) == 0)
            return 1;
    }
    return 0;
}

static uint16_t rd_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint16_t rd_u16_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rd_u32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t rd_u64_be(const uint8_t *p)
{
    return ((uint64_t)rd_u32_be(p) << 32) | (uint64_t)rd_u32_be(p + 4);
}

static uint16_t rd_u16_e(const uint8_t *p, int be)
{
    return be ? rd_u16_be(p) : rd_u16_le(p);
}

static uint32_t rd_u32_e(const uint8_t *p, int be)
{
    return be ? rd_u32_be(p) : rd_u32_le(p);
}

static int is_tiff_magic_buf(const uint8_t *b, size_t len)
{
    if (len < 8) return 0;
    /* Standard TIFF LE / BE */
    if (b[0] == 'I' && b[1] == 'I' && b[2] == 0x2A && b[3] == 0x00) return 1;
    if (b[0] == 'M' && b[1] == 'M' && b[2] == 0x00 && b[3] == 0x2A) return 1;
    /* Olympus ORF (IIRO / IIRS) */
    if (b[0] == 'I' && b[1] == 'I' && b[2] == 'R' && (b[3] == 'O' || b[3] == 'S')) return 1;
    /* Panasonic RW2 (II 0x55 0x00) */
    if (b[0] == 'I' && b[1] == 'I' && b[2] == 0x55 && b[3] == 0x00) return 1;
    return 0;
}

static int has_dng_version_tag_in_header(const uint8_t *b, size_t len)
{
    int be;
    uint32_t ifd_off;
    uint16_t count, i;
    if (len < 16) return 0;
    if (b[0] == 'I' && b[1] == 'I' && b[2] == 0x2A && b[3] == 0x00)
        be = 0;
    else if (b[0] == 'M' && b[1] == 'M' && b[2] == 0x00 && b[3] == 0x2A)
        be = 1;
    else
        return 0;

    ifd_off = rd_u32_e(b + 4, be);
    if ((uint64_t)ifd_off + 2 > (uint64_t)len)
        return 0;
    count = rd_u16_e(b + ifd_off, be);
    for (i = 0; i < count; i++) {
        uint64_t pos = (uint64_t)ifd_off + 2 + (uint64_t)i * 12;
        if (pos + 12 > (uint64_t)len) break;
        if (rd_u16_e(b + pos, be) == 0xC612) /* DNGVersion */
            return 1;
    }
    return 0;
}

int ifcover_is_raw_magic(const uint8_t *buf, size_t len, int has_raw_ext)
{
    if (!buf || len < 8)
        return 0;

    /* Unambiguous dedicated RAW container signatures */
    if (len >= 16 && memcmp(buf, "FUJIFILMCCD-RAW ", 16) == 0)
        return 1; /* RAF */
    if (len >= 12 && memcmp(buf + 4, "ftypcrx ", 8) == 0)
        return 1; /* CR3 */
    if (len >= 14 && (memcmp(buf, "II", 2) == 0 || memcmp(buf, "MM", 2) == 0) &&
        memcmp(buf + 6, "HEAPCCDR", 8) == 0)
        return 1; /* CRW */
    if (buf[0] == 0x00 && buf[1] == 'M' && buf[2] == 'R' && buf[3] == 'M')
        return 1; /* MRW */
    if (memcmp(buf, "FOVb", 4) == 0)
        return 1; /* X3F */
    if (buf[0] == 'I' && buf[1] == 'I' && buf[2] == 'R' && (buf[3] == 'O' || buf[3] == 'S'))
        return 1; /* ORF */
    if (buf[0] == 'I' && buf[1] == 'I' && buf[2] == 0x55 && buf[3] == 0x00)
        return 1; /* RW2 */
    if (len >= 12 && is_tiff_magic_buf(buf, len) &&
        buf[8] == 'C' && buf[9] == 'R' && buf[10] == 0x02)
        return 1; /* CR2 */
    /* Phase One IIQ special header ("IIII" + "raw") */
    if (len >= 12 && memcmp(buf, "IIII", 4) == 0 && memcmp(buf + 8, "raw", 3) == 0)
        return 1;

    /* Generic TIFF: accept unconditionally when filename has a RAW extension,
       or when DNGVersion tag is visible in IFD0 for extensionless buffers */
    if (is_tiff_magic_buf(buf, len)) {
        if (has_raw_ext)
            return 1;
        if (has_dng_version_tag_in_header(buf, len))
            return 1;
    }

    /* Some RAW files (e.g. non-standard .raw or future formats) when extension is explicitly RAW */
    if (has_raw_ext && len >= 12 && memcmp(buf + 4, "ftyp", 4) == 0)
        return 1;

    return 0;
}

/* -------------------------------------------------------------------------
 * Cached random-access reader (avoids reading 50MB RAW files into RAM)
 * ------------------------------------------------------------------------- */

#define RAW_CACHE_SIZE 4096

typedef struct RawReader {
    int            is_mem;
    const uint8_t *mem;
    HANDLE         hFile;
    uint64_t       base_off;
    uint64_t       size;
    uint8_t        cache[RAW_CACHE_SIZE];
    uint64_t       cache_off;
    size_t         cache_len;
} RawReader;

static int raw_reader_open(RawReader *r, const IfCoverInput *in)
{
    memset(r, 0, sizeof(*r));
    r->hFile = INVALID_HANDLE_VALUE;

    if (in->is_memory) {
        if (!in->mem || in->mem_size == 0)
            return 0;
        r->is_mem = 1;
        r->mem = in->mem;
        r->size = in->mem_size;
        return 1;
    }

    if (!in->path || !in->path[0])
        return 0;

    r->hFile = CreateFileW(
        in->path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (r->hFile == INVALID_HANDLE_VALUE)
        return 0;

    {
        LARGE_INTEGER fsz;
        if (!GetFileSizeEx(r->hFile, &fsz) || fsz.QuadPart <= 0) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        if (in->offset < 0 || (uint64_t)in->offset >= (uint64_t)fsz.QuadPart) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        r->base_off = (uint64_t)in->offset;
        r->size = (uint64_t)fsz.QuadPart - r->base_off;
    }
    return 1;
}

static void raw_reader_close(RawReader *r)
{
    if (r->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(r->hFile);
        r->hFile = INVALID_HANDLE_VALUE;
    }
}

static int raw_read_at(RawReader *r, uint64_t off, void *dst, size_t len)
{
    uint8_t *out = (uint8_t *)dst;
    if (len == 0) return 1;
    if (off > r->size || len > r->size - off)
        return 0;

    if (r->is_mem) {
        memcpy(out, r->mem + off, len);
        return 1;
    }

    /* Fast path: satisfied from 4KB cache */
    if (len <= RAW_CACHE_SIZE) {
        if (r->cache_len > 0 && off >= r->cache_off &&
            off + len <= r->cache_off + r->cache_len) {
            memcpy(out, r->cache + (off - r->cache_off), len);
            return 1;
        }
        /* Refill cache starting at off */
        {
            LARGE_INTEGER pos;
            DWORD want = (DWORD)((r->size - off < RAW_CACHE_SIZE) ? (r->size - off) : RAW_CACHE_SIZE);
            DWORD got = 0;
            pos.QuadPart = (LONGLONG)(r->base_off + off);
            if (!SetFilePointerEx(r->hFile, pos, NULL, FILE_BEGIN))
                return 0;
            if (!ReadFile(r->hFile, r->cache, want, &got, NULL) || got < len) {
                r->cache_len = 0;
                return 0;
            }
            r->cache_off = off;
            r->cache_len = got;
            memcpy(out, r->cache, len);
            return 1;
        }
    }

    /* Direct large read */
    {
        LARGE_INTEGER pos;
        size_t total = 0;
        pos.QuadPart = (LONGLONG)(r->base_off + off);
        if (!SetFilePointerEx(r->hFile, pos, NULL, FILE_BEGIN))
            return 0;
        while (total < len) {
            DWORD chunk = ((len - total) > (4u * 1024u * 1024u))
                              ? (4u * 1024u * 1024u)
                              : (DWORD)(len - total);
            DWORD got = 0;
            if (!ReadFile(r->hFile, out + total, chunk, &got, NULL) || got == 0)
                return 0;
            total += got;
        }
    }
    return 1;
}

/* -------------------------------------------------------------------------
 * Embedded preview candidate list & JPEG/EXIF probing
 * ------------------------------------------------------------------------- */

enum {
    RAW_CAND_ENCODED     = 0, /* JPEG or other encoded image (PNG/WebP/HEIF/BMP/etc.) */
    RAW_CAND_RGB24_STRIP = 1  /* Uncompressed 8-bit RGB (3 samples/px) */
};

#define MAX_RAW_CANDIDATES 32
#define MAX_PREVIEW_BYTES  (32ULL * 1024ULL * 1024ULL)

typedef struct RawCandidate {
    int      kind;
    uint64_t offset;
    uint64_t length;
    int      width;
    int      height;
    int      row_stride;   /* For RAW_CAND_RGB24_STRIP (0 = width * 3) */
    int      orientation;  /* 0 = unspecified, 1..8 = EXIF orientation */
    int      is_jpeg;
    int      is_non_jpeg;  /* PNG/WebP/HEIF/BMP/JXL */
    wchar_t  hint_ext[12]; /* e.g. L"preview.jpg" */
} RawCandidate;

typedef struct RawScanCtx {
    RawReader   *r;
    RawCandidate cands[MAX_RAW_CANDIDATES];
    int          num_cands;
    int          container_orientation; /* IFD0 / CMT1 orientation (1..8, 0=none) */
    uint64_t     visited[64];
    int          num_visited;
} RawScanCtx;

static int mark_visited(RawScanCtx *ctx, uint64_t off)
{
    int i;
    for (i = 0; i < ctx->num_visited; i++) {
        if (ctx->visited[i] == off)
            return 0;
    }
    if (ctx->num_visited < 64)
        ctx->visited[ctx->num_visited++] = off;
    return 1;
}

/* Parse EXIF APP1 Orientation (1..8) from an EXIF TIFF block inside JPEG */
static int parse_exif_orientation_mem(const uint8_t *tiff, size_t len)
{
    int be;
    uint32_t ifd_off;
    uint16_t count, i;
    if (len < 16) return 0;
    if (tiff[0] == 'I' && tiff[1] == 'I' && tiff[2] == 0x2A && tiff[3] == 0x00)
        be = 0;
    else if (tiff[0] == 'M' && tiff[1] == 'M' && tiff[2] == 0x00 && tiff[3] == 0x2A)
        be = 1;
    else
        return 0;

    ifd_off = rd_u32_e(tiff + 4, be);
    if ((uint64_t)ifd_off + 2 > (uint64_t)len)
        return 0;
    count = rd_u16_e(tiff + ifd_off, be);
    for (i = 0; i < count; i++) {
        uint64_t pos = (uint64_t)ifd_off + 2 + (uint64_t)i * 12;
        uint16_t tag, type;
        if (pos + 12 > (uint64_t)len) break;
        tag = rd_u16_e(tiff + pos, be);
        type = rd_u16_e(tiff + pos + 2, be);
        if (tag == 0x0112 && type == 3) {
            uint16_t val = rd_u16_e(tiff + pos + 8, be);
            if (val >= 1 && val <= 8)
                return (int)val;
        }
    }
    return 0;
}

/* Inspect a JPEG buffer header:
   Returns 1 if valid baseline/extended/progressive JPEG (SOF0/1/2),
   0 if invalid or lossless Bayer JPEG (SOF3/7/11/15). */
static int probe_jpeg_header(const uint8_t *buf, size_t len, int *out_w, int *out_h, int *out_orient)
{
    size_t pos = 2;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (out_orient) *out_orient = 0;

    if (len < 16 || buf[0] != 0xFF || buf[1] != 0xD8)
        return 0;

    while (pos + 4 <= len) {
        uint8_t marker;
        uint16_t seg_len;
        while (pos < len && buf[pos] != 0xFF) pos++;
        while (pos < len && buf[pos] == 0xFF) pos++;
        if (pos >= len) break;
        marker = buf[pos++];

        if (marker == 0xD9 || marker == 0xDA) /* EOI or SOS */
            break;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7))
            continue;

        if (pos + 2 > len) break;
        seg_len = rd_u16_be(buf + pos);
        if (seg_len < 2) break;

        /* Lossless JPEG (SOF3/7/11/15): used for RAW Bayer sensor data, NOT a preview! */
        if (marker == 0xC3 || marker == 0xC7 || marker == 0xCB || marker == 0xCF)
            return 0;

        /* Baseline / Extended / Progressive DCT (SOF0/1/2) */
        if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2) {
            if (pos + 7 <= len) {
                int h = (int)rd_u16_be(buf + pos + 3);
                int w = (int)rd_u16_be(buf + pos + 5);
                if (w > 0 && h > 0) {
                    if (out_w) *out_w = w;
                    if (out_h) *out_h = h;
                    return 1;
                }
            }
            return 0;
        }

        /* EXIF APP1 */
        if (marker == 0xE1 && out_orient && *out_orient == 0 && seg_len > 14 &&
            pos + seg_len <= len && memcmp(buf + pos + 2, "Exif\0\0", 6) == 0) {
            *out_orient = parse_exif_orientation_mem(buf + pos + 8, (size_t)seg_len - 8);
        }

        if (pos + seg_len > len) break;
        pos += seg_len;
    }

    return 0;
}

static void add_encoded_candidate(
    RawScanCtx *ctx,
    uint64_t offset,
    uint64_t length,
    int hint_w,
    int hint_h,
    int local_orient)
{
    uint8_t probe[65536];
    size_t probe_len;
    RawCandidate c;
    int i;

    if (ctx->num_cands >= MAX_RAW_CANDIDATES)
        return;
    if (length < 128 || length > MAX_PREVIEW_BYTES)
        return;
    if (offset > ctx->r->size || length > ctx->r->size - offset)
        return;

    /* Deduplicate identical offset */
    for (i = 0; i < ctx->num_cands; i++) {
        if (ctx->cands[i].kind == RAW_CAND_ENCODED && ctx->cands[i].offset == offset) {
            if (length > ctx->cands[i].length)
                ctx->cands[i].length = length;
            return;
        }
    }

    probe_len = (length < sizeof(probe)) ? (size_t)length : sizeof(probe);
    if (!raw_read_at(ctx->r, offset, probe, probe_len))
        return;

    memset(&c, 0, sizeof(c));
    c.kind = RAW_CAND_ENCODED;
    c.offset = offset;
    c.length = length;
    c.width = hint_w;
    c.height = hint_h;
    c.orientation = local_orient;

    if (probe_len >= 4 && probe[0] == 0xFF && probe[1] == 0xD8 && probe[2] == 0xFF) {
        int jw = 0, jh = 0, jor = 0;
        if (!probe_jpeg_header(probe, probe_len, &jw, &jh, &jor)) {
            /* Might be lossless SOF3 Bayer data, or SOF past 64KB (rare) */
            if (probe_len < (size_t)length) {
                /* Check specifically if SOF3 appeared vs just large APP1/ICC before SOF */
                /* If APP1/ICC > 64KB, accept tentatively only if no SOF3 seen in first 64KB */
                size_t p = 2;
                int saw_lossless = 0, saw_sos = 0;
                while (p + 4 <= probe_len) {
                    uint8_t m;
                    uint16_t sl;
                    while (p < probe_len && probe[p] != 0xFF) p++;
                    while (p < probe_len && probe[p] == 0xFF) p++;
                    if (p >= probe_len) break;
                    m = probe[p++];
                    if (m == 0xC3 || m == 0xC7 || m == 0xCB || m == 0xCF) { saw_lossless = 1; break; }
                    if (m == 0xDA || m == 0xD9) { saw_sos = 1; break; }
                    if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
                    if (p + 2 > probe_len) break;
                    sl = rd_u16_be(probe + p);
                    if (sl < 2 || p + sl > probe_len) break;
                    p += sl;
                }
                if (saw_lossless || saw_sos)
                    return;
            } else {
                return;
            }
        }
        c.is_jpeg = 1;
        if (jw > 0 && jh > 0) {
            c.width = jw;
            c.height = jh;
        }
        if (jor >= 1 && jor <= 8)
            c.orientation = jor;
        wcscpy(c.hint_ext, L"prev.jpg");
    } else if (probe_len >= 24 && memcmp(probe, "\x89PNG\r\n\x1a\n", 8) == 0) {
        c.is_non_jpeg = 1;
        c.width = (int)rd_u32_be(probe + 16);
        c.height = (int)rd_u32_be(probe + 20);
        wcscpy(c.hint_ext, L"prev.png");
    } else if (probe_len >= 12 && memcmp(probe, "RIFF", 4) == 0 && memcmp(probe + 8, "WEBP", 4) == 0) {
        c.is_non_jpeg = 1;
        wcscpy(c.hint_ext, L"prev.webp");
    } else if (probe_len >= 26 && probe[0] == 'B' && probe[1] == 'M') {
        int bw = (int)(int32_t)rd_u32_le(probe + 18);
        int bh = (int)(int32_t)rd_u32_le(probe + 22);
        if (bh < 0) bh = -bh;
        c.is_non_jpeg = 1;
        if (bw > 0 && bh > 0) { c.width = bw; c.height = bh; }
        wcscpy(c.hint_ext, L"prev.bmp");
    } else if (probe_len >= 12 && memcmp(probe + 4, "ftyp", 4) == 0 && memcmp(probe + 8, "crx ", 4) != 0) {
        c.is_non_jpeg = 1;
        if (memcmp(probe + 8, "avif", 4) == 0 || memcmp(probe + 8, "avis", 4) == 0)
            wcscpy(c.hint_ext, L"prev.avif");
        else
            wcscpy(c.hint_ext, L"prev.heic");
    } else if ((probe_len >= 2 && probe[0] == 0xFF && probe[1] == 0x0A) ||
               (probe_len >= 12 && memcmp(probe, "\x00\x00\x00\x0CJXL ", 8) == 0)) {
        c.is_non_jpeg = 1;
        wcscpy(c.hint_ext, L"prev.jxl");
    } else {
        return;
    }

    ctx->cands[ctx->num_cands++] = c;
}

static void add_rgb24_candidate(
    RawScanCtx *ctx,
    uint64_t offset,
    uint64_t length,
    int width,
    int height,
    int row_stride,
    int local_orient)
{
    RawCandidate c;
    if (ctx->num_cands >= MAX_RAW_CANDIDATES)
        return;
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192)
        return;
    if (row_stride <= 0)
        row_stride = width * 3;
    if ((uint64_t)row_stride * (uint64_t)height > length ||
        (uint64_t)row_stride * (uint64_t)height > MAX_PREVIEW_BYTES)
        return;
    if (offset > ctx->r->size || length > ctx->r->size - offset)
        return;

    memset(&c, 0, sizeof(c));
    c.kind = RAW_CAND_RGB24_STRIP;
    c.offset = offset;
    c.length = length;
    c.width = width;
    c.height = height;
    c.row_stride = row_stride;
    c.orientation = local_orient;
    ctx->cands[ctx->num_cands++] = c;
}

/* -------------------------------------------------------------------------
 * TIFF / EXIF / SubIFD / Olympus & Minolta MakerNote walker
 * ------------------------------------------------------------------------- */

static uint32_t tiff_entry_val_u32(const uint8_t *ent, uint16_t type, uint32_t count, int be)
{
    (void)count;
    if (type == 3 /* SHORT */)
        return (uint32_t)rd_u16_e(ent + 8, be);
    if (type == 1 /* BYTE */)
        return (uint32_t)ent[8];
    return rd_u32_e(ent + 8, be);
}

static void walk_tiff_ifd(
    RawScanCtx *ctx,
    uint64_t tiff_base,
    uint64_t tiff_limit,
    uint64_t ifd_rel_off,
    int be,
    int is_ifd0,
    int depth);

static void parse_maker_note(
    RawScanCtx *ctx,
    uint64_t tiff_base,
    uint64_t tiff_limit,
    uint64_t mn_abs_off,
    uint32_t mn_len,
    int parent_be,
    int depth)
{
    uint8_t hdr[24];
    if (depth >= 4 || mn_len < 16 || mn_abs_off > ctx->r->size || mn_len > ctx->r->size - mn_abs_off)
        return;
    if (!raw_read_at(ctx->r, mn_abs_off, hdr, (mn_len < sizeof(hdr)) ? mn_len : sizeof(hdr)))
        return;

    /* Olympus "OLYMPUS\0II" (12-byte header, offsets relative to mn_abs_off) */
    if (mn_len >= 14 && memcmp(hdr, "OLYMPUS\0", 8) == 0 &&
        ((hdr[8] == 'I' && hdr[9] == 'I') || (hdr[8] == 'M' && hdr[9] == 'M'))) {
        int mbe = (hdr[8] == 'M');
        uint8_t cnt_b[2];
        uint16_t cnt, i;
        if (!raw_read_at(ctx->r, mn_abs_off + 12, cnt_b, 2))
            return;
        cnt = rd_u16_e(cnt_b, mbe);
        if (cnt > 256) cnt = 256;
        for (i = 0; i < cnt; i++) {
            uint8_t e[12];
            uint16_t tag, type;
            uint32_t count, val;
            if (!raw_read_at(ctx->r, mn_abs_off + 14 + (uint64_t)i * 12, e, 12))
                break;
            tag = rd_u16_e(e, mbe);
            type = rd_u16_e(e + 2, mbe);
            count = rd_u32_e(e + 4, mbe);
            val = tiff_entry_val_u32(e, type, count, mbe);
            if (tag == 0x0100 && count > 128) {
                /* ThumbnailImage */
                add_encoded_candidate(ctx, mn_abs_off + val, count, 0, 0, 0);
            } else if (tag == 0x2020 && val > 0 && val < mn_len) {
                /* CameraSettings sub-IFD (contains PreviewImageStart 0x0101 / Length 0x0102) */
                uint8_t cs_cnt_b[2];
                uint16_t cs_cnt, j;
                uint32_t p_off = 0, p_len = 0;
                if (raw_read_at(ctx->r, mn_abs_off + val, cs_cnt_b, 2)) {
                    cs_cnt = rd_u16_e(cs_cnt_b, mbe);
                    if (cs_cnt > 256) cs_cnt = 256;
                    for (j = 0; j < cs_cnt; j++) {
                        uint8_t ce[12];
                        uint16_t ctag, ctype;
                        uint32_t ccount, cval;
                        if (!raw_read_at(ctx->r, mn_abs_off + val + 2 + (uint64_t)j * 12, ce, 12))
                            break;
                        ctag = rd_u16_e(ce, mbe);
                        ctype = rd_u16_e(ce + 2, mbe);
                        ccount = rd_u32_e(ce + 4, mbe);
                        cval = tiff_entry_val_u32(ce, ctype, ccount, mbe);
                        if (ctag == 0x0101) p_off = cval;
                        else if (ctag == 0x0102) p_len = cval;
                    }
                    if (p_off > 0 && p_len > 128) {
                        /* PreviewImageStart is relative to TIFF base or mn_abs_off depending on model */
                        add_encoded_candidate(ctx, tiff_base + p_off, p_len, 0, 0, 0);
                        add_encoded_candidate(ctx, mn_abs_off + p_off, p_len, 0, 0, 0);
                    }
                }
            }
        }
        return;
    }

    /* Minolta / Sony MakerNote (starts directly with IFD count, offsets relative to tiff_base) */
    if (mn_abs_off >= tiff_base && mn_abs_off - tiff_base < tiff_limit) {
        uint16_t cnt = rd_u16_e(hdr, parent_be);
        if (cnt >= 2 && cnt <= 200 && 2 + (uint32_t)cnt * 12 <= mn_len) {
            uint16_t i;
            uint32_t tn_off = 0, tn_len = 0;
            for (i = 0; i < cnt; i++) {
                uint8_t e[12];
                uint16_t tag, type;
                uint32_t count, val;
                if (!raw_read_at(ctx->r, mn_abs_off + 2 + (uint64_t)i * 12, e, 12))
                    break;
                tag = rd_u16_e(e, parent_be);
                type = rd_u16_e(e + 2, parent_be);
                count = rd_u32_e(e + 4, parent_be);
                val = tiff_entry_val_u32(e, type, count, parent_be);
                if (tag == 0x0081 && count > 128) {
                    add_encoded_candidate(ctx, tiff_base + val, count, 0, 0, 0);
                } else if (tag == 0x0088) {
                    tn_off = val;
                } else if (tag == 0x0089) {
                    tn_len = val;
                }
            }
            if (tn_off > 0 && tn_len > 128)
                add_encoded_candidate(ctx, tiff_base + tn_off, tn_len, 0, 0, 0);
        }
    }
}

static void walk_tiff_ifd(
    RawScanCtx *ctx,
    uint64_t tiff_base,
    uint64_t tiff_limit,
    uint64_t ifd_rel_off,
    int be,
    int is_ifd0,
    int depth)
{
    int chain_steps = 0;

    if (depth >= 4)
        return;

    while (ifd_rel_off > 0 && ifd_rel_off + 2 <= tiff_limit && chain_steps < 16) {
        uint64_t abs_ifd = tiff_base + ifd_rel_off;
        uint8_t cnt_b[2];
        uint16_t count, i;
        uint8_t *entries = NULL;
        uint8_t next_b[4];
        uint32_t next_ifd = 0;

        /* Collected tags for this IFD */
        uint32_t img_w = 0, img_h = 0;
        uint32_t compression = 0, photometric = 0, spp = 0, planar = 1;
        uint32_t bps_ok_8 = 0;
        uint32_t orient = 0;
        uint32_t jpg_off = 0, jpg_len = 0;
        uint32_t strip_off = 0, strip_cnt = 0, strip_bytes = 0, strip_bytes_cnt = 0;
        uint32_t strip_off_type = 4, strip_bytes_type = 4;
        uint32_t rw2_jpg_off = 0, rw2_jpg_len = 0;
        uint32_t exif_ifd_off = 0;
        uint32_t mn_off = 0, mn_len = 0;
        uint32_t sub_ifds[16];
        int      num_sub_ifds = 0;

        if (!mark_visited(ctx, abs_ifd))
            break;
        chain_steps++;

        if (!raw_read_at(ctx->r, abs_ifd, cnt_b, 2))
            break;
        count = rd_u16_e(cnt_b, be);
        if (count == 0 || count > 512)
            break;
        if (ifd_rel_off + 2 + (uint64_t)count * 12 > tiff_limit)
            break;

        entries = (uint8_t *)malloc((size_t)count * 12);
        if (!entries)
            break;
        if (!raw_read_at(ctx->r, abs_ifd + 2, entries, (size_t)count * 12)) {
            free(entries);
            break;
        }

        if (ifd_rel_off + 2 + (uint64_t)count * 12 + 4 <= tiff_limit &&
            raw_read_at(ctx->r, abs_ifd + 2 + (uint64_t)count * 12, next_b, 4)) {
            next_ifd = rd_u32_e(next_b, be);
        }

        for (i = 0; i < count; i++) {
            const uint8_t *e = entries + (size_t)i * 12;
            uint16_t tag = rd_u16_e(e, be);
            uint16_t type = rd_u16_e(e + 2, be);
            uint32_t cnt = rd_u32_e(e + 4, be);
            uint32_t val = tiff_entry_val_u32(e, type, cnt, be);
            uint32_t raw_off = rd_u32_e(e + 8, be);

            switch (tag) {
            case 0x002E: /* Panasonic RW2 JpgFromRaw */
                if (cnt > 128) {
                    rw2_jpg_off = raw_off;
                    rw2_jpg_len = cnt;
                }
                break;
            case 0x0100: /* ImageWidth */
                img_w = val;
                break;
            case 0x0101: /* ImageLength */
                img_h = val;
                break;
            case 0x0102: /* BitsPerSample */
                if (cnt == 1) {
                    bps_ok_8 = (val == 8);
                } else if (cnt == 3 && type == 3) {
                    uint8_t bps[6];
                    if (raw_off + 6 <= tiff_limit &&
                        raw_read_at(ctx->r, tiff_base + raw_off, bps, 6)) {
                        bps_ok_8 = (rd_u16_e(bps, be) == 8 &&
                                    rd_u16_e(bps + 2, be) == 8 &&
                                    rd_u16_e(bps + 4, be) == 8);
                    }
                }
                break;
            case 0x0103: /* Compression */
                compression = val;
                break;
            case 0x0106: /* PhotometricInterpretation */
                photometric = val;
                break;
            case 0x0111: /* StripOffsets */
                strip_off = (cnt == 1) ? val : raw_off;
                strip_cnt = cnt;
                strip_off_type = type;
                break;
            case 0x0112: /* Orientation */
                if (val >= 1 && val <= 8)
                    orient = val;
                break;
            case 0x0115: /* SamplesPerPixel */
                spp = val;
                break;
            case 0x0117: /* StripByteCounts */
                strip_bytes = (cnt == 1) ? val : raw_off;
                strip_bytes_cnt = cnt;
                strip_bytes_type = type;
                break;
            case 0x011C: /* PlanarConfiguration */
                planar = val;
                break;
            case 0x014A: /* SubIFDs */
                if (cnt == 1) {
                    if (num_sub_ifds < 16)
                        sub_ifds[num_sub_ifds++] = raw_off;
                } else if (cnt > 1 && cnt <= 16 && (type == 4 || type == 13)) {
                    uint8_t sbuf[64];
                    uint32_t j;
                    if ((uint64_t)raw_off + (uint64_t)cnt * 4 <= tiff_limit &&
                        raw_read_at(ctx->r, tiff_base + raw_off, sbuf, (size_t)cnt * 4)) {
                        for (j = 0; j < cnt && num_sub_ifds < 16; j++)
                            sub_ifds[num_sub_ifds++] = rd_u32_e(sbuf + j * 4, be);
                    }
                }
                break;
            case 0x0201: /* JPEGInterchangeFormat */
                jpg_off = val;
                break;
            case 0x0202: /* JPEGInterchangeFormatLength */
                jpg_len = val;
                break;
            case 0x8769: /* ExifIFD */
                exif_ifd_off = raw_off;
                break;
            case 0x927C: /* MakerNote (inside ExifIFD) */
                mn_off = raw_off;
                mn_len = cnt;
                break;
            default:
                break;
            }
        }

        free(entries);

        if (is_ifd0 && chain_steps == 1 && orient >= 1 && orient <= 8 &&
            ctx->container_orientation == 0) {
            ctx->container_orientation = (int)orient;
        }

        /* 1. Panasonic RW2 embedded JPEG */
        if (rw2_jpg_off > 0 && rw2_jpg_len > 128)
            add_encoded_candidate(ctx, tiff_base + rw2_jpg_off, rw2_jpg_len, 0, 0, (int)orient);

        /* 2. Standard EXIF/TIFF JPEGInterchangeFormat (CR2/NEF/ARW/DNG/PEF/ORF/MRW/etc.) */
        if (jpg_off > 0 && jpg_len > 128)
            add_encoded_candidate(ctx, tiff_base + jpg_off, jpg_len, (int)img_w, (int)img_h, (int)orient);

        /* 3. Single-strip JPEG or other encoded preview (DNG SubIFD, CR2 IFD0, NEF SubIFD) */
        if (strip_cnt == 1 && strip_bytes_cnt == 1 && strip_off > 0 && strip_bytes > 128) {
            if (compression == 6 || compression == 7 || compression == 0) {
                add_encoded_candidate(ctx, tiff_base + strip_off, strip_bytes,
                                      (int)img_w, (int)img_h, (int)orient);
            } else if (compression == 1 && photometric == 2 && spp == 3 && bps_ok_8 && planar == 1) {
                add_rgb24_candidate(ctx, tiff_base + strip_off, strip_bytes,
                                    (int)img_w, (int)img_h, (int)img_w * 3, (int)orient);
            }
        } else if (strip_cnt > 1 && strip_cnt == strip_bytes_cnt &&
                   compression == 1 && photometric == 2 && spp == 3 && bps_ok_8 && planar == 1 &&
                   img_w > 0 && img_h > 0 && img_w <= 2048 && img_h <= 2048 &&
                   strip_off_type == 4 && strip_bytes_type == 4) {
            /* Contiguous multi-strip uncompressed 8-bit RGB preview (common in DNG IFD0!) */
            uint8_t first_off_b[4], last_off_b[4], last_cnt_b[4];
            if ((uint64_t)strip_off + (uint64_t)strip_cnt * 4 <= tiff_limit &&
                (uint64_t)strip_bytes + (uint64_t)strip_bytes_cnt * 4 <= tiff_limit &&
                raw_read_at(ctx->r, tiff_base + strip_off, first_off_b, 4) &&
                raw_read_at(ctx->r, tiff_base + strip_off + (uint64_t)(strip_cnt - 1) * 4, last_off_b, 4) &&
                raw_read_at(ctx->r, tiff_base + strip_bytes + (uint64_t)(strip_cnt - 1) * 4, last_cnt_b, 4)) {
                uint32_t f_off = rd_u32_e(first_off_b, be);
                uint32_t l_off = rd_u32_e(last_off_b, be);
                uint32_t l_cnt = rd_u32_e(last_cnt_b, be);
                uint64_t total_span = (l_off >= f_off) ? ((uint64_t)(l_off - f_off) + (uint64_t)l_cnt) : 0;
                uint64_t expect = (uint64_t)img_w * (uint64_t)img_h * 3ULL;
                if (total_span == expect) {
                    add_rgb24_candidate(ctx, tiff_base + f_off, expect,
                                        (int)img_w, (int)img_h, (int)img_w * 3, (int)orient);
                }
            }
        }

        /* 4. Recurse into SubIFDs */
        for (i = 0; i < (uint16_t)num_sub_ifds; i++) {
            if (sub_ifds[i] > 0 && sub_ifds[i] < tiff_limit)
                walk_tiff_ifd(ctx, tiff_base, tiff_limit, sub_ifds[i], be, 0, depth + 1);
        }

        /* 5. Recurse into ExifIFD (for MakerNote previews) */
        if (exif_ifd_off > 0 && exif_ifd_off < tiff_limit)
            walk_tiff_ifd(ctx, tiff_base, tiff_limit, exif_ifd_off, be, 0, depth + 1);

        /* 6. MakerNote preview extraction (Olympus ORF / Minolta / Sony) */
        if (mn_off > 0 && mn_len >= 16)
            parse_maker_note(ctx, tiff_base, tiff_limit, tiff_base + mn_off, mn_len, be, depth + 1);

        ifd_rel_off = next_ifd;
        is_ifd0 = 0;
    }
}

static void scan_tiff_range(RawScanCtx *ctx, uint64_t base, uint64_t limit)
{
    uint8_t hdr[12];
    int be;
    uint32_t first_ifd;

    if (limit < 12 || base > ctx->r->size || limit > ctx->r->size - base)
        return;
    if (!raw_read_at(ctx->r, base, hdr, sizeof(hdr)))
        return;

    /* Phase One IIQ: "IIII" + version(4) + "raw" -> TIFF IFD offset at +12 */
    if (memcmp(hdr, "IIII", 4) == 0) {
        uint8_t iiq_off_b[4];
        if (limit >= 16 && raw_read_at(ctx->r, base + 12, iiq_off_b, 4)) {
            uint32_t off = rd_u32_le(iiq_off_b);
            if (off > 0 && off < limit)
                walk_tiff_ifd(ctx, base, limit, off, 0, 1, 0);
        }
        return;
    }

    if (!is_tiff_magic_buf(hdr, sizeof(hdr)))
        return;

    be = (hdr[0] == 'M' && hdr[1] == 'M');
    /* Panasonic RW2 stores IFD0 at offset 24 (hdr[4..7] = 0x18) */
    first_ifd = rd_u32_e(hdr + 4, be);
    if (first_ifd > 0 && first_ifd < limit)
        walk_tiff_ifd(ctx, base, limit, first_ifd, be, 1, 0);
}

/* -------------------------------------------------------------------------
 * Canon CR3 (ISO BMFF) scanner
 * ------------------------------------------------------------------------- */

static int read_isobmff_box(
    RawReader *r,
    uint64_t pos,
    uint64_t end,
    uint64_t *out_box_end,
    uint64_t *out_payload_off,
    char out_type[4])
{
    uint8_t hdr[16];
    uint64_t size, hdr_len = 8;

    if (pos + 8 > end)
        return 0;
    if (!raw_read_at(r, pos, hdr, 8))
        return 0;

    size = rd_u32_be(hdr);
    memcpy(out_type, hdr + 4, 4);
    if (size == 1) {
        if (pos + 16 > end || !raw_read_at(r, pos + 8, hdr + 8, 8))
            return 0;
        size = rd_u64_be(hdr + 8);
        hdr_len = 16;
    } else if (size == 0) {
        size = end - pos;
    }
    if (size < hdr_len || pos + size > end)
        return 0;

    *out_payload_off = pos + hdr_len;
    *out_box_end = pos + size;
    return 1;
}

static void scan_cr3_prvw_or_thmb(RawScanCtx *ctx, uint64_t payload_off, uint64_t box_end)
{
    uint8_t head[64];
    size_t head_len;
    size_t i;

    if (box_end <= payload_off + 16)
        return;
    head_len = (box_end - payload_off < sizeof(head)) ? (size_t)(box_end - payload_off) : sizeof(head);
    if (!raw_read_at(ctx->r, payload_off, head, head_len))
        return;

    /* Locate JPEG SOI inside PRVW/THMB box header (typically at +16 for PRVW, +16 for THMB) */
    for (i = 0; i + 3 < head_len; i++) {
        if (head[i] == 0xFF && head[i + 1] == 0xD8 && head[i + 2] == 0xFF) {
            add_encoded_candidate(ctx, payload_off + i, box_end - (payload_off + i), 0, 0, 0);
            return;
        }
    }
}

static void scan_cr3_stbl(RawScanCtx *ctx, uint64_t pos, uint64_t end)
{
    uint64_t chunk_off = 0;
    uint32_t sample_size = 0;
    uint64_t box_end, pay_off;
    char btype[4];

    while (read_isobmff_box(ctx->r, pos, end, &box_end, &pay_off, btype)) {
        if (memcmp(btype, "stco", 4) == 0 && box_end >= pay_off + 12) {
            uint8_t b[12];
            if (raw_read_at(ctx->r, pay_off, b, 12) && rd_u32_be(b + 4) >= 1)
                chunk_off = rd_u32_be(b + 8);
        } else if (memcmp(btype, "co64", 4) == 0 && box_end >= pay_off + 16) {
            uint8_t b[16];
            if (raw_read_at(ctx->r, pay_off, b, 16) && rd_u32_be(b + 4) >= 1)
                chunk_off = rd_u64_be(b + 8);
        } else if (memcmp(btype, "stsz", 4) == 0 && box_end >= pay_off + 12) {
            uint8_t b[16];
            size_t rlen = (box_end - pay_off >= 16) ? 16 : 12;
            if (raw_read_at(ctx->r, pay_off, b, rlen)) {
                uint32_t fixed = rd_u32_be(b + 4);
                uint32_t count = rd_u32_be(b + 8);
                if (fixed > 0)
                    sample_size = fixed;
                else if (count >= 1 && rlen >= 16)
                    sample_size = rd_u32_be(b + 12);
            }
        }
        pos = box_end;
    }

    if (chunk_off > 0 && sample_size > 128)
        add_encoded_candidate(ctx, chunk_off, sample_size, 0, 0, 0);
}

static void scan_cr3_container(RawScanCtx *ctx, uint64_t pos, uint64_t end, int depth)
{
    static const uint8_t canon_meta_uuid[16] = {
        0x85, 0xC0, 0xB6, 0x87, 0x82, 0x0F, 0x11, 0xE0,
        0x81, 0x11, 0xF4, 0xCE, 0x46, 0x2B, 0x6A, 0x48
    };
    static const uint8_t canon_prvw_uuid[16] = {
        0xEA, 0xF4, 0x2B, 0x5E, 0x1C, 0x98, 0x4B, 0x88,
        0xB9, 0xFB, 0xB7, 0xDC, 0x40, 0x6E, 0x4D, 0x16
    };
    uint64_t box_end, pay_off;
    char btype[4];

    if (depth >= 6)
        return;

    while (read_isobmff_box(ctx->r, pos, end, &box_end, &pay_off, btype)) {
        if (memcmp(btype, "moov", 4) == 0 ||
            memcmp(btype, "trak", 4) == 0 ||
            memcmp(btype, "mdia", 4) == 0 ||
            memcmp(btype, "minf", 4) == 0) {
            scan_cr3_container(ctx, pay_off, box_end, depth + 1);
        } else if (memcmp(btype, "stbl", 4) == 0) {
            scan_cr3_stbl(ctx, pay_off, box_end);
        } else if (memcmp(btype, "uuid", 4) == 0 && box_end >= pay_off + 16) {
            uint8_t u[16];
            if (raw_read_at(ctx->r, pay_off, u, 16)) {
                if (memcmp(u, canon_meta_uuid, 16) == 0) {
                    scan_cr3_container(ctx, pay_off + 16, box_end, depth + 1);
                } else if (memcmp(u, canon_prvw_uuid, 16) == 0 && box_end > pay_off + 24) {
                    /* Canon top-level preview uuid box: 16B uuid + 8B header + PRVW box */
                    scan_cr3_container(ctx, pay_off + 24, box_end, depth + 1);
                    scan_cr3_prvw_or_thmb(ctx, pay_off + 16, box_end);
                }
            }
        } else if (memcmp(btype, "PRVW", 4) == 0 || memcmp(btype, "THMB", 4) == 0) {
            scan_cr3_prvw_or_thmb(ctx, pay_off, box_end);
        } else if (memcmp(btype, "CMT1", 4) == 0) {
            /* Standard TIFF IFD0 inside CR3 -> gives camera Orientation */
            scan_tiff_range(ctx, pay_off, box_end - pay_off);
        }
        pos = box_end;
    }
}

/* -------------------------------------------------------------------------
 * Fujifilm RAF scanner
 * ------------------------------------------------------------------------- */

static void scan_raf(RawScanCtx *ctx)
{
    uint8_t hdr[0x60];
    uint32_t jpg_off, jpg_len;
    if (!raw_read_at(ctx->r, 0, hdr, sizeof(hdr)))
        return;
    if (memcmp(hdr, "FUJIFILMCCD-RAW ", 16) != 0)
        return;
    jpg_off = rd_u32_be(hdr + 0x54);
    jpg_len = rd_u32_be(hdr + 0x58);
    if (jpg_off > 0 && jpg_len > 128)
        add_encoded_candidate(ctx, jpg_off, jpg_len, 0, 0, 0);
}

/* -------------------------------------------------------------------------
 * Canon CRW (CIFF) scanner
 * ------------------------------------------------------------------------- */

static void walk_ciff_dir(RawScanCtx *ctx, uint64_t heap_start, uint64_t heap_len, int be, int depth)
{
    uint8_t tail[4], cnt_b[2];
    uint32_t dir_off;
    uint16_t count, i;

    if (depth >= 4 || heap_len < 8 || heap_start > ctx->r->size || heap_len > ctx->r->size - heap_start)
        return;
    if (!raw_read_at(ctx->r, heap_start + heap_len - 4, tail, 4))
        return;
    dir_off = rd_u32_e(tail, be);
    if ((uint64_t)dir_off + 2 > heap_len - 4)
        return;
    if (!raw_read_at(ctx->r, heap_start + dir_off, cnt_b, 2))
        return;
    count = rd_u16_e(cnt_b, be);
    if (count > 256) count = 256;

    for (i = 0; i < count; i++) {
        uint8_t e[10];
        uint16_t tag;
        uint32_t sz, off;
        if ((uint64_t)dir_off + 2 + (uint64_t)(i + 1) * 10 > heap_len - 4)
            break;
        if (!raw_read_at(ctx->r, heap_start + dir_off + 2 + (uint64_t)i * 10, e, 10))
            break;
        tag = rd_u16_e(e, be);
        sz  = rd_u32_e(e + 2, be);
        off = rd_u32_e(e + 6, be);

        if ((tag & 0xC000) == 0) {
            uint16_t id = tag & 0x3FFF;
            if (id == 0x2007 || id == 0x2008) {
                add_encoded_candidate(ctx, heap_start + off, sz, 0, 0, 0);
            } else if ((tag & 0x3800) == 0x2800 || (tag & 0x3800) == 0x3000) {
                if ((uint64_t)off + sz <= heap_len)
                    walk_ciff_dir(ctx, heap_start + off, sz, be, depth + 1);
            }
        }
    }
}

static void scan_crw(RawScanCtx *ctx)
{
    uint8_t hdr[16];
    int be;
    uint32_t hdr_len;
    if (!raw_read_at(ctx->r, 0, hdr, sizeof(hdr)))
        return;
    if (memcmp(hdr + 6, "HEAPCCDR", 8) != 0)
        return;
    be = (hdr[0] == 'M' && hdr[1] == 'M');
    hdr_len = rd_u32_e(hdr + 2, be);
    if (hdr_len >= ctx->r->size)
        return;
    walk_ciff_dir(ctx, hdr_len, ctx->r->size - hdr_len, be, 0);
}

/* -------------------------------------------------------------------------
 * Minolta MRW scanner
 * ------------------------------------------------------------------------- */

static void scan_mrw(RawScanCtx *ctx)
{
    uint8_t hdr[8];
    uint32_t data_off;
    uint64_t pos = 8, end;

    if (!raw_read_at(ctx->r, 0, hdr, sizeof(hdr)))
        return;
    if (hdr[0] != 0x00 || hdr[1] != 'M' || hdr[2] != 'R' || hdr[3] != 'M')
        return;
    data_off = rd_u32_be(hdr + 4);
    end = 8ULL + (uint64_t)data_off;
    if (end > ctx->r->size)
        end = ctx->r->size;

    while (pos + 8 <= end) {
        uint8_t bh[8];
        uint32_t blen;
        if (!raw_read_at(ctx->r, pos, bh, 8))
            break;
        blen = rd_u32_be(bh + 4);
        if (pos + 8 + blen > end)
            break;
        if (bh[0] == 0x00 && bh[1] == 'T' && bh[2] == 'T' && bh[3] == 'W') {
            scan_tiff_range(ctx, pos + 8, blen);
        }
        pos += 8 + (uint64_t)blen;
    }
}

/* -------------------------------------------------------------------------
 * Sigma X3F scanner
 * ------------------------------------------------------------------------- */

static void scan_x3f(RawScanCtx *ctx)
{
    uint8_t tail[4], dh[12];
    uint32_t dir_off, num_ent, i;

    if (ctx->r->size < 64)
        return;
    if (!raw_read_at(ctx->r, ctx->r->size - 4, tail, 4))
        return;
    dir_off = rd_u32_le(tail);
    if ((uint64_t)dir_off + 12 > ctx->r->size)
        return;
    if (!raw_read_at(ctx->r, dir_off, dh, 12))
        return;
    if (memcmp(dh, "SECd", 4) != 0)
        return;

    num_ent = rd_u32_le(dh + 8);
    if (num_ent > 128) num_ent = 128;

    for (i = 0; i < num_ent; i++) {
        uint8_t e[12], sh[28];
        uint32_t e_off, e_len;
        if ((uint64_t)dir_off + 12 + (uint64_t)(i + 1) * 12 > ctx->r->size)
            break;
        if (!raw_read_at(ctx->r, (uint64_t)dir_off + 12 + (uint64_t)i * 12, e, 12))
            break;
        e_off = rd_u32_le(e);
        e_len = rd_u32_le(e + 4);
        if ((memcmp(e + 8, "IMA2", 4) == 0 || memcmp(e + 8, "IMAG", 4) == 0) &&
            e_len > 28 && (uint64_t)e_off + e_len <= ctx->r->size &&
            raw_read_at(ctx->r, e_off, sh, 28) && memcmp(sh, "SECi", 4) == 0) {
            uint32_t img_type = rd_u32_le(sh + 8);
            uint32_t fmt = rd_u32_le(sh + 12);
            uint32_t cols = rd_u32_le(sh + 16);
            uint32_t rows = rd_u32_le(sh + 20);
            uint32_t row_sz = rd_u32_le(sh + 24);
            if (img_type == 2 && fmt == 18) {
                /* Processed JPEG preview */
                add_encoded_candidate(ctx, (uint64_t)e_off + 28, e_len - 28, (int)cols, (int)rows, 0);
            } else if (img_type == 2 && fmt == 3 && cols > 0 && rows > 0) {
                /* Uncompressed 24-bit RGB preview */
                add_rgb24_candidate(ctx, (uint64_t)e_off + 28, e_len - 28,
                                    (int)cols, (int)rows, (int)(row_sz ? row_sz : cols * 3), 0);
            }
        }
    }
}

/* -------------------------------------------------------------------------
 * Candidate selection & decoding
 * ------------------------------------------------------------------------- */

static uint64_t candidate_score(const RawCandidate *c)
{
    uint64_t area = (c->width > 0 && c->height > 0)
                        ? ((uint64_t)c->width * (uint64_t)c->height)
                        : 0;
    /* Prefer encoded JPEG/image previews over small uncompressed thumbnails,
       and rank by pixel area (falling back to byte length) */
    if (c->kind == RAW_CAND_ENCODED) {
        if (area > 0)
            return (1ULL << 60) + area;
        return (1ULL << 59) + c->length;
    }
    if (area > 0)
        return (1ULL << 58) + area;
    return c->length;
}

static int compare_candidates_desc(const void *a, const void *b)
{
    uint64_t sa = candidate_score((const RawCandidate *)a);
    uint64_t sb = candidate_score((const RawCandidate *)b);
    if (sb > sa) return 1;
    if (sb < sa) return -1;
    return 0;
}

static void scan_all_previews(RawScanCtx *ctx)
{
    uint8_t hdr[16];
    size_t hlen = (ctx->r->size < sizeof(hdr)) ? (size_t)ctx->r->size : sizeof(hdr);
    if (hlen < 8 || !raw_read_at(ctx->r, 0, hdr, hlen))
        return;

    if (hlen >= 16 && memcmp(hdr, "FUJIFILMCCD-RAW ", 16) == 0) {
        scan_raf(ctx);
    } else if (hlen >= 12 && memcmp(hdr + 4, "ftyp", 4) == 0) {
        scan_cr3_container(ctx, 0, ctx->r->size, 0);
    } else if (hlen >= 14 && (memcmp(hdr, "II", 2) == 0 || memcmp(hdr, "MM", 2) == 0) &&
               memcmp(hdr + 6, "HEAPCCDR", 8) == 0) {
        scan_crw(ctx);
    } else if (hdr[0] == 0x00 && hdr[1] == 'M' && hdr[2] == 'R' && hdr[3] == 'M') {
        scan_mrw(ctx);
    } else if (memcmp(hdr, "FOVb", 4) == 0) {
        scan_x3f(ctx);
    } else {
        scan_tiff_range(ctx, 0, ctx->r->size);
    }

    if (ctx->num_cands > 1)
        qsort(ctx->cands, (size_t)ctx->num_cands, sizeof(RawCandidate), compare_candidates_desc);
}

static int resolve_effective_orientation(const RawScanCtx *ctx, const RawCandidate *c, int dec_w, int dec_h)
{
    /* If the embedded JPEG itself carried an explicit Orientation (2..8), use it */
    if (c->orientation >= 2 && c->orientation <= 8)
        return c->orientation;
    /* If the embedded JPEG explicitly said Orientation=1 and is already portrait while
       container orientation asks for 90/270 deg rotation, avoid double-rotation */
    if (c->orientation == 1 && dec_h > dec_w &&
        (ctx->container_orientation == 6 || ctx->container_orientation == 8 ||
         ctx->container_orientation == 5 || ctx->container_orientation == 7)) {
        return 1;
    }
    if (ctx->container_orientation >= 2 && ctx->container_orientation <= 8)
        return ctx->container_orientation;
    return 1;
}

static int decode_rgb24_candidate(
    RawReader *r,
    const RawCandidate *c,
    int max_size,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    size_t src_bytes = (size_t)c->row_stride * (size_t)c->height;
    uint8_t *rgb;
    int out_w = c->width, out_h = c->height;
    uint8_t *bgr;
    int y, x, ret;

    if (src_bytes == 0 || src_bytes > MAX_PREVIEW_BYTES)
        return SPI_NOT_SUPPORT;

    rgb = (uint8_t *)malloc(src_bytes);
    if (!rgb)
        return SPI_NO_MEMORY;
    if (!raw_read_at(r, c->offset, rgb, src_bytes)) {
        free(rgb);
        return SPI_FILE_READ_ERROR;
    }

    if (max_size > 0 && (out_w > max_size || out_h > max_size)) {
        if (out_w >= out_h) {
            out_h = (int)(((int64_t)out_h * max_size + out_w / 2) / out_w);
            out_w = max_size;
        } else {
            out_w = (int)(((int64_t)out_w * max_size + out_h / 2) / out_h);
            out_h = max_size;
        }
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
    }

    bgr = (uint8_t *)malloc((size_t)out_w * 3 * (size_t)out_h);
    if (!bgr) {
        free(rgb);
        return SPI_NO_MEMORY;
    }

    for (y = 0; y < out_h; y++) {
        int sy = (int)(((int64_t)y * c->height) / out_h);
        const uint8_t *sr = rgb + (size_t)sy * (size_t)c->row_stride;
        uint8_t *dr = bgr + (size_t)y * (size_t)out_w * 3;
        for (x = 0; x < out_w; x++) {
            int sx = (int)(((int64_t)x * c->width) / out_w);
            /* RGB -> BGR */
            dr[x * 3 + 0] = sr[sx * 3 + 2];
            dr[x * 3 + 1] = sr[sx * 3 + 1];
            dr[x * 3 + 2] = sr[sx * 3 + 0];
        }
    }

    free(rgb);
    ret = ifcover_dib_from_bgr24_topdown(bgr, out_w, out_h, out_w * 3, pHBInfo, pHBm);
    free(bgr);
    return ret;
}

/* -------------------------------------------------------------------------
 * Public entry points
 * ------------------------------------------------------------------------- */

int ifcover_raw_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    RawReader r;
    RawScanCtx ctx;
    int i;

    if (!in || !lpInfo)
        return SPI_OTHER_ERROR;

    if (!raw_reader_open(&r, in))
        return SPI_FILE_READ_ERROR;

    memset(&ctx, 0, sizeof(ctx));
    ctx.r = &r;
    scan_all_previews(&ctx);

    for (i = 0; i < ctx.num_cands; i++) {
        const RawCandidate *c = &ctx.cands[i];
        int w = c->width, h = c->height;

        if (w <= 0 || h <= 0) {
            if (c->kind == RAW_CAND_ENCODED) {
                uint8_t *buf = (uint8_t *)malloc((size_t)c->length);
                if (buf && raw_read_at(&r, c->offset, buf, (size_t)c->length)) {
                    PictureInfo pi;
                    if (ifcover_decode_image_info(buf, (size_t)c->length, c->hint_ext, &pi) == SPI_ALL_RIGHT) {
                        w = (int)pi.width;
                        h = (int)pi.height;
                    }
                }
                free(buf);
            }
        }

        if (w > 0 && h > 0) {
            int orient = resolve_effective_orientation(&ctx, c, w, h);
            memset(lpInfo, 0, sizeof(*lpInfo));
            if (orient >= 5 && orient <= 8) {
                lpInfo->width = h;
                lpInfo->height = w;
            } else {
                lpInfo->width = w;
                lpInfo->height = h;
            }
            lpInfo->colorDepth = 24;
            raw_reader_close(&r);
            return SPI_ALL_RIGHT;
        }
    }

    raw_reader_close(&r);

    /* Fallback: WIC -> sibling Susie 00IN plugins -> ImageMagick */
    return ifcover_decode_raw_fallback(in, 1, 0, lpInfo, NULL, NULL);
}

int ifcover_raw_render(const IfCoverInput *in, int is_preview, HLOCAL *pHBInfo, HLOCAL *pHBm)
{
    RawReader r;
    RawScanCtx ctx;
    IfCoverConfig cfg;
    int max_size;
    int i;

    if (!in || !pHBInfo || !pHBm)
        return SPI_OTHER_ERROR;

    ifcover_get_config(&cfg);
    max_size = is_preview ? cfg.max_preview_size : 0;

    if (!raw_reader_open(&r, in))
        return SPI_FILE_READ_ERROR;

    memset(&ctx, 0, sizeof(ctx));
    ctx.r = &r;
    scan_all_previews(&ctx);

    for (i = 0; i < ctx.num_cands; i++) {
        const RawCandidate *c = &ctx.cands[i];
        int ret = SPI_NOT_SUPPORT;

        if (c->kind == RAW_CAND_ENCODED) {
            uint8_t *buf = (uint8_t *)malloc((size_t)c->length);
            if (!buf) {
                raw_reader_close(&r);
                return SPI_NO_MEMORY;
            }
            if (raw_read_at(&r, c->offset, buf, (size_t)c->length)) {
                ret = ifcover_decode_image_dib(
                    buf, (size_t)c->length, max_size, c->hint_ext, pHBInfo, pHBm);
            }
            free(buf);
        } else if (c->kind == RAW_CAND_RGB24_STRIP) {
            ret = decode_rgb24_candidate(&r, c, max_size, pHBInfo, pHBm);
        }

        if (ret == SPI_ALL_RIGHT && *pHBInfo && *pHBm) {
            int dec_w = c->width, dec_h = c->height;
            BITMAPINFO *bmi = (BITMAPINFO *)LocalLock(*pHBInfo);
            if (bmi) {
                dec_w = bmi->bmiHeader.biWidth;
                dec_h = bmi->bmiHeader.biHeight;
                if (dec_h < 0) dec_h = -dec_h;
                LocalUnlock(*pHBInfo);
            }
            {
                int orient = resolve_effective_orientation(&ctx, c, dec_w, dec_h);
                if (orient >= 2 && orient <= 8)
                    ifcover_dib_apply_orientation(pHBInfo, pHBm, orient);
            }
            raw_reader_close(&r);
            return SPI_ALL_RIGHT;
        }
    }

    raw_reader_close(&r);

    /* No usable embedded preview found: delegate to WIC / sibling Susie / ImageMagick */
    return ifcover_decode_raw_fallback(in, 0, max_size, NULL, pHBInfo, pHBm);
}
