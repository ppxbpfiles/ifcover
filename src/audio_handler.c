#include "audio_handler.h"
#include "config.h"
#include "dib.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* -------------------------------------------------------------------------
 * Supported audio extensions & magic detection
 * ------------------------------------------------------------------------- */

int ifcover_is_supported_audio_ext(const wchar_t *ext)
{
    static const wchar_t *const exts[] = {
        L"mp3", L"flac", L"m4a", L"m4b",
        L"ogg", L"opus", L"wma",
        L"wav", L"aif", L"aiff",
        L"dsf", L"wv", L"ape", L"mpc",
        L"mka", L"mp4", L"m4v", L"mov", L"mkv", L"webm"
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

static const uint8_t ASF_HEADER_GUID[16] = {
    0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
    0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C
};

static const uint8_t ASF_EXT_CONTENT_DESC_GUID[16] = {
    0x40, 0xA4, 0xD0, 0xD2, 0x07, 0xE3, 0xD2, 0x11,
    0x97, 0xF0, 0x00, 0xA0, 0xC9, 0x5E, 0xA8, 0x50
};

static const uint8_t ASF_HEADER_EXT_GUID[16] = {
    0xB5, 0x03, 0xBF, 0x5F, 0x2E, 0xA9, 0xCF, 0x11,
    0x8E, 0xE3, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65
};

static const uint8_t ASF_METADATA_GUID[16] = {
    0xEA, 0xCB, 0xF8, 0xC5, 0xAF, 0x5B, 0x77, 0x48,
    0x84, 0x67, 0xAA, 0x8C, 0x44, 0xFA, 0x4C, 0xCA
};

static const uint8_t ASF_METADATA_LIBRARY_GUID[16] = {
    0x94, 0x1C, 0x23, 0x44, 0x98, 0x94, 0xD1, 0x49,
    0xA1, 0x41, 0x1D, 0x13, 0x4E, 0x45, 0x70, 0x54
};

int ifcover_is_audio_magic(const uint8_t *buf, size_t len, int has_audio_ext)
{
    if (!buf || len < 4)
        return 0;

    /* ID3v2 (MP3, etc.): only accept if ID3v2 header present (ID3v1 has no cover art) */
    if (len >= 10 && buf[0] == 'I' && buf[1] == 'D' && buf[2] == '3' &&
        (buf[3] == 2 || buf[3] == 3 || buf[3] == 4))
        return 1;

    /* FLAC */
    if (memcmp(buf, "fLaC", 4) == 0)
        return 1;

    /* Ogg (Vorbis / Opus) */
    if (memcmp(buf, "OggS", 4) == 0)
        return 1;

    /* ASF / WMA */
    if (len >= 16 && memcmp(buf, ASF_HEADER_GUID, 16) == 0)
        return 1;

    /* WAV (RIFF....WAVE) */
    if (len >= 12 && memcmp(buf, "RIFF", 4) == 0 && memcmp(buf + 8, "WAVE", 4) == 0)
        return 1;

    /* AIFF (FORM....AIFF / AIFC) */
    if (len >= 12 && memcmp(buf, "FORM", 4) == 0 &&
        (memcmp(buf + 8, "AIFF", 4) == 0 || memcmp(buf + 8, "AIFC", 4) == 0))
        return 1;

    /* DSF (DSD Stream File) */
    if (memcmp(buf, "DSD ", 4) == 0)
        return 1;

    /* WavPack / Monkey's Audio / Musepack */
    if (memcmp(buf, "wvpk", 4) == 0 || memcmp(buf, "MAC ", 4) == 0 ||
        memcmp(buf, "MPCK", 4) == 0 || memcmp(buf, "MP+", 3) == 0)
        return 1;

    /* Matroska / WebM (EBML header: 1A 45 DF A3) */
    if (buf[0] == 0x1A && buf[1] == 0x45 && buf[2] == 0xDF && buf[3] == 0xA3)
        return 1;

    /* M4A / M4B / MP4 / M4V / MOV (ISO BMFF ftyp) */
    if (len >= 12 && memcmp(buf + 4, "ftyp", 4) == 0) {
        if (memcmp(buf + 8, "M4A ", 4) == 0 || memcmp(buf + 8, "M4B ", 4) == 0 ||
            memcmp(buf + 8, "M4P ", 4) == 0 || memcmp(buf + 8, "M4V ", 4) == 0 ||
            memcmp(buf + 8, "mp41", 4) == 0 || memcmp(buf + 8, "mp42", 4) == 0 ||
            memcmp(buf + 8, "isom", 4) == 0 || memcmp(buf + 8, "qt  ", 4) == 0)
            return 1;
        if (has_audio_ext && memcmp(buf + 8, "crx ", 4) != 0)
            return 1;
    }

    return 0;
}

/* -------------------------------------------------------------------------
 * Endianness & random-access cached reader
 * ------------------------------------------------------------------------- */

static uint16_t rd_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u24_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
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

static uint64_t rd_u64_le(const uint8_t *p)
{
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
}

static uint64_t rd_u64_be(const uint8_t *p)
{
    return ((uint64_t)rd_u32_be(p) << 32) | (uint64_t)rd_u32_be(p + 4);
}

static uint32_t rd_syncsafe32(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7Fu) << 21) |
           ((uint32_t)(p[1] & 0x7Fu) << 14) |
           ((uint32_t)(p[2] & 0x7Fu) << 7)  |
           (uint32_t)(p[3] & 0x7Fu);
}

#define AUDIO_CACHE_SIZE   4096
#define MAX_COVER_BYTES    (32ULL * 1024ULL * 1024ULL)

typedef struct AudioReader {
    int            is_mem;
    const uint8_t *mem;
    HANDLE         hFile;
    uint64_t       base_off;
    uint64_t       size;
    uint8_t        cache[AUDIO_CACHE_SIZE];
    uint64_t       cache_off;
    size_t         cache_len;
} AudioReader;

static int audio_reader_open(AudioReader *r, const IfCoverInput *in)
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
        if (!GetFileSizeEx(r->hFile, &fsz) || fsz.QuadPart <= 0 ||
            in->offset < 0 || (uint64_t)in->offset >= (uint64_t)fsz.QuadPart) {
            CloseHandle(r->hFile);
            r->hFile = INVALID_HANDLE_VALUE;
            return 0;
        }
        r->base_off = (uint64_t)in->offset;
        r->size = (uint64_t)fsz.QuadPart - r->base_off;
    }
    return 1;
}

static void audio_reader_close(AudioReader *r)
{
    if (r->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(r->hFile);
        r->hFile = INVALID_HANDLE_VALUE;
    }
}

