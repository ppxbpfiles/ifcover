#include "badge.h"
#include <string.h>

/* Compact 5x7 uppercase alphanumeric bitmap font (bits 4..0 = left..right per row) */
typedef struct Glyph5x7 {
    char ch;
    uint8_t rows[7];
} Glyph5x7;

static const Glyph5x7 g_font[] = {
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } },
    { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } },
    { '3', { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } },
    { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x0E, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E } },
    { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
    { '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } },
    { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'D', { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C } },
    { 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } },
    { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } },
    { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { 'J', { 0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C } },
    { 'K', { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } },
    { 'N', { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 } },
    { 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'Q', { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D } },
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
    { 'W', { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 } },
    { 'X', { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 } },
    { 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } },
    { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } }
};

static const uint8_t *find_glyph(char c)
{
    size_t i;
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (i = 0; i < sizeof(g_font) / sizeof(g_font[0]); i++) {
        if (g_font[i].ch == c)
            return g_font[i].rows;
    }
    return NULL;
}

static void pick_badge_color(const char *label, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (_stricmp(label, "PDF") == 0)                                     { *r = 198; *g = 40;  *b = 40;  return; }
    if (_stricmp(label, "EPUB") == 0)                                    { *r = 0;   *g = 121; *b = 107; return; }
    if (_stricmp(label, "AZW3") == 0 || _stricmp(label, "MOBI") == 0 ||
        _stricmp(label, "AZW") == 0  || _stricmp(label, "PRC") == 0)     { *r = 216; *g = 108; *b = 0;   return; }
    if (_stricmp(label, "FB2") == 0)                                     { *r = 106; *g = 27;  *b = 154; return; }
    if (_stricmp(label, "DWG") == 0)                                     { *r = 0;   *g = 119; *b = 182; return; }
    if (_stricmp(label, "DXF") == 0)                                     { *r = 0;   *g = 131; *b = 143; return; }
    if (_stricmp(label, "DOCX") == 0 || _stricmp(label, "ODT") == 0)     { *r = 25;  *g = 85;  *b = 165; return; }
    if (_stricmp(label, "XLSX") == 0 || _stricmp(label, "ODS") == 0)     { *r = 33;  *g = 115; *b = 70;  return; }
    if (_stricmp(label, "PPTX") == 0 || _stricmp(label, "ODP") == 0)     { *r = 210; *g = 71;  *b = 38;  return; }
    if (_stricmp(label, "ZIP") == 0 || _stricmp(label, "CBZ") == 0)      { *r = 21;  *g = 101; *b = 192; return; }
    if (_stricmp(label, "RAR") == 0 || _stricmp(label, "CBR") == 0)      { *r = 173; *g = 20;  *b = 87;  return; }
    if (_stricmp(label, "7Z") == 0  || _stricmp(label, "CB7") == 0)      { *r = 55;  *g = 71;  *b = 79;  return; }
    if (_stricmp(label, "CBT") == 0 || _stricmp(label, "TAR") == 0)      { *r = 109; *g = 76;  *b = 65;  return; }
    if (_stricmp(label, "LZH") == 0 || _stricmp(label, "LHA") == 0)      { *r = 85;  *g = 139; *b = 47;  return; }
    if (_stricmp(label, "DNG") == 0 || _stricmp(label, "CR2") == 0 ||
        _stricmp(label, "CR3") == 0 || _stricmp(label, "CRW") == 0 ||
        _stricmp(label, "NEF") == 0 || _stricmp(label, "NRW") == 0 ||
        _stricmp(label, "ARW") == 0 || _stricmp(label, "SR2") == 0 ||
        _stricmp(label, "SRF") == 0 || _stricmp(label, "ORF") == 0 ||
        _stricmp(label, "RW2") == 0 || _stricmp(label, "RAF") == 0 ||
        _stricmp(label, "PEF") == 0 || _stricmp(label, "RWL") == 0 ||
        _stricmp(label, "SRW") == 0 || _stricmp(label, "X3F") == 0 ||
        _stricmp(label, "MRW") == 0 || _stricmp(label, "MDC") == 0 ||
        _stricmp(label, "DCR") == 0 || _stricmp(label, "K25") == 0 ||
        _stricmp(label, "KDC") == 0 || _stricmp(label, "ERF") == 0 ||
        _stricmp(label, "IIQ") == 0 || _stricmp(label, "3FR") == 0 ||
        _stricmp(label, "FFF") == 0 || _stricmp(label, "MEF") == 0 ||
        _stricmp(label, "MOS") == 0 || _stricmp(label, "RMF") == 0 ||
        _stricmp(label, "STI") == 0 || _stricmp(label, "RAW") == 0)      { *r = 63;  *g = 81;  *b = 181; return; }
    if (_stricmp(label, "MP3") == 0 || _stricmp(label, "FLAC") == 0 ||
        _stricmp(label, "M4A") == 0 || _stricmp(label, "M4B") == 0 ||
        _stricmp(label, "OGG") == 0 || _stricmp(label, "OPUS") == 0 ||
        _stricmp(label, "WMA") == 0 || _stricmp(label, "WAV") == 0 ||
        _stricmp(label, "AIF") == 0 || _stricmp(label, "AIFF") == 0 ||
        _stricmp(label, "AUDIO") == 0)                                   { *r = 46;  *g = 125; *b = 50;  return; }
    *r = 66; *g = 66; *b = 66;
}

