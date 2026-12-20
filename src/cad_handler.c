#include "cad_handler.h"
#include "config.h"
#include "dib.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* =========================================================================
 * Common helpers (reader + DIB-without-BITMAPFILEHEADER wrapper)
 * ========================================================================= */

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

typedef struct CadReader {
    int            is_memory;
    HANDLE         hFile;
    uint64_t       base_offset;
    uint64_t       length;
    const uint8_t *mem;
} CadReader;

static int cad_reader_open(const IfCoverInput *in, CadReader *r)
{
    memset(r, 0, sizeof(*r));
    r->hFile = INVALID_HANDLE_VALUE;
    if (!in) return 0;

    if (in->is_memory) {
        if (!in->mem || in->mem_size == 0) return 0;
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
        if (!GetFileSizeEx(r->hFile, &fsize) || fsize.QuadPart <= 0) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        off = (in->offset > 0) ? (uint64_t)in->offset : 0ULL;
        if (off >= (uint64_t)fsize.QuadPart) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        r->base_offset = off;
        r->length = (uint64_t)fsize.QuadPart - off;
        return 1;
    }
}

static void cad_reader_close(CadReader *r)
{
    if (!r->is_memory && r->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(r->hFile);
        r->hFile = INVALID_HANDLE_VALUE;
    }
}

static int cad_read_at(CadReader *r, uint64_t offset, uint8_t *dst, size_t size)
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

/* Wraps raw BITMAPINFOHEADER+bits (as embedded in DWG code 2 / DXF THUMBNAILIMAGE)
   with a 14-byte BITMAPFILEHEADER so WIC decodes 1/4/8/24/32bpp cleanly. */
static int decode_raw_dib_or_image(
    const uint8_t *raw,
    size_t len,
    int want_info_only,
    int max_size,
    const wchar_t *hint_name,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    if (!raw || len < 16)
        return SPI_NOT_SUPPORT;

    /* Already a full BMP / PNG / JPEG / GIF / WebP file? */
    if ((raw[0] == 'B' && raw[1] == 'M') ||
        (raw[0] == 0x89 && raw[1] == 'P' && raw[2] == 'N' && raw[3] == 'G') ||
        (raw[0] == 0xFF && raw[1] == 0xD8 && raw[2] == 0xFF)) {
        if (want_info_only)
            return ifcover_decode_image_info(raw, len, hint_name, lpInfo);
        return ifcover_decode_image_dib(raw, len, max_size, hint_name, pHBInfo, pHBm);
    }

    /* Raw BITMAPINFOHEADER (biSize == 40, or OS/2 / v4 / v5) */
    if (len >= 40) {
        uint32_t biSize = rd_le32(raw);
        if (biSize >= 40 && biSize <= 124 && biSize <= len) {
            uint16_t bpp = rd_le16(raw + 14);
            uint32_t comp = rd_le32(raw + 16);
            uint32_t clr_used = rd_le32(raw + 32);
            uint32_t pal_entries = 0;
            uint32_t off_bits;
            uint8_t *bmp;
            int ret;

            if (clr_used > 0 && clr_used <= 256)
                pal_entries = clr_used;
            else if (bpp <= 8 && bpp > 0)
                pal_entries = 1u << bpp;

            off_bits = 14u + biSize + pal_entries * 4u;
            if (comp == BI_BITFIELDS && biSize == 40)
                off_bits += 12u;

            bmp = (uint8_t *)malloc(14 + len);
            if (!bmp) return SPI_NO_MEMORY;
            bmp[0] = 'B';
            bmp[1] = 'M';
            wr_le32(bmp + 2, (uint32_t)(14 + len));
            wr_le16(bmp + 6, 0);
            wr_le16(bmp + 8, 0);
            wr_le32(bmp + 10, off_bits);
            memcpy(bmp + 14, raw, len);

            if (want_info_only)
                ret = ifcover_decode_image_info(bmp, 14 + len, L"preview.bmp", lpInfo);
            else
                ret = ifcover_decode_image_dib(bmp, 14 + len, max_size, L"preview.bmp", pHBInfo, pHBm);
            free(bmp);
            return ret;
        }
    }

    if (want_info_only)
        return ifcover_decode_image_info(raw, len, hint_name, lpInfo);
    return ifcover_decode_image_dib(raw, len, max_size, hint_name, pHBInfo, pHBm);
}

/* =========================================================================
 * DWG Embedded Preview Handler (AutoCAD R13 - R2025+: AC1012 .. AC1032)
 * ========================================================================= */

static const uint8_t DWG_PREVIEW_SENTINEL[16] = {
    0x1F, 0x25, 0x6D, 0x07, 0xD4, 0x36, 0x28, 0x28,
    0x9D, 0x57, 0xCA, 0x3F, 0x9D, 0x44, 0x10, 0x2B
};