static int audio_read_at(AudioReader *r, uint64_t off, void *dst, size_t len)
{
    uint8_t *out = (uint8_t *)dst;
    if (len == 0) return 1;
    if (off > r->size || len > r->size - off)
        return 0;

    if (r->is_mem) {
        memcpy(out, r->mem + off, len);
        return 1;
    }

    if (len <= AUDIO_CACHE_SIZE) {
        if (r->cache_len > 0 && off >= r->cache_off &&
            off + len <= r->cache_off + r->cache_len) {
            memcpy(out, r->cache + (off - r->cache_off), len);
            return 1;
        }
        {
            LARGE_INTEGER pos;
            DWORD want = (DWORD)((r->size - off < AUDIO_CACHE_SIZE) ? (r->size - off) : AUDIO_CACHE_SIZE);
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
 * Extracted cover art holder + MIME/magic hint helper
 * ------------------------------------------------------------------------- */

typedef struct AudioCover {
    uint8_t *data;
    size_t   size;
    int      priority; /* Higher is better (3 = Front Cover) */
    wchar_t  hint[16];
} AudioCover;

static void audio_cover_free(AudioCover *c)
{
    if (c && c->data) {
        free(c->data);
        c->data = NULL;
    }
    if (c) {
        c->size = 0;
        c->priority = -1;
        c->hint[0] = L'\0';
    }
}

static void pick_image_hint(const uint8_t *data, size_t len, const char *mime, wchar_t out[16])
{
    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        wcscpy(out, L"cover.jpg");
        return;
    }
    if (len >= 8 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0) {
        wcscpy(out, L"cover.png");
        return;
    }
    if (len >= 4 && memcmp(data, "GIF8", 4) == 0) {
        wcscpy(out, L"cover.gif");
        return;
    }
    if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0) {
        wcscpy(out, L"cover.webp");
        return;
    }
    if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
        wcscpy(out, L"cover.bmp");
        return;
    }
    if (mime && mime[0]) {
        if (strstr(mime, "png") || strstr(mime, "PNG"))  { wcscpy(out, L"cover.png"); return; }
        if (strstr(mime, "webp") || strstr(mime, "WEBP")){ wcscpy(out, L"cover.webp"); return; }
        if (strstr(mime, "gif") || strstr(mime, "GIF"))  { wcscpy(out, L"cover.gif"); return; }
        if (strstr(mime, "bmp") || strstr(mime, "BMP"))  { wcscpy(out, L"cover.bmp"); return; }
    }
    wcscpy(out, L"cover.jpg");
}

static int picture_type_priority(uint32_t pic_type)
{
    if (pic_type == 3) return 100; /* Cover (front) */
    if (pic_type == 0) return 50;  /* Other */
    if (pic_type == 4) return 40;  /* Cover (back) */
    if (pic_type == 1 || pic_type == 2) return 20; /* File icon */
    return 30;
}

static void consider_cover(
    AudioCover *best,
    const uint8_t *img,
    size_t img_len,
    int priority,
    const char *mime)
{
    uint8_t *copy;
    if (!img || img_len < 16 || img_len > MAX_COVER_BYTES)
        return;
    if (best->data && priority < best->priority)
        return;
    if (best->data && priority == best->priority && img_len <= best->size)
        return;

    copy = (uint8_t *)malloc(img_len);
    if (!copy)
        return;
    memcpy(copy, img, img_len);
    free(best->data);
    best->data = copy;
    best->size = img_len;
    best->priority = priority;
    pick_image_hint(copy, img_len, mime, best->hint);
}

/* -------------------------------------------------------------------------
 * Base64 decoder (for Ogg / FLAC Vorbis Comment METADATA_BLOCK_PICTURE)
 * ------------------------------------------------------------------------- */

static uint8_t *base64_decode_buf(const char *src, size_t src_len, size_t *out_len)
{
    static const int8_t tbl[128] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1
    };
    uint8_t *out;
    size_t i, o = 0;
    uint32_t acc = 0;
    int bits = 0;

    if (!src || src_len == 0 || src_len > (MAX_COVER_BYTES * 4 / 3 + 64))
        return NULL;
    out = (uint8_t *)malloc((src_len * 3) / 4 + 4);
    if (!out)
        return NULL;

    for (i = 0; i < src_len; i++) {
        unsigned char c = (unsigned char)src[i];
        int v;
        if (c == '=') break;
        if (c >= 128) continue;
        v = tbl[c];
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

/* -------------------------------------------------------------------------
 * FLAC METADATA_BLOCK_PICTURE parser (shared by FLAC & Ogg Vorbis / Opus)
 * ------------------------------------------------------------------------- */

static void parse_flac_picture_block(const uint8_t *buf, size_t len, AudioCover *best)
{
    size_t pos = 0;
    uint32_t pic_type, mime_len, desc_len, data_len;
    char mime[64] = "";

    if (len < 32)
        return;
    pic_type = rd_u32_be(buf + pos); pos += 4;
    mime_len = rd_u32_be(buf + pos); pos += 4;
    if (mime_len > len - pos) return;
    if (mime_len > 0) {
        size_t cl = (mime_len < sizeof(mime) - 1) ? mime_len : (sizeof(mime) - 1);
        memcpy(mime, buf + pos, cl);
        mime[cl] = '\0';
        if (strcmp(mime, "-->") == 0)
            return;
    }
    pos += mime_len;

    if (pos + 4 > len) return;
    desc_len = rd_u32_be(buf + pos); pos += 4;
    if (desc_len > len - pos) return;
    pos += desc_len;

    if (pos + 20 > len) return;
    pos += 16; /* width, height, color depth, indexed colors */
    data_len = rd_u32_be(buf + pos); pos += 4;
    if (data_len == 0 || data_len > len - pos) return;

    consider_cover(best, buf + pos, data_len, picture_type_priority(pic_type), mime);
}

static void parse_vorbis_comments(const uint8_t *buf, size_t len, AudioCover *best)
{
    size_t pos = 0;
    uint32_t vendor_len, count, i;

    if (len < 8) return;
    vendor_len = rd_u32_le(buf + pos); pos += 4;
    if (vendor_len > len - pos) return;
    pos += vendor_len;

    if (pos + 4 > len) return;
    count = rd_u32_le(buf + pos); pos += 4;
    if (count > 4096) count = 4096;

    for (i = 0; i < count && pos + 4 <= len; i++) {
        uint32_t clen = rd_u32_le(buf + pos);
        const char *entry;
        pos += 4;
        if (clen > len - pos) break;
        entry = (const char *)(buf + pos);

        if (clen > 23 && _strnicmp(entry, "METADATA_BLOCK_PICTURE=", 23) == 0) {
            size_t dlen = 0;
            uint8_t *dec = base64_decode_buf(entry + 23, clen - 23, &dlen);
            if (dec) {
                parse_flac_picture_block(dec, dlen, best);
                free(dec);
            }
        } else if (clen > 9 && _strnicmp(entry, "COVERART=", 9) == 0) {
            size_t dlen = 0;
            uint8_t *dec = base64_decode_buf(entry + 9, clen - 9, &dlen);
            if (dec) {
                consider_cover(best, dec, dlen, 45, NULL);
                free(dec);
            }
        }
        pos += clen;
    }
}

/* -------------------------------------------------------------------------
 * ID3v2 parser (shared by MP3, WAV "id3 " chunk, AIFF "ID3 " chunk)
 * ------------------------------------------------------------------------- */

static size_t undo_unsync(uint8_t *buf, size_t len)
{
    size_t r = 0, w = 0;
    while (r < len) {
        buf[w++] = buf[r];
        if (buf[r] == 0xFF && r + 1 < len && buf[r + 1] == 0x00)
            r += 2;
        else
            r++;
    }
    return w;
}

static size_t skip_id3_string(const uint8_t *p, size_t len, uint8_t enc)
{
    size_t i = 0;
    if (enc == 1 || enc == 2) {
        /* UTF-16: 2-byte aligned 0x00 0x00 terminator */
        while (i + 1 < len) {
            if (p[i] == 0 && p[i + 1] == 0)
                return i + 2;
            i += 2;
        }
        return len;
    }
    /* ISO-8859-1 or UTF-8: single 0x00 terminator */
    while (i < len) {
        if (p[i] == 0)
            return i + 1;
        i++;
    }
    return len;
}

static void parse_id3_apic(const uint8_t *body, size_t len, int is_v22, AudioCover *best)
{
    size_t pos = 0;
    uint8_t enc, pic_type;
    char mime[64] = "";

    if (len < 16) return;
    enc = body[pos++];

    if (is_v22) {
        if (pos + 4 > len) return;
        memcpy(mime, body + pos, 3);
        mime[3] = '\0';
        pos += 3;
    } else {
        size_t mstart = pos;
        while (pos < len && body[pos] != 0) pos++;
        if (pos >= len) return;
        {
            size_t mlen = pos - mstart;
            if (mlen > sizeof(mime) - 1) mlen = sizeof(mime) - 1;
            memcpy(mime, body + mstart, mlen);
            mime[mlen] = '\0';
        }
        pos++; /* skip NUL */
        if (strcmp(mime, "-->") == 0)
            return;
    }

    if (pos >= len) return;
    pic_type = body[pos++];

    pos += skip_id3_string(body + pos, len - pos, enc);
    if (pos >= len) return;

    consider_cover(best, body + pos, len - pos, picture_type_priority(pic_type), mime);
}

static int is_valid_id3_frame_id(const uint8_t *p, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return 0;
    }
    return 1;
}