static void blend_pixel(
    uint8_t *bits, int w, int h, int bpp, int stride, int top_down,
    int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t alpha)
{
    int row;
    uint8_t *px;
    if (x < 0 || x >= w || y < 0 || y >= h) return;
    row = top_down ? y : (h - 1 - y);
    px = bits + (size_t)row * (size_t)stride + (size_t)x * (size_t)(bpp / 8);
    if (alpha == 255) {
        px[0] = b; px[1] = g; px[2] = r;
    } else {
        uint32_t inv = 255u - (uint32_t)alpha;
        px[0] = (uint8_t)((b * alpha + px[0] * inv + 127u) / 255u);
        px[1] = (uint8_t)((g * alpha + px[1] * inv + 127u) / 255u);
        px[2] = (uint8_t)((r * alpha + px[2] * inv + 127u) / 255u);
    }
}

void ifcover_draw_format_badge(HLOCAL hInfo, HLOCAL hBm, const char *label)
{
    BITMAPINFO *bmi;
    uint8_t *bits;
    int w, h, bpp, top_down, stride;
    int len, scale, char_w, char_h, pad_x, pad_y, margin;
    int bw, bh, bx, by;
    uint8_t bg_r, bg_g, bg_b;
    int x, y, i;

    if (!hInfo || !hBm || !label || !label[0])
        return;

    bmi = (BITMAPINFO *)LocalLock(hInfo);
    bits = (uint8_t *)LocalLock(hBm);
    if (!bmi || !bits) {
        if (bmi) LocalUnlock(hInfo);
        if (bits) LocalUnlock(hBm);
        return;
    }

    w = bmi->bmiHeader.biWidth;
    h = bmi->bmiHeader.biHeight;
    top_down = (h < 0);
    if (h < 0) h = -h;
    bpp = bmi->bmiHeader.biBitCount;

    if (bmi->bmiHeader.biCompression != BI_RGB ||
        (bpp != 24 && bpp != 32) || w < 48 || h < 32) {
        LocalUnlock(hInfo);
        LocalUnlock(hBm);
        return;
    }

    stride = ((w * (bpp / 8)) + 3) & ~3;
    len = (int)strlen(label);
    if (len > 6) len = 6;

    /* Scale badge proportionally to image dimensions (no small hard cap) */
    {
        int min_dim = (w < h) ? w : h;
        scale = min_dim / 64;
        if (scale < 1) scale = 1;
        while (scale > 1) {
            int test_bw = len * (5 * scale) + (len - 1) * scale + (4 * scale) * 2;
            int test_bh = (7 * scale) + (3 * scale) * 2;
            int test_m  = 4 * scale;
            if (test_bw + test_m * 2 <= (w * 55) / 100 && test_bh + test_m * 2 <= (h * 28) / 100)
                break;
            scale--;
        }
    }

    char_w = 5 * scale;
    char_h = 7 * scale;
    pad_x = 4 * scale;
    pad_y = 3 * scale;
    margin = 4 * scale;

    bw = len * char_w + (len - 1) * scale + pad_x * 2;
    bh = char_h + pad_y * 2;

    if (bw + margin * 2 > w || bh + margin * 2 > h) {
        LocalUnlock(hInfo);
        LocalUnlock(hBm);
        return;
    }

    bx = w - bw - margin;
    by = h - bh - margin;
    pick_badge_color(label, &bg_r, &bg_g, &bg_b);

    /* Draw semi-opaque rounded-corner badge pill with subtle dark edge for contrast */
    for (y = 0; y < bh; y++) {
        for (x = 0; x < bw; x++) {
            int is_edge = (x == 0 || x == bw - 1 || y == 0 || y == bh - 1);
            if ((x == 0 || x == bw - 1) && (y == 0 || y == bh - 1))
                continue;
            if (is_edge)
                blend_pixel(bits, w, h, bpp, stride, top_down, bx + x, by + y, 20, 20, 20, 200);
            else
                blend_pixel(bits, w, h, bpp, stride, top_down, bx + x, by + y, bg_r, bg_g, bg_b, 232);
        }
    }

    /* Draw crisp white text */
    for (i = 0; i < len; i++) {
        const uint8_t *rows = find_glyph(label[i]);
        int gx = bx + pad_x + i * (char_w + scale);
        int gy = by + pad_y;
        int ry, rx, sy, sx;
        if (!rows) continue;
        for (ry = 0; ry < 7; ry++) {
            uint8_t mask = rows[ry];
            for (rx = 0; rx < 5; rx++) {
                if (mask & (1u << (4 - rx))) {
                    for (sy = 0; sy < scale; sy++) {
                        for (sx = 0; sx < scale; sx++) {
                            blend_pixel(
                                bits, w, h, bpp, stride, top_down,
                                gx + rx * scale + sx, gy + ry * scale + sy,
                                255, 255, 255, 255);
                        }
                    }
                }
            }
        }
    }

    LocalUnlock(hInfo);
    LocalUnlock(hBm);
}
