#include "fb2_handler.h"
#include "config.h"
#include "dib.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define FB2_MAX_FILE_SIZE (64ULL * 1024ULL * 1024ULL)

static int ascii_icmp_n(const char *a, size_t alen, const char *b)
{
    size_t blen = strlen(b), i;
    if (alen != blen) return 1;
    for (i = 0; i < alen; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return 1;
    }
    return 0;
}

int ifcover_is_fb2_magic(const uint8_t *buf, size_t len)
{
    size_t i, limit;
    if (!buf || len < 16) return 0;
    limit = (len < 2048) ? len : 2048;
    for (i = 0; i + 12 <= limit; i++) {
        if (buf[i] == '<' && _strnicmp((const char *)(buf + i + 1), "FictionBook", 11) == 0)
            return 1;
    }
    return 0;
}

static int fb2_get_attr(
    const char *tag_s, const char *tag_e, const char *attr_local, char *out, size_t cap)
{
    const char *p = tag_s;
    while (p < tag_e) {
        const char *local_s, *name_e, *val_s, *val_e;
        char q;
        while (p < tag_e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == '/')) p++;
        if (p >= tag_e) break;
        local_s = p;
        while (p < tag_e && *p != '=' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '>') {
            if (*p == ':') local_s = p + 1;
            p++;
        }
        name_e = p;
        while (p < tag_e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
        if (p >= tag_e || *p != '=') continue;
        p++;
        while (p < tag_e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
        if (p >= tag_e) break;
        if (*p == '"' || *p == '\'') {
            q = *p++;
            val_s = p;
            while (p < tag_e && *p != q) p++;
            val_e = p;
            if (p < tag_e) p++;
        } else {
            val_s = p;
            while (p < tag_e && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '>') p++;
            val_e = p;
        }
        if (ascii_icmp_n(local_s, (size_t)(name_e - local_s), attr_local) == 0) {
            size_t n = (size_t)(val_e - val_s);
            if (n + 1 > cap) n = cap - 1;
            memcpy(out, val_s, n);
            out[n] = '\0';
            return 1;
        }
    }
    return 0;
}

static const char *fb2_next_tag(const char **cur, const char *end, const char *local_name, const char **out_end)
{
    const char *p = *cur;
    while (p < end) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
        const char *gt, *local_s, *name_e;
        if (!lt || lt + 1 >= end) { *cur = end; return NULL; }
        p = lt + 1;
        if (p + 3 <= end && memcmp(p, "!--", 3) == 0) {
            const char *c = p + 3;
            while (c + 3 <= end && !(c[0] == '-' && c[1] == '-' && c[2] == '>')) c++;
            if (c + 3 > end) { *cur = end; return NULL; }
            p = c + 3;
            continue;
        }
        if (*p == '/' || *p == '?' || *p == '!') {
            gt = (const char *)memchr(p, '>', (size_t)(end - p));
            if (!gt) { *cur = end; return NULL; }
            p = gt + 1;
            continue;
        }
        {
            const char *q = p;
            char in_q = 0;
            while (q < end) {
                if (in_q) { if (*q == in_q) in_q = 0; }
                else { if (*q == '"' || *q == '\'') in_q = *q; else if (*q == '>') break; }
                q++;
            }
            if (q >= end) { *cur = end; return NULL; }
            gt = q;
        }
        local_s = p;
        while (p < gt && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '/') {
            if (*p == ':') local_s = p + 1;
            p++;
        }
        name_e = p;
        *cur = gt + 1;
        if (ascii_icmp_n(local_s, (size_t)(name_e - local_s), local_name) == 0) {
            *out_end = gt;
            return p;
        }
        p = gt + 1;
    }
    *cur = end;
    return NULL;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static uint8_t *base64_decode_alloc(const char *src, size_t slen, size_t *out_len)
{
    size_t max_out = (slen / 4) * 3 + 4;
    uint8_t *out = (uint8_t *)malloc(max_out);
    uint32_t acc = 0;
    int bits = 0;
    size_t i, o = 0;

    if (!out) return NULL;
    for (i = 0; i < slen; i++) {
        unsigned char c = (unsigned char)src[i];
        int v;
        if (c == '=' || c == '<') break;
        v = b64_val(c);
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    *out_len = o;
    return out;
}

static int load_fb2_bytes(const IfCoverInput *in, uint8_t **out_buf, size_t *out_size, int *owned)
{
    *out_buf = NULL;
    *out_size = 0;
    *owned = 0;

    if (in->is_memory) {
        if (!in->mem || in->mem_size == 0 || in->mem_size > FB2_MAX_FILE_SIZE)
            return SPI_NOT_SUPPORT;
        *out_buf = (uint8_t *)in->mem;
        *out_size = in->mem_size;
        return SPI_ALL_RIGHT;
    } else {
        HANDLE h;
        LARGE_INTEGER fsize;
        uint64_t off, len;
        uint8_t *buf;
        size_t total = 0;

        if (!in->path || !in->path[0]) return SPI_FILE_READ_ERROR;
        h = CreateFileW(
            in->path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE)
            return SPI_FILE_READ_ERROR;
        if (!GetFileSizeEx(h, &fsize) || fsize.QuadPart <= 0) {
            CloseHandle(h);
            return SPI_FILE_READ_ERROR;
        }
        off = (in->offset > 0) ? (uint64_t)in->offset : 0ULL;
        if (off >= (uint64_t)fsize.QuadPart) {
            CloseHandle(h);
            return SPI_FILE_READ_ERROR;
        }
        len = (uint64_t)fsize.QuadPart - off;
        if (len > FB2_MAX_FILE_SIZE) {
            CloseHandle(h);
            return SPI_NO_MEMORY;
        }
        if (off > 0) {
            LARGE_INTEGER li;
            li.QuadPart = (LONGLONG)off;
            SetFilePointerEx(h, li, NULL, FILE_BEGIN);
        }
        buf = (uint8_t *)malloc((size_t)len);
        if (!buf) {
            CloseHandle(h);
            return SPI_NO_MEMORY;
        }
        while (total < (size_t)len) {
            DWORD chunk = ((size_t)len - total > 0x10000000ULL) ? 0x10000000UL : (DWORD)((size_t)len - total);
            DWORD got = 0;
            if (!ReadFile(h, buf + total, chunk, &got, NULL) || got == 0) {
                free(buf);
                CloseHandle(h);
                return SPI_FILE_READ_ERROR;
            }
            total += got;
        }
        CloseHandle(h);
        *out_buf = buf;
        *out_size = (size_t)len;
        *owned = 1;
        return SPI_ALL_RIGHT;
    }
}

static int process_fb2(
    const IfCoverInput *in,
    int want_info_only,
    int is_preview,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    uint8_t *doc = NULL;
    size_t doc_len = 0;
    int owned = 0;
    int max_size = 0;
    int err;
    const char *cur, *end, *tag_s, *tag_e;
    char cover_id[256] = "";
    const char *best_b64 = NULL;
    size_t best_b64_len = 0;
    wchar_t hint_w[260] = L"cover.jpg";

    ifcover_get_config(&cfg);
    if (!want_info_only && is_preview)
        max_size = cfg.max_preview_size;

    err = load_fb2_bytes(in, &doc, &doc_len, &owned);
    if (err != SPI_ALL_RIGHT)
        return err;

    end = (const char *)doc + doc_len;

    /* 1. Find <coverpage> ... <image ... href="#id"> */
    cur = (const char *)doc;
    if ((tag_s = fb2_next_tag(&cur, end, "coverpage", &tag_e)) != NULL) {
        const char *cp_cur = cur;
        const char *cp_end = end;
        /* Limit scan to </coverpage> if present */
        {
            const char *p = cp_cur;
            while (p + 12 <= end) {
                if (p[0] == '<' && p[1] == '/' && _strnicmp(p + 2, "coverpage", 9) == 0) {
                    cp_end = p;
                    break;
                }
                p++;
            }
        }
        if ((tag_s = fb2_next_tag(&cp_cur, cp_end, "image", &tag_e)) != NULL) {
            char href[256];
            if (fb2_get_attr(tag_s, tag_e, "href", href, sizeof(href))) {
                const char *id_s = (href[0] == '#') ? href + 1 : href;
                size_t n = strlen(id_s);
                if (n >= sizeof(cover_id)) n = sizeof(cover_id) - 1;
                memcpy(cover_id, id_s, n);
                cover_id[n] = '\0';
            }
        }
    }

    /* 2. Locate matching <binary id="cover_id"> (or first image <binary> as fallback) */
    cur = (const char *)doc;
    while ((tag_s = fb2_next_tag(&cur, end, "binary", &tag_e)) != NULL) {
        char id_val[256] = "";
        char ct_val[128] = "";
        const char *b_start = cur;
        const char *b_end = (const char *)memchr(b_start, '<', (size_t)(end - b_start));
        if (!b_end) b_end = end;

        fb2_get_attr(tag_s, tag_e, "id", id_val, sizeof(id_val));
        fb2_get_attr(tag_s, tag_e, "content-type", ct_val, sizeof(ct_val));

        if (cover_id[0] && strcmp(id_val, cover_id) == 0) {
            best_b64 = b_start;
            best_b64_len = (size_t)(b_end - b_start);
            if (id_val[0])
                MultiByteToWideChar(CP_UTF8, 0, id_val, -1, hint_w, 260);
            break;
        }
        if (!best_b64 && (_strnicmp(ct_val, "image/", 6) == 0 || !ct_val[0])) {
            best_b64 = b_start;
            best_b64_len = (size_t)(b_end - b_start);
            if (id_val[0])
                MultiByteToWideChar(CP_UTF8, 0, id_val, -1, hint_w, 260);
        }
        cur = b_end;
    }

    if (best_b64 && best_b64_len > 16) {
        size_t img_len = 0;
        uint8_t *img = base64_decode_alloc(best_b64, best_b64_len, &img_len);
        if (img && img_len > 16) {
            if (want_info_only)
                err = ifcover_decode_image_info(img, img_len, hint_w, lpInfo);
            else
                err = ifcover_decode_image_dib(img, img_len, max_size, hint_w, pHBInfo, pHBm);
        } else {
            err = SPI_NOT_SUPPORT;
        }
        free(img);
    } else {
        err = SPI_NOT_SUPPORT;
    }

    if (owned) free(doc);
    return err;
}

int ifcover_fb2_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    return process_fb2(in, 1, 0, lpInfo, NULL, NULL);
}

int ifcover_fb2_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    return process_fb2(in, 0, is_preview, NULL, pHBInfo, pHBm);
}