static void scan_id3v2_at(AudioReader *r, uint64_t base, uint64_t limit, AudioCover *best)
{
    uint8_t hdr[10];
    uint8_t ver, flags;
    uint32_t tag_sz;
    uint8_t *tag = NULL;
    size_t tag_len, pos = 0;

    if (limit < 10 || !audio_read_at(r, base, hdr, 10))
        return;
    if (hdr[0] != 'I' || hdr[1] != 'D' || hdr[2] != '3')
        return;
    ver = hdr[3];
    flags = hdr[5];
    if (ver < 2 || ver > 4)
        return;

    tag_sz = rd_syncsafe32(hdr + 6);
    if (tag_sz == 0 || tag_sz > MAX_COVER_BYTES)
        return;
    if (10ULL + (uint64_t)tag_sz > limit)
        tag_sz = (uint32_t)(limit - 10ULL);

    tag = (uint8_t *)malloc(tag_sz);
    if (!tag)
        return;
    if (!audio_read_at(r, base + 10, tag, tag_sz)) {
        free(tag);
        return;
    }
    tag_len = tag_sz;

    /* Global unsynchronization (ID3v2.2 / v2.3) */
    if (ver <= 3 && (flags & 0x80u))
        tag_len = undo_unsync(tag, tag_len);

    /* Extended header */
    if ((flags & 0x40u) && pos + 4 <= tag_len) {
        if (ver == 3) {
            uint32_t esz = rd_u32_be(tag + pos);
            if (4ULL + esz <= tag_len - pos)
                pos += 4 + esz;
        } else if (ver == 4) {
            uint32_t esz = rd_syncsafe32(tag + pos);
            if (esz >= 6 && esz <= tag_len - pos)
                pos += esz;
        }
    }

    while (pos < tag_len) {
        if (tag[pos] == 0) /* Padding */
            break;

        if (ver == 2) {
            uint32_t fsz;
            if (pos + 6 > tag_len) break;
            if (!is_valid_id3_frame_id(tag + pos, 3)) break;
            fsz = rd_u24_be(tag + pos + 3);
            pos += 6;
            if (fsz == 0 || fsz > tag_len - pos) break;
            if (memcmp(tag + pos - 6, "PIC", 3) == 0)
                parse_id3_apic(tag + pos, fsz, 1, best);
            pos += fsz;
        } else {
            uint32_t fsz;
            uint8_t fflags2;
            const uint8_t *fid;
            if (pos + 10 > tag_len) break;
            fid = tag + pos;
            if (!is_valid_id3_frame_id(fid, 4)) break;
            fflags2 = tag[pos + 9];

            if (ver == 4) {
                uint32_t ss = rd_syncsafe32(tag + pos + 4);
                uint32_t raw = rd_u32_be(tag + pos + 4);
                fsz = ss;
                /* Tolerate non-syncsafe v2.4 frame sizes written by buggy taggers */
                if ((tag[pos + 4] | tag[pos + 5] | tag[pos + 6] | tag[pos + 7]) & 0x80u) {
                    fsz = raw;
                } else if (raw != ss && pos + 10 + (size_t)ss < tag_len) {
                    uint8_t nxt = tag[pos + 10 + ss];
                    if (nxt != 0 && !is_valid_id3_frame_id(tag + pos + 10 + ss, 4) &&
                        pos + 10 + (size_t)raw <= tag_len &&
                        (pos + 10 + (size_t)raw == tag_len ||
                         tag[pos + 10 + raw] == 0 ||
                         is_valid_id3_frame_id(tag + pos + 10 + raw, 4))) {
                        fsz = raw;
                    }
                }
            } else {
                fsz = rd_u32_be(tag + pos + 4);
            }

            pos += 10;
            if (fsz == 0 || fsz > tag_len - pos) break;

            if (memcmp(fid, "APIC", 4) == 0) {
                if (ver == 4 && ((fflags2 & 0x02u) || (flags & 0x80u))) {
                    uint8_t *tmp = (uint8_t *)malloc(fsz);
                    if (tmp) {
                        size_t tlen, skip = 0;
                        memcpy(tmp, tag + pos, fsz);
                        tlen = undo_unsync(tmp, fsz);
                        if ((fflags2 & 0x01u) && tlen > 4) skip = 4;
                        parse_id3_apic(tmp + skip, tlen - skip, 0, best);
                        free(tmp);
                    }
                } else {
                    size_t skip = (ver == 4 && (fflags2 & 0x01u) && fsz > 4) ? 4 : 0;
                    parse_id3_apic(tag + pos + skip, fsz - skip, 0, best);
                }
            }
            pos += fsz;
        }
    }

    free(tag);
}