int ifcover_is_dwg_magic(const uint8_t *buf, size_t len)
{
    if (!buf || len < 20) return 0;
    return (buf[0] == 'A' && buf[1] == 'C' && buf[2] == '1' && buf[3] == '0' &&
            buf[4] >= '0' && buf[4] <= '9' && buf[5] >= '0' && buf[5] <= '9');
}

static int find_dwg_preview_offset(CadReader *r, uint64_t *out_off)
{
    uint8_t hdr[32];
    uint8_t sent[16];
    uint32_t seeker32;

    if (!cad_read_at(r, 0, hdr, sizeof(hdr)) || !ifcover_is_dwg_magic(hdr, sizeof(hdr)))
        return 0;

    /* Standard DWG header offset 13: 32-bit LE image_seeker */
    seeker32 = rd_le32(hdr + 13);
    if (seeker32 >= 24 && (uint64_t)seeker32 + 21ULL <= r->length) {
        if (cad_read_at(r, seeker32, sent, 16) &&
            memcmp(sent, DWG_PREVIEW_SENTINEL, 16) == 0) {
            *out_off = seeker32;
            return 1;
        }
    }

    /* Fallback: scan first 256 KB for the exact 16-byte preview sentinel */
    {
        size_t scan_len = (r->length < 262144ULL) ? (size_t)r->length : 262144;
        uint8_t *buf = (uint8_t *)malloc(scan_len);
        if (buf) {
            if (cad_read_at(r, 0, buf, scan_len)) {
                size_t i;
                for (i = 20; i + 21 <= scan_len; i++) {
                    if (buf[i] == 0x1F && memcmp(buf + i, DWG_PREVIEW_SENTINEL, 16) == 0) {
                        *out_off = i;
                        free(buf);
                        return 1;
                    }
                }
            }
            free(buf);
        }
    }

    return 0;
}