/* -------------------------------------------------------------------------
 * FLAC scanner
 * ------------------------------------------------------------------------- */

static void scan_flac(AudioReader *r, AudioCover *best)
{
    uint64_t pos = 4;
    int blocks = 0;

    while (pos + 4 <= r->size && blocks < 128) {
        uint8_t bh[4];
        int is_last;
        uint8_t btype;
        uint32_t blen;

        if (!audio_read_at(r, pos, bh, 4))
            break;
        is_last = (bh[0] & 0x80u) != 0;
        btype = bh[0] & 0x7Fu;
        blen = rd_u24_be(bh + 1);
        pos += 4;
        if (blen > r->size - pos)
            break;
        blocks++;

        if ((btype == 6 || btype == 4) && blen > 0 && blen <= MAX_COVER_BYTES) {
            uint8_t *buf = (uint8_t *)malloc(blen);
            if (buf) {
                if (audio_read_at(r, pos, buf, blen)) {
                    if (btype == 6)
                        parse_flac_picture_block(buf, blen, best);
                    else
                        parse_vorbis_comments(buf, blen, best);
                }
                free(buf);
            }
        }

        pos += blen;
        if (is_last)
            break;
    }
}

/* -------------------------------------------------------------------------
 * Ogg Vorbis / Opus scanner (stops right after packet #1 comment header)
 * ------------------------------------------------------------------------- */

static void scan_ogg(AudioReader *r, AudioCover *best)
{
    uint64_t pos = 0;
    uint8_t *pkt = NULL;
    size_t pkt_len = 0, pkt_cap = 0;
    int pkt_index = 0;
    int pages = 0;

    while (pos + 27 <= r->size && pages < 512 && pkt_index < 2) {
        uint8_t ph[27];
        uint8_t segs[255];
        uint8_t nseg, i;
        uint32_t body_len = 0;
        uint64_t body_off;

        if (!audio_read_at(r, pos, ph, 27) || memcmp(ph, "OggS", 4) != 0)
            break;
        nseg = ph[26];
        if (pos + 27 + nseg > r->size)
            break;
        if (nseg > 0 && !audio_read_at(r, pos + 27, segs, nseg))
            break;

        body_off = pos + 27 + nseg;
        for (i = 0; i < nseg; i++)
            body_len += segs[i];
        if (body_len > r->size - body_off)
            break;

        pages++;

        /* Walk segments in this page */
        {
            uint64_t cur = body_off;
            for (i = 0; i < nseg && pkt_index < 2; i++) {
                uint8_t slen = segs[i];
                if (pkt_index == 1 && slen > 0) {
                    if (pkt_len + slen > MAX_COVER_BYTES * 2) {
                        free(pkt);
                        return;
                    }
                    if (pkt_len + slen > pkt_cap) {
                        size_t nc = pkt_cap ? pkt_cap * 2 : 65536;
                        while (nc < pkt_len + slen) nc *= 2;
                        uint8_t *np = (uint8_t *)realloc(pkt, nc);
                        if (!np) {
                            free(pkt);
                            return;
                        }
                        pkt = np;
                        pkt_cap = nc;
                    }
                    if (!audio_read_at(r, cur, pkt + pkt_len, slen)) {
                        free(pkt);
                        return;
                    }
                    pkt_len += slen;
                }
                cur += slen;

                if (slen < 255) {
                    /* Packet boundary */
                    if (pkt_index == 1 && pkt && pkt_len > 8) {
                        if (memcmp(pkt, "\x03vorbis", 7) == 0)
                            parse_vorbis_comments(pkt + 7, pkt_len - 7, best);
                        else if (memcmp(pkt, "OpusTags", 8) == 0)
                            parse_vorbis_comments(pkt + 8, pkt_len - 8, best);
                    }
                    pkt_index++;
                    pkt_len = 0;
                }
            }
        }

        pos = body_off + body_len;
    }

    free(pkt);
}

/* -------------------------------------------------------------------------
 * M4A / M4B (ISO BMFF moov -> udta -> meta -> ilst -> covr -> data)
 * ------------------------------------------------------------------------- */

static int read_mp4_box(
    AudioReader *r,
    uint64_t pos,
    uint64_t end,
    uint64_t *out_end,
    uint64_t *out_pay,
    char out_type[4])
{
    uint8_t hdr[16];
    uint64_t sz, hlen = 8;

    if (pos + 8 > end || !audio_read_at(r, pos, hdr, 8))
        return 0;
    sz = rd_u32_be(hdr);
    memcpy(out_type, hdr + 4, 4);
    if (sz == 1) {
        if (pos + 16 > end || !audio_read_at(r, pos + 8, hdr + 8, 8))
            return 0;
        sz = rd_u64_be(hdr + 8);
        hlen = 16;
    } else if (sz == 0) {
        sz = end - pos;
    }
    if (sz < hlen || pos + sz > end)
        return 0;

    *out_pay = pos + hlen;
    *out_end = pos + sz;
    return 1;
}

static void scan_mp4_boxes(AudioReader *r, uint64_t pos, uint64_t end, int in_covr, int depth, AudioCover *best)
{
    uint64_t bend, pay;
    char btype[4];

    if (depth >= 8)
        return;

    while (read_mp4_box(r, pos, end, &bend, &pay, btype)) {
        if (memcmp(btype, "moov", 4) == 0 ||
            memcmp(btype, "udta", 4) == 0 ||
            memcmp(btype, "ilst", 4) == 0) {
            scan_mp4_boxes(r, pay, bend, 0, depth + 1, best);
        } else if (memcmp(btype, "meta", 4) == 0) {
            /* FullBox: 4-byte version+flags before children (some muxers omit it) */
            if (pay + 12 <= bend) {
                uint8_t peek[8];
                if (audio_read_at(r, pay, peek, 8) &&
                    memcmp(peek + 4, "hdlr", 4) != 0 && memcmp(peek + 4, "ilst", 4) != 0) {
                    scan_mp4_boxes(r, pay + 4, bend, 0, depth + 1, best);
                } else {
                    scan_mp4_boxes(r, pay, bend, 0, depth + 1, best);
                }
            }
        } else if (memcmp(btype, "covr", 4) == 0) {
            scan_mp4_boxes(r, pay, bend, 1, depth + 1, best);
        } else if (in_covr && memcmp(btype, "data", 4) == 0 && bend > pay + 8) {
            uint8_t dh[8];
            uint64_t ilen = bend - (pay + 8);
            if (ilen >= 16 && ilen <= MAX_COVER_BYTES && audio_read_at(r, pay, dh, 8)) {
                uint32_t dtype = rd_u32_be(dh) & 0x00FFFFFFu;
                const char *mime = (dtype == 14) ? "image/png" : ((dtype == 27) ? "image/bmp" : "image/jpeg");
                uint8_t *buf = (uint8_t *)malloc((size_t)ilen);
                if (buf) {
                    if (audio_read_at(r, pay + 8, buf, (size_t)ilen))
                        consider_cover(best, buf, (size_t)ilen, 100, mime);
                    free(buf);
                }
            }
        }
        pos = bend;
    }
}

/* -------------------------------------------------------------------------
 * WMA (ASF Header -> Extended Content Description / Metadata Library)
 * ------------------------------------------------------------------------- */

static int utf16le_ieq_ascii(const uint8_t *u16, size_t bytes, const char *ascii)
{
    size_t n = bytes / 2, i = 0;
    while (n > 0 && rd_u16_le(u16 + (n - 1) * 2) == 0) n--;
    while (ascii[i]) {
        uint16_t ch;
        unsigned char ac = (unsigned char)ascii[i];
        if (i >= n) return 0;
        ch = rd_u16_le(u16 + i * 2);
        if (ch >= 'A' && ch <= 'Z') ch = (uint16_t)(ch - 'A' + 'a');
        if (ac >= 'A' && ac <= 'Z') ac = (unsigned char)(ac - 'A' + 'a');
        if (ch != ac) return 0;
        i++;
    }
    return (i == n);
}

static void parse_wm_picture(const uint8_t *val, size_t len, AudioCover *best)
{
    size_t pos = 0;
    uint8_t pic_type;
    uint32_t data_len;
    char mime[64] = "";
    size_t mi = 0;

    if (len < 16) return;
    pic_type = val[pos++];
    data_len = rd_u32_le(val + pos); pos += 4;

    /* UTF-16LE NUL-terminated MIME */
    while (pos + 2 <= len) {
        uint16_t ch = rd_u16_le(val + pos);
        pos += 2;
        if (ch == 0) break;
        if (mi + 1 < sizeof(mime) && ch < 128) mime[mi++] = (char)ch;
    }
    mime[mi] = '\0';

    /* UTF-16LE NUL-terminated Description */
    while (pos + 2 <= len) {
        uint16_t ch = rd_u16_le(val + pos);
        pos += 2;
        if (ch == 0) break;
    }

    if (data_len == 0 || pos >= len) return;
    if (data_len > len - pos) data_len = (uint32_t)(len - pos);
    consider_cover(best, val + pos, data_len, picture_type_priority(pic_type), mime);
}

static void scan_asf_ext_content(const uint8_t *buf, size_t len, AudioCover *best)
{
    size_t pos = 0;
    uint16_t count, i;
    if (len < 2) return;
    count = rd_u16_le(buf); pos += 2;

    for (i = 0; i < count && pos + 2 <= len; i++) {
        uint16_t nlen = rd_u16_le(buf + pos);
        const uint8_t *name;
        uint16_t vtype, vlen;
        pos += 2;
        if (nlen > len - pos) break;
        name = buf + pos;
        pos += nlen;
        if (pos + 4 > len) break;
        vtype = rd_u16_le(buf + pos);
        vlen = rd_u16_le(buf + pos + 2);
        pos += 4;
        if (vlen > len - pos) break;
        if (vtype == 1 /* BYTE ARRAY */ && utf16le_ieq_ascii(name, nlen, "WM/Picture"))
            parse_wm_picture(buf + pos, vlen, best);
        pos += vlen;
    }
}

static void scan_asf_metadata_lib(const uint8_t *buf, size_t len, AudioCover *best)
{
    size_t pos = 0;
    uint16_t count, i;
    if (len < 2) return;
    count = rd_u16_le(buf); pos += 2;

    for (i = 0; i < count && pos + 12 <= len; i++) {
        uint16_t nlen = rd_u16_le(buf + pos + 4);
        uint16_t dtype = rd_u16_le(buf + pos + 6);
        uint32_t dlen = rd_u32_le(buf + pos + 8);
        const uint8_t *name;
        pos += 12;
        if (nlen > len - pos) break;
        name = buf + pos;
        pos += nlen;
        if (dlen > len - pos) break;
        if (dtype == 1 /* BYTE ARRAY */ && utf16le_ieq_ascii(name, nlen, "WM/Picture"))
            parse_wm_picture(buf + pos, dlen, best);
        pos += dlen;
    }
}

static void scan_asf_objects(AudioReader *r, uint64_t pos, uint64_t end, int depth, AudioCover *best)
{
    int count = 0;
    if (depth >= 4) return;

    while (pos + 24 <= end && count < 128) {
        uint8_t oh[24];
        uint64_t osz;
        if (!audio_read_at(r, pos, oh, 24))
            break;
        osz = rd_u64_le(oh + 16);
        if (osz < 24 || osz > end - pos)
            break;
        count++;

        if (memcmp(oh, ASF_EXT_CONTENT_DESC_GUID, 16) == 0 && osz - 24 <= MAX_COVER_BYTES) {
            uint8_t *buf = (uint8_t *)malloc((size_t)(osz - 24));
            if (buf) {
                if (audio_read_at(r, pos + 24, buf, (size_t)(osz - 24)))
                    scan_asf_ext_content(buf, (size_t)(osz - 24), best);
                free(buf);
            }
        } else if (memcmp(oh, ASF_HEADER_EXT_GUID, 16) == 0 && osz >= 46) {
            uint8_t eh[22];
            if (audio_read_at(r, pos + 24, eh, 22)) {
                uint32_t dsz = rd_u32_le(eh + 18);
                if (46ULL + dsz <= osz)
                    scan_asf_objects(r, pos + 46, pos + 46 + dsz, depth + 1, best);
            }
        } else if ((memcmp(oh, ASF_METADATA_LIBRARY_GUID, 16) == 0 ||
                    memcmp(oh, ASF_METADATA_GUID, 16) == 0) &&
                   osz - 24 <= MAX_COVER_BYTES) {
            uint8_t *buf = (uint8_t *)malloc((size_t)(osz - 24));
            if (buf) {
                if (audio_read_at(r, pos + 24, buf, (size_t)(osz - 24)))
                    scan_asf_metadata_lib(buf, (size_t)(osz - 24), best);
                free(buf);
            }
        }

        pos += osz;
    }
}