static int process_dwg(
    const IfCoverInput *in,
    int want_info_only,
    int is_preview,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    CadReader r;
    uint64_t prev_off = 0;
    uint8_t meta[5];
    uint8_t num_imgs;
    uint8_t recs[16 * 9];
    int max_size = 0;
    int pass, i;
    int ret = SPI_NOT_SUPPORT;
    static const uint8_t prio_codes[3] = { 6 /* PNG */, 2 /* BMP DIB */, 3 /* WMF */ };

    ifcover_get_config(&cfg);
    if (!want_info_only && is_preview)
        max_size = cfg.max_preview_size;

    if (!cad_reader_open(in, &r))
        return SPI_FILE_READ_ERROR;

    if (!find_dwg_preview_offset(&r, &prev_off)) {
        cad_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    if (!cad_read_at(&r, prev_off + 16, meta, 5)) {
        cad_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    num_imgs = meta[4];
    if (num_imgs == 0 || num_imgs > 16) {
        cad_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    if (!cad_read_at(&r, prev_off + 21, recs, (size_t)num_imgs * 9)) {
        cad_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    /* Try PNG (code 6) -> BMP DIB (code 2) -> WMF (code 3) */
    for (pass = 0; pass < 3; pass++) {
        uint8_t want_code = prio_codes[pass];
        for (i = 0; i < (int)num_imgs; i++) {
            uint8_t code = recs[i * 9];
            uint32_t img_off = rd_le32(recs + i * 9 + 1);
            uint32_t img_sz  = rd_le32(recs + i * 9 + 5);
            const wchar_t *hint = (code == 6) ? L"preview.png" :
                                  (code == 2) ? L"preview.bmp" : L"preview.wmf";
            uint8_t *buf;

            if (code != want_code) continue;
            if (img_sz < 16 || img_sz > (32u * 1024u * 1024u)) continue;
            if ((uint64_t)img_off + (uint64_t)img_sz > r.length) continue;

            buf = (uint8_t *)malloc(img_sz);
            if (!buf) {
                cad_reader_close(&r);
                return SPI_NO_MEMORY;
            }
            if (cad_read_at(&r, img_off, buf, img_sz)) {
                ret = decode_raw_dib_or_image(
                    buf, img_sz, want_info_only, max_size, hint, lpInfo, pHBInfo, pHBm);
                if (ret == SPI_ALL_RIGHT) {
                    free(buf);
                    cad_reader_close(&r);
                    return SPI_ALL_RIGHT;
                }
            }
            free(buf);
        }
    }

    cad_reader_close(&r);
    return ret;
}

int ifcover_dwg_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    return process_dwg(in, 1, 0, lpInfo, NULL, NULL);
}

int ifcover_dwg_render(const IfCoverInput *in, int is_preview, HLOCAL *pHBInfo, HLOCAL *pHBm)
{
    return process_dwg(in, 0, is_preview, NULL, pHBInfo, pHBm);
}

/* =========================================================================
 * DXF Handler (Embedded THUMBNAILIMAGE + Pure-C 2D Vector Renderer)
 * ========================================================================= */

#define DXF_MAX_FILE_SIZE (64ULL * 1024ULL * 1024ULL)
#define DXF_MAX_SEGMENTS  250000
#define DXF_MAX_BLOCKS    512

int ifcover_is_dxf_magic(const uint8_t *buf, size_t len)
{
    size_t i = 0, limit;
    int saw_section = 0;

    if (!buf || len < 16) return 0;
    /* Reject Binary DXF (unsupported by ASCII parser) */
    if (len >= 18 && memcmp(buf, "AutoCAD Binary DXF", 18) == 0)
        return 0;

    /* Skip UTF-8 BOM and leading whitespace */
    if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF)
        i = 3;
    while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n'))
        i++;
    if (i >= len) return 0;

    /* First non-empty line in ASCII DXF must be group code 0 or 999 */
    if (!((buf[i] == '0' && (i + 1 < len && (buf[i + 1] == '\r' || buf[i + 1] == '\n' || buf[i + 1] == ' '))) ||
          (i + 3 < len && memcmp(buf + i, "999", 3) == 0))) {
        return 0;
    }

    limit = (len < 2048) ? len : 2048;
    for (; i + 7 <= limit; i++) {
        if (memcmp(buf + i, "SECTION", 7) == 0) {
            saw_section = 1;
            break;
        }
    }
    return saw_section;
}

typedef struct DxfSeg {
    double x1, y1, x2, y2;
    int    aci; /* AutoCAD color index */
} DxfSeg;

typedef struct DxfSegList {
    DxfSeg *items;
    size_t  count;
    size_t  cap;
} DxfSegList;

static void seglist_add(DxfSegList *sl, double x1, double y1, double x2, double y2, int aci)
{
    if (!isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2))
        return;
    if (fabs(x1) > 1e12 || fabs(y1) > 1e12 || fabs(x2) > 1e12 || fabs(y2) > 1e12)
        return;
    if (sl->count >= DXF_MAX_SEGMENTS)
        return;
    if (sl->count >= sl->cap) {
        size_t nc = sl->cap ? sl->cap * 2 : 1024;
        if (nc > DXF_MAX_SEGMENTS) nc = DXF_MAX_SEGMENTS;
        DxfSeg *ni = (DxfSeg *)realloc(sl->items, nc * sizeof(DxfSeg));
        if (!ni) return;
        sl->items = ni;
        sl->cap = nc;
    }
    sl->items[sl->count].x1 = x1;
    sl->items[sl->count].y1 = y1;
    sl->items[sl->count].x2 = x2;
    sl->items[sl->count].y2 = y2;
    sl->items[sl->count].aci = aci;
    sl->count++;
}

static void add_arc_segs(DxfSegList *sl, double cx, double cy, double r, double a0_deg, double a1_deg, int aci)
{
    double a0, a1, sweep;
    int steps, i;
    if (r <= 0.0 || !isfinite(r)) return;
    a0 = a0_deg * M_PI / 180.0;
    a1 = a1_deg * M_PI / 180.0;
    sweep = a1 - a0;
    while (sweep <= 0.0) sweep += 2.0 * M_PI;
    if (sweep > 2.0 * M_PI) sweep = 2.0 * M_PI;
    steps = (int)(sweep / (2.0 * M_PI) * 48.0 + 0.5);
    if (steps < 4) steps = 4;
    if (steps > 64) steps = 64;
    {
        double px = cx + r * cos(a0);
        double py = cy + r * sin(a0);
        for (i = 1; i <= steps; i++) {
            double ang = a0 + sweep * (double)i / (double)steps;
            double nx = cx + r * cos(ang);
            double ny = cy + r * sin(ang);
            seglist_add(sl, px, py, nx, ny, aci);
            px = nx; py = ny;
        }
    }
}

static void add_bulge_seg(DxfSegList *sl, double x1, double y1, double x2, double y2, double bulge, int aci)
{
    double dx = x2 - x1, dy = y2 - y1;
    double chord = sqrt(dx * dx + dy * dy);
    if (fabs(bulge) < 1e-6 || chord < 1e-9) {
        seglist_add(sl, x1, y1, x2, y2, aci);
        return;
    }
    {
        double theta = 4.0 * atan(bulge);
        double half_t = theta * 0.5;
        double sin_h = sin(half_t);
        double r = fabs(chord / (2.0 * sin_h));
        double cot_h = cos(half_t) / sin_h;
        double cx = 0.5 * (x1 + x2) - 0.5 * dy * cot_h;
        double cy = 0.5 * (y1 + y2) + 0.5 * dx * cot_h;
        double a0 = atan2(y1 - cy, x1 - cx);
        int steps = (int)(fabs(theta) / (2.0 * M_PI) * 32.0 + 0.5);
        int i;
        double px = x1, py = y1;
        if (steps < 4) steps = 4;
        if (steps > 32) steps = 32;
        for (i = 1; i <= steps; i++) {
            double ang = a0 + theta * (double)i / (double)steps;
            double nx = (i == steps) ? x2 : (cx + r * cos(ang));
            double ny = (i == steps) ? y2 : (cy + r * sin(ang));
            seglist_add(sl, px, py, nx, ny, aci);
            px = nx; py = ny;
        }
    }
}

static void add_ellipse_segs(
    DxfSegList *sl, double cx, double cy, double mx, double my, double ratio,
    double p0, double p1, int aci)
{
    double a_len = sqrt(mx * mx + my * my);
    double rot, bx, by, sweep;
    int steps, i;
    if (a_len < 1e-9 || ratio <= 0.0) return;
    rot = atan2(my, mx);
    bx = -sin(rot) * a_len * ratio;
    by =  cos(rot) * a_len * ratio;
    sweep = p1 - p0;
    while (sweep <= 0.0) sweep += 2.0 * M_PI;
    if (sweep > 2.0 * M_PI + 1e-6) sweep = 2.0 * M_PI;
    steps = (int)(sweep / (2.0 * M_PI) * 48.0 + 0.5);
    if (steps < 8) steps = 8;
    if (steps > 64) steps = 64;
    {
        double px = cx + cos(p0) * mx + sin(p0) * bx;
        double py = cy + cos(p0) * my + sin(p0) * by;
        for (i = 1; i <= steps; i++) {
            double t = p0 + sweep * (double)i / (double)steps;
            double nx = cx + cos(t) * mx + sin(t) * bx;
            double ny = cy + cos(t) * my + sin(t) * by;
            seglist_add(sl, px, py, nx, ny, aci);
            px = nx; py = ny;
        }
    }
}

typedef struct DxfBlock {
    char       name[64];
    double     bx, by;
    DxfSegList segs;
} DxfBlock;

typedef struct DxfLineReader {
    const char *p;
    const char *end;
} DxfLineReader;

static int dxf_next_pair(DxfLineReader *lr, int *out_code, char *val, size_t val_cap)
{
    const char *s, *e;
    char code_buf[32];
    size_t clen, vlen;

    /* Read code line */
    if (lr->p >= lr->end) return 0;
    s = lr->p;
    e = (const char *)memchr(s, '\n', (size_t)(lr->end - s));
    lr->p = e ? (e + 1) : lr->end;
    if (!e) e = lr->end;
    while (e > s && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) e--;
    while (s < e && (*s == ' ' || *s == '\t')) s++;
    clen = (size_t)(e - s);
    if (clen == 0 || clen >= sizeof(code_buf)) return 0;
    memcpy(code_buf, s, clen);
    code_buf[clen] = '\0';
    *out_code = atoi(code_buf);

    /* Read value line */
    if (lr->p >= lr->end) {
        val[0] = '\0';
        return 1;
    }
    s = lr->p;
    e = (const char *)memchr(s, '\n', (size_t)(lr->end - s));
    lr->p = e ? (e + 1) : lr->end;
    if (!e) e = lr->end;
    while (e > s && (e[-1] == '\r')) e--;
    while (s < e && (*s == ' ' || *s == '\t')) s++;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    vlen = (size_t)(e - s);
    if (vlen >= val_cap) vlen = val_cap - 1;
    memcpy(val, s, vlen);
    val[vlen] = '\0';
    return 1;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

typedef struct DxfPt {
    double x, y, bulge;
} DxfPt;

typedef struct DxfEntityState {
    char   type[32];
    int    aci;
    int    flags;
    double x1, y1, x2, y2, x3, y3, x4, y4;
    double radius, a0, a1, ratio, p0, p1;
    double sx, sy, rot;
    char   block_name[64];
    int    has_p3, has_p4, in_polyline, in_vertex;
    DxfPt *pts;
    size_t npts, cap_pts;
} DxfEntityState;

static void ent_reset(DxfEntityState *e, const char *type_name)
{
    DxfPt *saved_pts = e->pts;
    size_t saved_cap = e->cap_pts;
    memset(e, 0, sizeof(*e));
    e->pts = saved_pts;
    e->cap_pts = saved_cap;
    e->aci = 7;
    e->sx = 1.0;
    e->sy = 1.0;
    e->p1 = 2.0 * M_PI;
    if (type_name) {
        size_t n = strlen(type_name);
        if (n >= sizeof(e->type)) n = sizeof(e->type) - 1;
        memcpy(e->type, type_name, n);
        e->type[n] = '\0';
    }
}

static void ent_push_pt(DxfEntityState *e, double x, double y, double bulge)
{
    if (e->npts >= 16384) return;
    if (e->npts >= e->cap_pts) {
        size_t nc = e->cap_pts ? e->cap_pts * 2 : 64;
        DxfPt *np = (DxfPt *)realloc(e->pts, nc * sizeof(DxfPt));
        if (!np) return;
        e->pts = np;
        e->cap_pts = nc;
    }
    e->pts[e->npts].x = x;
    e->pts[e->npts].y = y;
    e->pts[e->npts].bulge = bulge;
    e->npts++;
}

static void ent_flush(
    DxfEntityState *e,
    DxfSegList *dst,
    const DxfBlock *blocks,
    int nblocks)
{
    if (!e->type[0] || !dst) return;

    if (strcmp(e->type, "LINE") == 0) {
        seglist_add(dst, e->x1, e->y1, e->x2, e->y2, e->aci);
    } else if (strcmp(e->type, "CIRCLE") == 0) {
        add_arc_segs(dst, e->x1, e->y1, e->radius, 0.0, 360.0, e->aci);
    } else if (strcmp(e->type, "ARC") == 0) {
        add_arc_segs(dst, e->x1, e->y1, e->radius, e->a0, e->a1, e->aci);
    } else if (strcmp(e->type, "ELLIPSE") == 0) {
        add_ellipse_segs(dst, e->x1, e->y1, e->x2, e->y2, e->ratio, e->p0, e->p1, e->aci);
    } else if (strcmp(e->type, "LWPOLYLINE") == 0 || strcmp(e->type, "POLYLINE") == 0 ||
               strcmp(e->type, "SPLINE") == 0) {
        size_t i;
        if (e->npts >= 2) {
            for (i = 0; i + 1 < e->npts; i++) {
                add_bulge_seg(dst,
                    e->pts[i].x, e->pts[i].y,
                    e->pts[i + 1].x, e->pts[i + 1].y,
                    e->pts[i].bulge, e->aci);
            }
            if ((e->flags & 1) && e->npts >= 3) {
                add_bulge_seg(dst,
                    e->pts[e->npts - 1].x, e->pts[e->npts - 1].y,
                    e->pts[0].x, e->pts[0].y,
                    e->pts[e->npts - 1].bulge, e->aci);
            }
        }
    } else if (strcmp(e->type, "SOLID") == 0 || strcmp(e->type, "3DFACE") == 0) {
        seglist_add(dst, e->x1, e->y1, e->x2, e->y2, e->aci);
        if (e->has_p3) {
            seglist_add(dst, e->x2, e->y2, e->x3, e->y3, e->aci);
            if (e->has_p4) {
                seglist_add(dst, e->x3, e->y3, e->x4, e->y4, e->aci);
                seglist_add(dst, e->x4, e->y4, e->x1, e->y1, e->aci);
            } else {
                seglist_add(dst, e->x3, e->y3, e->x1, e->y1, e->aci);
            }
        }
    } else if (strcmp(e->type, "INSERT") == 0 && blocks && nblocks > 0 && e->block_name[0]) {
        int bi;
        for (bi = 0; bi < nblocks; bi++) {
            if (_stricmp(blocks[bi].name, e->block_name) == 0) {
                double rad = e->rot * M_PI / 180.0;
                double cs = cos(rad), sn = sin(rad);
                size_t si;
                for (si = 0; si < blocks[bi].segs.count; si++) {
                    const DxfSeg *s = &blocks[bi].segs.items[si];
                    double lx1 = (s->x1 - blocks[bi].bx) * e->sx;
                    double ly1 = (s->y1 - blocks[bi].by) * e->sy;
                    double lx2 = (s->x2 - blocks[bi].bx) * e->sx;
                    double ly2 = (s->y2 - blocks[bi].by) * e->sy;
                    double gx1 = e->x1 + lx1 * cs - ly1 * sn;
                    double gy1 = e->y1 + lx1 * sn + ly1 * cs;
                    double gx2 = e->x1 + lx2 * cs - ly2 * sn;
                    double gy2 = e->y1 + lx2 * sn + ly2 * cs;
                    int aci = (s->aci == 0) ? e->aci : s->aci;
                    seglist_add(dst, gx1, gy1, gx2, gy2, aci);
                }
                break;
            }
        }
    }

    e->type[0] = '\0';
    e->npts = 0;
}

/* High-contrast AutoCAD ACI color palette on white background */
static void aci_to_bgr(int aci, uint8_t *b, uint8_t *g, uint8_t *r)
{
    switch (aci) {
    case 1:  *r = 210; *g = 30;  *b = 30;  return; /* Red */
    case 2:  *r = 190; *g = 135; *b = 0;   return; /* Amber/Yellow (legible on white) */
    case 3:  *r = 20;  *g = 150; *b = 45;  return; /* Green */
    case 4:  *r = 0;   *g = 140; *b = 165; return; /* Cyan */
    case 5:  *r = 25;  *g = 75;  *b = 200; return; /* Blue */
    case 6:  *r = 180; *g = 30;  *b = 165; return; /* Magenta */
    case 8:  *r = 110; *g = 110; *b = 110; return; /* Dark gray */
    case 9:  *r = 145; *g = 145; *b = 145; return; /* Light gray */
    default: *r = 32;  *g = 36;  *b = 42;  return; /* Near-black ink */
    }
}

static void draw_line_bgr(
    uint8_t *buf, int w, int h, int stride,
    int x0, int y0, int x1, int y1,
    uint8_t b, uint8_t g, uint8_t r, int thick)
{
    int dx = abs(x1 - x0), sx = (x0 < x1) ? 1 : -1;
    int dy = -abs(y1 - y0), sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        if (x0 >= 0 && x0 < w && y0 >= 0 && y0 < h) {
            uint8_t *p = buf + (size_t)y0 * (size_t)stride + (size_t)x0 * 3;
            p[0] = b; p[1] = g; p[2] = r;
            if (thick && x0 + 1 < w) {
                p[3] = b; p[4] = g; p[5] = r;
            }
            if (thick && y0 + 1 < h) {
                uint8_t *p2 = buf + (size_t)(y0 + 1) * (size_t)stride + (size_t)x0 * 3;
                p2[0] = b; p2[1] = g; p2[2] = r;
            }
        }
        if (x0 == x1 && y0 == y1) break;
        {
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }
}

static int render_dxf_segments(
    const DxfSegList *sl,
    int want_info_only,
    int is_preview,
    const IfCoverConfig *cfg,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    double minx, maxx, miny, maxy, dx, dy;
    int max_px, w, h, stride, margin, thick;
    double scale, ox, oy;
    uint8_t *buf;
    size_t i;
    int ret;

    if (!sl || sl->count == 0)
        return SPI_NOT_SUPPORT;

    minx = maxx = sl->items[0].x1;
    miny = maxy = sl->items[0].y1;
    for (i = 0; i < sl->count; i++) {
        const DxfSeg *s = &sl->items[i];
        if (s->x1 < minx) minx = s->x1;
        if (s->x1 > maxx) maxx = s->x1;
        if (s->x2 < minx) minx = s->x2;
        if (s->x2 > maxx) maxx = s->x2;
        if (s->y1 < miny) miny = s->y1;
        if (s->y1 > maxy) maxy = s->y1;
        if (s->y2 < miny) miny = s->y2;
        if (s->y2 > maxy) maxy = s->y2;
    }

    dx = maxx - minx;
    dy = maxy - miny;
    if (dx < 1e-9 && dy < 1e-9)
        return SPI_NOT_SUPPORT;
    if (dx < 1e-9) dx = dy;
    if (dy < 1e-9) dy = dx;

    max_px = is_preview
                 ? ((cfg->max_preview_size > 0) ? cfg->max_preview_size : 512)
                 : ((cfg->max_picture_size < 1280) ? cfg->max_picture_size : 1280);
    if (max_px < 128) max_px = 128;

    {
        double aspect = dx / dy;
        if (aspect > 3.0) aspect = 3.0;
        if (aspect < (1.0 / 3.0)) aspect = 1.0 / 3.0;
        if (aspect >= 1.0) {
            w = max_px;
            h = (int)(max_px / aspect + 0.5);
        } else {
            h = max_px;
            w = (int)(max_px * aspect + 0.5);
        }
        if (w < 64) w = 64;
        if (h < 64) h = 64;
    }

    if (want_info_only) {
        memset(lpInfo, 0, sizeof(*lpInfo));
        lpInfo->width = w;
        lpInfo->height = h;
        lpInfo->colorDepth = 24;
        return SPI_ALL_RIGHT;
    }

    stride = (w * 3 + 3) & ~3;
    buf = (uint8_t *)malloc((size_t)stride * (size_t)h);
    if (!buf) return SPI_NO_MEMORY;
    memset(buf, 0xFF, (size_t)stride * (size_t)h); /* White paper background */

    margin = (w < h ? w : h) / 16;
    if (margin < 8) margin = 8;
    {
        double sx = (double)(w - margin * 2) / dx;
        double sy = (double)(h - margin * 2) / dy;
        scale = (sx < sy) ? sx : sy;
        ox = margin + ((w - margin * 2) - dx * scale) * 0.5;
        oy = margin + ((h - margin * 2) - dy * scale) * 0.5;
    }
    thick = (max_px >= 900) ? 1 : 0;

    for (i = 0; i < sl->count; i++) {
        const DxfSeg *s = &sl->items[i];
        int px1 = (int)(ox + (s->x1 - minx) * scale + 0.5);
        int py1 = (int)((h - 1) - (oy + (s->y1 - miny) * scale) + 0.5);
        int px2 = (int)(ox + (s->x2 - minx) * scale + 0.5);
        int py2 = (int)((h - 1) - (oy + (s->y2 - miny) * scale) + 0.5);
        uint8_t b, g, r;
        aci_to_bgr(s->aci, &b, &g, &r);
        draw_line_bgr(buf, w, h, stride, px1, py1, px2, py2, b, g, r, thick);
    }

    ret = ifcover_dib_from_bgr24_topdown(buf, w, h, stride, pHBInfo, pHBm);
    free(buf);
    return ret;
}

static int process_dxf(
    const IfCoverInput *in,
    int want_info_only,
    int is_preview,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    CadReader r;
    uint8_t *file_buf = NULL;
    size_t file_len = 0;
    int max_size = 0;
    DxfLineReader lr;
    int code = 0;
    char val[512];
    enum { SEC_NONE, SEC_THUMB, SEC_BLOCKS, SEC_ENTITIES } sec = SEC_NONE;

    uint8_t *thumb_buf = NULL;
    size_t thumb_len = 0, thumb_cap = 0;

    DxfBlock *blocks = NULL;
    int nblocks = 0, in_block = 0;
    DxfSegList ents;
    DxfEntityState est;
    int lw_have_x = 0;
    double lw_x = 0.0, lw_y = 0.0;
    int ret = SPI_NOT_SUPPORT;

    ifcover_get_config(&cfg);
    if (!want_info_only && is_preview)
        max_size = cfg.max_preview_size;

    if (!cad_reader_open(in, &r))
        return SPI_FILE_READ_ERROR;
    if (r.length < 16 || r.length > DXF_MAX_FILE_SIZE) {
        cad_reader_close(&r);
        return SPI_NOT_SUPPORT;
    }

    file_len = (size_t)r.length;
    file_buf = (uint8_t *)malloc(file_len);
    if (!file_buf) {
        cad_reader_close(&r);
        return SPI_NO_MEMORY;
    }
    if (!cad_read_at(&r, 0, file_buf, file_len)) {
        free(file_buf);
        cad_reader_close(&r);
        return SPI_FILE_READ_ERROR;
    }
    cad_reader_close(&r);

    memset(&ents, 0, sizeof(ents));
    memset(&est, 0, sizeof(est));
    blocks = (DxfBlock *)calloc(DXF_MAX_BLOCKS, sizeof(DxfBlock));

    lr.p = (const char *)file_buf;
    lr.end = (const char *)file_buf + file_len;
    if (file_len >= 3 && file_buf[0] == 0xEF && file_buf[1] == 0xBB && file_buf[2] == 0xBF)
        lr.p += 3;

    while (dxf_next_pair(&lr, &code, val, sizeof(val))) {
        if (code == 0 && strcmp(val, "SECTION") == 0) {
            if (dxf_next_pair(&lr, &code, val, sizeof(val)) && code == 2) {
                if (strcmp(val, "THUMBNAILIMAGE") == 0) sec = SEC_THUMB;
                else if (strcmp(val, "BLOCKS") == 0) sec = SEC_BLOCKS;
                else if (strcmp(val, "ENTITIES") == 0) sec = SEC_ENTITIES;
                else sec = SEC_NONE;
            }
            continue;
        }
        if (code == 0 && strcmp(val, "ENDSEC") == 0) {
            if (sec == SEC_ENTITIES)
                ent_flush(&est, &ents, blocks, nblocks);
            else if (sec == SEC_BLOCKS && in_block && nblocks > 0)
                ent_flush(&est, &blocks[nblocks - 1].segs, NULL, 0);
            else if (sec == SEC_THUMB && thumb_buf && thumb_len >= 40) {
                ret = decode_raw_dib_or_image(
                    thumb_buf, thumb_len, want_info_only, max_size,
                    L"thumbnail.bmp", lpInfo, pHBInfo, pHBm);
                if (ret == SPI_ALL_RIGHT)
                    goto cleanup;
            }
            sec = SEC_NONE;
            in_block = 0;
            continue;
        }

        if (sec == SEC_THUMB) {
            if (code == 310) {
                size_t vlen = strlen(val), k;
                for (k = 0; k + 1 < vlen; k += 2) {
                    int h1 = hex_nibble(val[k]);
                    int h2 = hex_nibble(val[k + 1]);
                    if (h1 < 0 || h2 < 0) continue;
                    if (thumb_len >= 16u * 1024u * 1024u) break;
                    if (thumb_len >= thumb_cap) {
                        size_t nc = thumb_cap ? thumb_cap * 2 : 16384;
                        uint8_t *nb = (uint8_t *)realloc(thumb_buf, nc);
                        if (!nb) break;
                        thumb_buf = nb;
                        thumb_cap = nc;
                    }
                    thumb_buf[thumb_len++] = (uint8_t)((h1 << 4) | h2);
                }
            }
            continue;
        }

        if (sec == SEC_BLOCKS && blocks) {
            if (code == 0 && strcmp(val, "BLOCK") == 0) {
                if (nblocks < DXF_MAX_BLOCKS) {
                    memset(&blocks[nblocks], 0, sizeof(DxfBlock));
                    in_block = 1;
                    ent_reset(&est, NULL);
                    nblocks++;
                } else {
                    in_block = 0;
                }
                continue;
            }
            if (code == 0 && strcmp(val, "ENDBLK") == 0) {
                if (in_block && nblocks > 0)
                    ent_flush(&est, &blocks[nblocks - 1].segs, NULL, 0);
                in_block = 0;
                continue;
            }
            if (!in_block) continue;
            if (!est.type[0] && code != 0) {
                if (code == 2) {
                    size_t n = strlen(val);
                    if (n >= sizeof(blocks[nblocks - 1].name)) n = sizeof(blocks[nblocks - 1].name) - 1;
                    memcpy(blocks[nblocks - 1].name, val, n);
                } else if (code == 10) blocks[nblocks - 1].bx = atof(val);
                else if (code == 20) blocks[nblocks - 1].by = atof(val);
                continue;
            }
        }

        if (sec == SEC_ENTITIES || (sec == SEC_BLOCKS && in_block)) {
            DxfSegList *target = (sec == SEC_ENTITIES) ? &ents : &blocks[nblocks - 1].segs;
            if (code == 0) {
                if (est.in_polyline) {
                    if (strcmp(val, "VERTEX") == 0) {
                        if (est.in_vertex)
                            ent_push_pt(&est, est.x1, est.y1, est.ratio);
                        est.in_vertex = 1;
                        est.x1 = est.y1 = est.ratio = 0.0;
                        continue;
                    }
                    if (strcmp(val, "SEQEND") == 0) {
                        if (est.in_vertex)
                            ent_push_pt(&est, est.x1, est.y1, est.ratio);
                        est.in_vertex = 0;
                        est.in_polyline = 0;
                        ent_flush(&est, target, (sec == SEC_ENTITIES) ? blocks : NULL, nblocks);
                        continue;
                    }
                }
                if (lw_have_x && strcmp(est.type, "LWPOLYLINE") == 0) {
                    ent_push_pt(&est, lw_x, lw_y, 0.0);
                    lw_have_x = 0;
                }
                ent_flush(&est, target, (sec == SEC_ENTITIES) ? blocks : NULL, nblocks);
                ent_reset(&est, val);
                lw_have_x = 0;
                if (strcmp(val, "POLYLINE") == 0)
                    est.in_polyline = 1;
                continue;
            }

            if (strcmp(est.type, "LWPOLYLINE") == 0) {
                if (code == 10) {
                    if (lw_have_x) ent_push_pt(&est, lw_x, lw_y, 0.0);
                    lw_x = atof(val); lw_y = 0.0; lw_have_x = 1;
                } else if (code == 20 && lw_have_x) {
                    lw_y = atof(val);
                    ent_push_pt(&est, lw_x, lw_y, 0.0);
                    lw_have_x = 0;
                } else if (code == 42 && est.npts > 0) {
                    est.pts[est.npts - 1].bulge = atof(val);
                } else if (code == 70) {
                    est.flags = atoi(val);
                } else if (code == 62) {
                    est.aci = atoi(val);
                }
                continue;
            }

            if (strcmp(est.type, "SPLINE") == 0) {
                if (code == 10) { lw_x = atof(val); lw_have_x = 1; }
                else if (code == 20 && lw_have_x) { ent_push_pt(&est, lw_x, atof(val), 0.0); lw_have_x = 0; }
                else if (code == 70) est.flags = atoi(val);
                else if (code == 62) est.aci = atoi(val);
                continue;
            }

            if (est.in_polyline && est.in_vertex) {
                if (code == 10) est.x1 = atof(val);
                else if (code == 20) est.y1 = atof(val);
                else if (code == 42) est.ratio = atof(val);
                continue;
            }

            switch (code) {
            case 2:
                {
                    size_t n = strlen(val);
                    if (n >= sizeof(est.block_name)) n = sizeof(est.block_name) - 1;
                    memcpy(est.block_name, val, n);
                    est.block_name[n] = '\0';
                }
                break;
            case 10: est.x1 = atof(val); break;
            case 20: est.y1 = atof(val); break;
            case 11: est.x2 = atof(val); break;
            case 21: est.y2 = atof(val); break;
            case 12: est.x3 = atof(val); est.has_p3 = 1; break;
            case 22: est.y3 = atof(val); est.has_p3 = 1; break;
            case 13: est.x4 = atof(val); est.has_p4 = 1; break;
            case 23: est.y4 = atof(val); est.has_p4 = 1; break;
            case 40: est.radius = atof(val); est.ratio = est.radius; break;
            case 41: est.sx = atof(val); est.p0 = est.sx; break;
            case 42: est.sy = atof(val); est.p1 = est.sy; break;
            case 50: est.a0 = atof(val); est.rot = est.a0; break;
            case 51: est.a1 = atof(val); break;
            case 62: est.aci = atoi(val); break;
            case 70: est.flags = atoi(val); break;
            default: break;
            }
        }
    }

    if (ents.count > 0) {
        ret = render_dxf_segments(&ents, want_info_only, is_preview, &cfg, lpInfo, pHBInfo, pHBm);
    }

cleanup:
    free(thumb_buf);
    free(est.pts);
    free(ents.items);
    if (blocks) {
        int i;
        for (i = 0; i < nblocks; i++)
            free(blocks[i].segs.items);
        free(blocks);
    }
    free(file_buf);
    return ret;
}

int ifcover_dxf_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    return process_dxf(in, 1, 0, lpInfo, NULL, NULL);
}

int ifcover_dxf_render(const IfCoverInput *in, int is_preview, HLOCAL *pHBInfo, HLOCAL *pHBm)
{
    return process_dxf(in, 0, is_preview, NULL, pHBInfo, pHBm);
}