static void scan_wma(AudioReader *r, AudioCover *best)
{
    uint8_t hdr[30];
    uint64_t hsz;
    if (r->size < 30 || !audio_read_at(r, 0, hdr, 30))
        return;
    if (memcmp(hdr, ASF_HEADER_GUID, 16) != 0)
        return;
    hsz = rd_u64_le(hdr + 16);
    if (hsz < 30 || hsz > r->size)
        return;
    scan_asf_objects(r, 30, hsz, 0, best);
}

/* -------------------------------------------------------------------------
 * WAV (RIFF) & AIFF (FORM) chunk walkers -> delegate ID3 chunk to ID3v2
 * ------------------------------------------------------------------------- */

static void scan_wav(AudioReader *r, AudioCover *best)
{
    uint64_t pos = 12;
    int chunks = 0;
    while (pos + 8 <= r->size && chunks < 256) {
        uint8_t ch[8];
        uint32_t csz;
        if (!audio_read_at(r, pos, ch, 8))
            break;
        csz = rd_u32_le(ch + 4);
        pos += 8;
        if (csz > r->size - pos)
            break;
        chunks++;
        if (_strnicmp((const char *)ch, "id3 ", 4) == 0)
            scan_id3v2_at(r, pos, csz, best);
        pos += csz;
        if (csz & 1u) pos++;
    }
}

static void scan_aiff(AudioReader *r, AudioCover *best)
{
    uint64_t pos = 12;
    int chunks = 0;
    while (pos + 8 <= r->size && chunks < 256) {
        uint8_t ch[8];
        uint32_t csz;
        if (!audio_read_at(r, pos, ch, 8))
            break;
        csz = rd_u32_be(ch + 4);
        pos += 8;
        if (csz > r->size - pos)
            break;
        chunks++;
        if (_strnicmp((const char *)ch, "ID3 ", 4) == 0)
            scan_id3v2_at(r, pos, csz, best);
        pos += csz;
        if (csz & 1u) pos++;
    }
}

/* -------------------------------------------------------------------------
 * DSF (DSD Stream File): metadata_offset at byte 20 points to ID3v2
 * ------------------------------------------------------------------------- */

static void scan_dsf(AudioReader *r, AudioCover *best)
{
    uint8_t hdr[28];
    uint64_t meta_off;

    if (!audio_read_at(r, 0, hdr, 28))
        return;
    if (memcmp(hdr, "DSD ", 4) != 0)
        return;
    meta_off = rd_u64_le(hdr + 20);
    if (meta_off >= 28 && meta_off < r->size)
        scan_id3v2_at(r, meta_off, r->size, best);
}

/* -------------------------------------------------------------------------
 * APEv2 tag scanner (WavPack .wv / Monkey's Audio .ape / Musepack .mpc)
 * ------------------------------------------------------------------------- */

static int ascii_contains_ci(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    size_t i;
    if (nlen == 0) return 1;
    for (; *hay; hay++) {
        for (i = 0; i < nlen; i++) {
            char a = hay[i];
            char b = needle[i];
            if (!a) return 0;
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

static void scan_apev2_footer(AudioReader *r, AudioCover *best)
{
    uint64_t candidates[2];
    int c;

    if (r->size < 32)
        return;
    candidates[0] = r->size - 32;
    candidates[1] = (r->size >= 160) ? (r->size - 160) : UINT64_MAX; /* before ID3v1 */

    for (c = 0; c < 2; c++) {
        uint8_t ftr[32];
        uint32_t tag_size, item_count, i;
        uint64_t tag_start;
        uint8_t *buf;
        size_t pos;

        if (candidates[c] == UINT64_MAX)
            continue;
        if (!audio_read_at(r, candidates[c], ftr, 32))
            continue;
        if (memcmp(ftr, "APETAGEX", 8) != 0)
            continue;

        tag_size = rd_u32_le(ftr + 12); /* items + 32-byte footer */
        item_count = rd_u32_le(ftr + 16);
        if (tag_size <= 32 || tag_size > 16u * 1024u * 1024u || item_count == 0 || item_count > 1024)
            continue;
        if (candidates[c] + 32 < (uint64_t)tag_size)
            continue;

        tag_start = candidates[c] + 32 - (uint64_t)tag_size;
        buf = (uint8_t *)malloc(tag_size - 32);
        if (!buf)
            return;
        if (!audio_read_at(r, tag_start, buf, tag_size - 32)) {
            free(buf);
            continue;
        }

        pos = 0;
        for (i = 0; i < item_count && pos + 8 < (size_t)(tag_size - 32); i++) {
            uint32_t val_len = rd_u32_le(buf + pos);
            uint32_t flags = rd_u32_le(buf + pos + 4);
            size_t key_start = pos + 8;
            size_t key_end = key_start;
            size_t val_pos;

            while (key_end < (size_t)(tag_size - 32) && buf[key_end] != 0)
                key_end++;
            if (key_end >= (size_t)(tag_size - 32))
                break;
            val_pos = key_end + 1;
            if (val_pos + val_len > (size_t)(tag_size - 32))
                break;

            /* Binary item (flags bits 2..1 == 1) with "Cover Art" key */
            if (((flags >> 1) & 3u) == 1u &&
                ascii_contains_ci((const char *)(buf + key_start), "cover art")) {
                /* Payload is "<description>\0<image bytes>" */
                const uint8_t *val = buf + val_pos;
                size_t nul = 0;
                while (nul < val_len && val[nul] != 0)
                    nul++;
                if (nul + 1 < val_len) {
                    const uint8_t *img = val + nul + 1;
                    size_t isz = val_len - (nul + 1);
                    int prio = picture_type_priority(
                        ascii_contains_ci((const char *)(buf + key_start), "front") ? 3u : 0u);
                    consider_cover(best, img, isz, prio, NULL);
                }
            }

            pos = val_pos + val_len;
        }

        free(buf);
        if (best->data)
            return;
    }
}

/* -------------------------------------------------------------------------
 * Matroska / WebM (.mkv / .mka / .webm) Attachments cover art scanner
 * ------------------------------------------------------------------------- */

static int ebml_read_id(AudioReader *r, uint64_t pos, uint64_t end, uint32_t *out_id, size_t *out_len)
{
    uint8_t b0, rest[3];
    size_t len = 1, i;
    uint32_t id;

    if (pos >= end || !audio_read_at(r, pos, &b0, 1) || b0 == 0)
        return 0;
    while (len <= 4 && (b0 & (0x80u >> (len - 1))) == 0)
        len++;
    if (len > 4 || pos + len > end)
        return 0;

    id = b0;
    if (len > 1) {
        if (!audio_read_at(r, pos + 1, rest, len - 1))
            return 0;
        for (i = 0; i < len - 1; i++)
            id = (id << 8) | rest[i];
    }
    *out_id = id;
    *out_len = len;
    return 1;
}

static int ebml_read_vint(AudioReader *r, uint64_t pos, uint64_t end, uint64_t *out_val, size_t *out_len, int *out_unknown)
{
    uint8_t b0, rest[7];
    size_t len = 1, i;
    uint64_t val, all_ones;

    if (pos >= end || !audio_read_at(r, pos, &b0, 1) || b0 == 0)
        return 0;
    while (len <= 8 && (b0 & (0x80u >> (len - 1))) == 0)
        len++;
    if (len > 8 || pos + len > end)
        return 0;

    val = b0 & ((0x80u >> (len - 1)) - 1u);
    all_ones = (1ULL << (7u * len)) - 1ULL;
    if (len > 1) {
        if (!audio_read_at(r, pos + 1, rest, len - 1))
            return 0;
        for (i = 0; i < len - 1; i++)
            val = (val << 8) | rest[i];
    }
    *out_val = val;
    *out_len = len;
    if (out_unknown)
        *out_unknown = (val == all_ones) ? 1 : 0;
    return 1;
}

static void scan_mkv_attached_file(AudioReader *r, uint64_t pos, uint64_t end, AudioCover *best)
{
    char fname[256] = "";
    char mime[128] = "";
    uint64_t data_pos = 0, data_size = 0;

    while (pos < end) {
        uint32_t id = 0;
        uint64_t sz = 0;
        size_t id_len = 0, sz_len = 0;
        int unk = 0;
        if (!ebml_read_id(r, pos, end, &id, &id_len))
            break;
        pos += id_len;
        if (!ebml_read_vint(r, pos, end, &sz, &sz_len, &unk) || unk)
            break;
        pos += sz_len;
        if (sz > end - pos)
            break;

        if (id == 0x466Eu && sz > 0 && sz < sizeof(fname)) {
            audio_read_at(r, pos, fname, (size_t)sz);
            fname[sz] = '\0';
        } else if (id == 0x4660u && sz > 0 && sz < sizeof(mime)) {
            audio_read_at(r, pos, mime, (size_t)sz);
            mime[sz] = '\0';
        } else if (id == 0x465Cu && sz > 0 && sz <= 16ULL * 1024ULL * 1024ULL) {
            data_pos = pos;
            data_size = sz;
        }
        pos += sz;
    }

    if (data_size > 0 && data_pos > 0) {
        int is_img = (mime[0] && _strnicmp(mime, "image/", 6) == 0);
        if (!is_img && fname[0]) {
            is_img = ascii_contains_ci(fname, ".jpg") ||
                     ascii_contains_ci(fname, ".jpeg") ||
                     ascii_contains_ci(fname, ".png") ||
                     ascii_contains_ci(fname, ".webp");
        }
        if (is_img) {
            uint8_t *buf = (uint8_t *)malloc((size_t)data_size);
            if (buf) {
                if (audio_read_at(r, data_pos, buf, (size_t)data_size)) {
                    int prio = picture_type_priority(
                        (ascii_contains_ci(fname, "cover") ||
                         ascii_contains_ci(fname, "folder") ||
                         ascii_contains_ci(fname, "front")) ? 3u : 0u);
                    consider_cover(best, buf, (size_t)data_size, prio, mime[0] ? mime : NULL);
                }
                free(buf);
            }
        }
    }
}

static void scan_mkv_attachments(AudioReader *r, uint64_t pos, uint64_t end, AudioCover *best)
{
    int count = 0;
    while (pos < end && count < 64) {
        uint32_t id = 0;
        uint64_t sz = 0;
        size_t id_len = 0, sz_len = 0;
        int unk = 0;
        if (!ebml_read_id(r, pos, end, &id, &id_len))
            break;
        pos += id_len;
        if (!ebml_read_vint(r, pos, end, &sz, &sz_len, &unk) || unk)
            break;
        pos += sz_len;
        if (sz > end - pos)
            break;

        if (id == 0x61A7u) { /* AttachedFile */
            scan_mkv_attached_file(r, pos, pos + sz, best);
            count++;
        }
        pos += sz;
    }
}

static int find_mkv_attachments_in_seekhead(
    AudioReader *r,
    uint64_t pos,
    uint64_t end,
    uint64_t *out_rel_pos)
{
    while (pos < end) {
        uint32_t id = 0;
        uint64_t sz = 0;
        size_t id_len = 0, sz_len = 0;
        int unk = 0;
        if (!ebml_read_id(r, pos, end, &id, &id_len))
            break;
        pos += id_len;
        if (!ebml_read_vint(r, pos, end, &sz, &sz_len, &unk) || unk)
            break;
        pos += sz_len;
        if (sz > end - pos)
            break;

        if (id == 0x4DBBu) { /* Seek */
            uint64_t sp = pos, send = pos + sz;
            uint32_t target_id = 0;
            uint64_t target_pos = 0;
            int has_id = 0, has_pos = 0;
            while (sp < send) {
                uint32_t sid = 0;
                uint64_t ssz = 0;
                size_t sid_len = 0, ssz_len = 0;
                int sunk = 0;
                if (!ebml_read_id(r, sp, send, &sid, &sid_len))
                    break;
                sp += sid_len;
                if (!ebml_read_vint(r, sp, send, &ssz, &ssz_len, &sunk) || sunk)
                    break;
                sp += ssz_len;
                if (ssz > send - sp)
                    break;
                if (sid == 0x53ABu && ssz >= 1 && ssz <= 4) { /* SeekID */
                    uint8_t ib[4];
                    uint64_t k;
                    if (audio_read_at(r, sp, ib, (size_t)ssz)) {
                        target_id = 0;
                        for (k = 0; k < ssz; k++)
                            target_id = (target_id << 8) | ib[k];
                        has_id = 1;
                    }
                } else if (sid == 0x53ACu && ssz >= 1 && ssz <= 8) { /* SeekPosition */
                    uint8_t pb[8];
                    uint64_t k;
                    if (audio_read_at(r, sp, pb, (size_t)ssz)) {
                        target_pos = 0;
                        for (k = 0; k < ssz; k++)
                            target_pos = (target_pos << 8) | pb[k];
                        has_pos = 1;
                    }
                }
                sp += ssz;
            }
            if (has_id && has_pos && target_id == 0x1941A469u) {
                *out_rel_pos = target_pos;
                return 1;
            }
        }
        pos += sz;
    }
    return 0;
}

static void scan_mkv(AudioReader *r, AudioCover *best)
{
    uint64_t pos = 0, seg_data_start = 0, seg_end = r->size;
    int top_scanned = 0;

    /* Skip EBML header (0x1A45DFA3) and enter Segment (0x18538067) */
    while (pos < r->size && top_scanned < 8) {
        uint32_t id = 0;
        uint64_t sz = 0;
        size_t id_len = 0, sz_len = 0;
        int unk = 0;
        if (!ebml_read_id(r, pos, r->size, &id, &id_len))
            return;
        pos += id_len;
        if (!ebml_read_vint(r, pos, r->size, &sz, &sz_len, &unk))
            return;
        pos += sz_len;
        top_scanned++;

        if (id == 0x18538067u) { /* Segment */
            seg_data_start = pos;
            seg_end = (unk || sz > r->size - pos) ? r->size : (pos + sz);
            break;
        }
        if (unk || sz > r->size - pos)
            return;
        pos += sz;
    }

    if (seg_data_start == 0)
        return;

    /* Scan top-level Segment children (stop at first Cluster to stay instant on multi-GB MKVs) */
    pos = seg_data_start;
    top_scanned = 0;
    while (pos < seg_end && top_scanned < 32) {
        uint32_t id = 0;
        uint64_t sz = 0;
        size_t id_len = 0, sz_len = 0;
        int unk = 0;
        if (!ebml_read_id(r, pos, seg_end, &id, &id_len))
            break;
        pos += id_len;
        if (!ebml_read_vint(r, pos, seg_end, &sz, &sz_len, &unk))
            break;
        pos += sz_len;
        top_scanned++;

        if (id == 0x1941A469u && !unk && sz <= seg_end - pos) {
            scan_mkv_attachments(r, pos, pos + sz, best);
            return;
        } else if (id == 0x114D9B74u && !unk && sz <= seg_end - pos) {
            /* SeekHead: jump directly to Attachments even if it's at the end of a huge MKV */
            uint64_t att_rel = 0;
            if (find_mkv_attachments_in_seekhead(r, pos, pos + sz, &att_rel)) {
                uint64_t att_pos = seg_data_start + att_rel;
                uint32_t aid = 0;
                uint64_t asz = 0;
                size_t aid_len = 0, asz_len = 0;
                int aunk = 0;
                if (att_pos < seg_end &&
                    ebml_read_id(r, att_pos, seg_end, &aid, &aid_len) &&
                    aid == 0x1941A469u &&
                    ebml_read_vint(r, att_pos + aid_len, seg_end, &asz, &asz_len, &aunk) &&
                    !aunk && asz <= seg_end - (att_pos + aid_len + asz_len)) {
                    scan_mkv_attachments(r, att_pos + aid_len + asz_len,
                                         att_pos + aid_len + asz_len + asz, best);
                    return;
                }
            }
        } else if (id == 0x1F43B675u) {
            /* Cluster: media payload begins; stop linear scan */
            break;
        }

        if (unk || sz > seg_end - pos)
            break;
        pos += sz;
    }
}

/* -------------------------------------------------------------------------
 * Dispatcher & Susie entry points
 * ------------------------------------------------------------------------- */

static int extract_audio_cover(const IfCoverInput *in, AudioCover *best)
{
    AudioReader r;
    uint8_t hdr[16];
    size_t hlen;

    memset(best, 0, sizeof(*best));
    best->priority = -1;

    if (!audio_reader_open(&r, in))
        return SPI_FILE_READ_ERROR;

    hlen = (r.size < sizeof(hdr)) ? (size_t)r.size : sizeof(hdr);
    if (hlen >= 4 && audio_read_at(&r, 0, hdr, hlen)) {
        if (hlen >= 10 && hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
            scan_id3v2_at(&r, 0, r.size, best);
        } else if (memcmp(hdr, "fLaC", 4) == 0) {
            scan_flac(&r, best);
        } else if (memcmp(hdr, "OggS", 4) == 0) {
            scan_ogg(&r, best);
        } else if (hlen >= 16 && memcmp(hdr, ASF_HEADER_GUID, 16) == 0) {
            scan_wma(&r, best);
        } else if (hlen >= 12 && memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "WAVE", 4) == 0) {
            scan_wav(&r, best);
        } else if (hlen >= 12 && memcmp(hdr, "FORM", 4) == 0 &&
                   (memcmp(hdr + 8, "AIFF", 4) == 0 || memcmp(hdr + 8, "AIFC", 4) == 0)) {
            scan_aiff(&r, best);
        } else if (memcmp(hdr, "DSD ", 4) == 0) {
            scan_dsf(&r, best);
        } else if (memcmp(hdr, "wvpk", 4) == 0 || memcmp(hdr, "MAC ", 4) == 0 ||
                   memcmp(hdr, "MPCK", 4) == 0 || memcmp(hdr, "MP+", 3) == 0) {
            scan_apev2_footer(&r, best);
        } else if (hdr[0] == 0x1A && hdr[1] == 0x45 && hdr[2] == 0xDF && hdr[3] == 0xA3) {
            scan_mkv(&r, best);
        } else if (hlen >= 12 && memcmp(hdr + 4, "ftyp", 4) == 0) {
            scan_mp4_boxes(&r, 0, r.size, 0, 0, best);
        }
    }

    audio_reader_close(&r);
    return (best->data && best->size > 0) ? SPI_ALL_RIGHT : SPI_NOT_SUPPORT;
}

int ifcover_audio_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    AudioCover cov;
    int ret;

    if (!in || !lpInfo)
        return SPI_OTHER_ERROR;

    ret = extract_audio_cover(in, &cov);
    if (ret != SPI_ALL_RIGHT)
        return ret;

    ret = ifcover_decode_image_info(cov.data, cov.size, cov.hint, lpInfo);
    audio_cover_free(&cov);
    return ret;
}

int ifcover_audio_render(const IfCoverInput *in, int is_preview, HLOCAL *pHBInfo, HLOCAL *pHBm)
{
    AudioCover cov;
    IfCoverConfig cfg;
    int max_size, ret;

    if (!in || !pHBInfo || !pHBm)
        return SPI_OTHER_ERROR;

    ifcover_get_config(&cfg);
    max_size = is_preview ? cfg.max_preview_size : 0;

    ret = extract_audio_cover(in, &cov);
    if (ret != SPI_ALL_RIGHT)
        return ret;

    ret = ifcover_decode_image_dib(cov.data, cov.size, max_size, cov.hint, pHBInfo, pHBm);
    audio_cover_free(&cov);
    return ret;
}
