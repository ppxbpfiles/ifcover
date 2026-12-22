#include "zip_reader.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* -------------------------------------------------------------------------
 * Little-endian readers
 * ------------------------------------------------------------------------- */

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

/* -------------------------------------------------------------------------
 * Minimal, strict RFC 1951 raw DEFLATE decompressor
 * ------------------------------------------------------------------------- */

#define INF_MAX_BITS 15
#define INF_MAX_LIT  288
#define INF_MAX_DIST 32

typedef struct InfHuff {
    uint16_t count[INF_MAX_BITS + 1];
    uint16_t symbol[INF_MAX_LIT];
} InfHuff;

typedef struct InfState {
    const uint8_t *src;
    size_t         src_len;
    size_t         src_pos;
    uint32_t       bit_buf;
    int            bit_cnt;

    uint8_t       *dst;
    size_t         dst_cap;
    size_t         dst_pos;
} InfState;

static int inf_need_bits(InfState *s, int n)
{
    while (s->bit_cnt < n) {
        if (s->src_pos >= s->src_len)
            return 0;
        s->bit_buf |= (uint32_t)s->src[s->src_pos++] << s->bit_cnt;
        s->bit_cnt += 8;
    }
    return 1;
}

static int inf_read_bits(InfState *s, int n, uint32_t *out)
{
    if (n == 0) {
        *out = 0;
        return 1;
    }
    if (!inf_need_bits(s, n))
        return 0;
    *out = s->bit_buf & ((1u << n) - 1u);
    s->bit_buf >>= n;
    s->bit_cnt -= n;
    return 1;
}

static int inf_build_huff(InfHuff *h, const uint8_t *lengths, int num_syms)
{
    uint16_t offs[INF_MAX_BITS + 1];
    int i, left;

    memset(h->count, 0, sizeof(h->count));
    for (i = 0; i < num_syms; i++) {
        if (lengths[i] > INF_MAX_BITS)
            return 0;
        h->count[lengths[i]]++;
    }

    if (h->count[0] == num_syms)
        return 1; /* Empty table */

    left = 1;
    for (i = 1; i <= INF_MAX_BITS; i++) {
        left <<= 1;
        left -= h->count[i];
        if (left < 0)
            return 0; /* Oversubscribed */
    }

    offs[1] = 0;
    for (i = 1; i < INF_MAX_BITS; i++)
        offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);

    for (i = 0; i < num_syms; i++) {
        if (lengths[i] != 0)
            h->symbol[offs[lengths[i]]++] = (uint16_t)i;
    }
    return 1;
}

static int inf_decode_sym(InfState *s, const InfHuff *h, int *out_sym)
{
    int code = 0, first = 0, index = 0, len;
    for (len = 1; len <= INF_MAX_BITS; len++) {
        uint32_t bit = 0;
        int cnt;
        if (!inf_read_bits(s, 1, &bit))
            return 0;
        code |= (int)bit;
        cnt = h->count[len];
        if (code - cnt < first) {
            *out_sym = h->symbol[index + (code - first)];
            return 1;
        }
        index += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    return 0;
}

static int inf_decode_block(InfState *s, const InfHuff *lit_h, const InfHuff *dist_h)
{
    static const uint16_t len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t len_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577
    };
    static const uint8_t dist_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        int sym = 0;
        if (!inf_decode_sym(s, lit_h, &sym))
            return 0;
        if (sym < 256) {
            if (s->dst_pos >= s->dst_cap)
                return 0;
            s->dst[s->dst_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 1;
        } else {
            uint32_t extra = 0;
            size_t length, dist, k;
            int dsym = 0;

            sym -= 257;
            if (sym >= 29)
                return 0;
            if (!inf_read_bits(s, len_extra[sym], &extra))
                return 0;
            length = (size_t)len_base[sym] + (size_t)extra;

            if (!inf_decode_sym(s, dist_h, &dsym))
                return 0;
            if (dsym >= 30)
                return 0;
            if (!inf_read_bits(s, dist_extra[dsym], &extra))
                return 0;
            dist = (size_t)dist_base[dsym] + (size_t)extra;

            if (dist == 0 || dist > s->dst_pos || s->dst_pos + length > s->dst_cap)
                return 0;

            if (dist >= length) {
                memcpy(s->dst + s->dst_pos, s->dst + s->dst_pos - dist, length);
                s->dst_pos += length;
            } else {
                for (k = 0; k < length; k++) {
                    s->dst[s->dst_pos] = s->dst[s->dst_pos - dist];
                    s->dst_pos++;
                }
            }
        }
    }
}

static int raw_inflate(
    const uint8_t *src,
    size_t src_len,
    uint8_t *dst,
    size_t dst_cap,
    size_t *out_len)
{
    InfState st;
    int bfinal = 0;

    memset(&st, 0, sizeof(st));
    st.src = src;
    st.src_len = src_len;
    st.dst = dst;
    st.dst_cap = dst_cap;

    while (!bfinal) {
        uint32_t hdr_bfinal = 0, btype = 0;
        if (!inf_read_bits(&st, 1, &hdr_bfinal) ||
            !inf_read_bits(&st, 2, &btype))
            return 0;
        bfinal = (int)hdr_bfinal;

        if (btype == 0) {
            /* Stored (uncompressed) block */
            uint16_t len, nlen;
            st.bit_buf = 0;
            st.bit_cnt = 0;
            if (st.src_pos + 4 > st.src_len)
                return 0;
            len = rd16(st.src + st.src_pos);
            nlen = rd16(st.src + st.src_pos + 2);
            st.src_pos += 4;
            if ((uint16_t)(len ^ 0xFFFFu) != nlen)
                return 0;
            if (st.src_pos + len > st.src_len || st.dst_pos + len > st.dst_cap)
                return 0;
            memcpy(st.dst + st.dst_pos, st.src + st.src_pos, len);
            st.src_pos += len;
            st.dst_pos += len;
        } else if (btype == 1) {
            /* Fixed Huffman codes */
            uint8_t lengths[INF_MAX_LIT];
            InfHuff lit_h, dist_h;
            int i;
            for (i = 0; i <= 143; i++) lengths[i] = 8;
            for (; i <= 255; i++) lengths[i] = 9;
            for (; i <= 279; i++) lengths[i] = 7;
            for (; i <= 287; i++) lengths[i] = 8;
            if (!inf_build_huff(&lit_h, lengths, 288))
                return 0;
            for (i = 0; i < 32; i++) lengths[i] = 5;
            if (!inf_build_huff(&dist_h, lengths, 32))
                return 0;
            if (!inf_decode_block(&st, &lit_h, &dist_h))
                return 0;
        } else if (btype == 2) {
            /* Dynamic Huffman codes */
            static const uint8_t cl_order[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            uint32_t hlit = 0, hdist = 0, hclen = 0;
            uint8_t cl_lens[19];
            uint8_t all_lens[INF_MAX_LIT + INF_MAX_DIST];
            InfHuff cl_h, lit_h, dist_h;
            int nlit, ndist, ncl, total, idx, i;

            if (!inf_read_bits(&st, 5, &hlit) ||
                !inf_read_bits(&st, 5, &hdist) ||
                !inf_read_bits(&st, 4, &hclen))
                return 0;
            nlit = (int)hlit + 257;
            ndist = (int)hdist + 1;
            ncl = (int)hclen + 4;
            if (nlit > 286 || ndist > 30)
                return 0;

            memset(cl_lens, 0, sizeof(cl_lens));
            for (i = 0; i < ncl; i++) {
                uint32_t v = 0;
                if (!inf_read_bits(&st, 3, &v))
                    return 0;
                cl_lens[cl_order[i]] = (uint8_t)v;
            }
            if (!inf_build_huff(&cl_h, cl_lens, 19))
                return 0;

            total = nlit + ndist;
            idx = 0;
            while (idx < total) {
                int sym = 0;
                if (!inf_decode_sym(&st, &cl_h, &sym))
                    return 0;
                if (sym < 16) {
                    all_lens[idx++] = (uint8_t)sym;
                } else {
                    uint8_t val = 0;
                    uint32_t rep = 0;
                    int cnt = 0;
                    if (sym == 16) {
                        if (idx == 0 || !inf_read_bits(&st, 2, &rep))
                            return 0;
                        val = all_lens[idx - 1];
                        cnt = (int)rep + 3;
                    } else if (sym == 17) {
                        if (!inf_read_bits(&st, 3, &rep))
                            return 0;
                        val = 0;
                        cnt = (int)rep + 3;
                    } else if (sym == 18) {
                        if (!inf_read_bits(&st, 7, &rep))
                            return 0;
                        val = 0;
                        cnt = (int)rep + 11;
                    } else {
                        return 0;
                    }
                    if (idx + cnt > total)
                        return 0;
                    memset(all_lens + idx, val, (size_t)cnt);
                    idx += cnt;
                }
            }

            if (all_lens[256] == 0)
                return 0;
            if (!inf_build_huff(&lit_h, all_lens, nlit))
                return 0;
            if (!inf_build_huff(&dist_h, all_lens + nlit, ndist))
                return 0;
            if (!inf_decode_block(&st, &lit_h, &dist_h))
                return 0;
        } else {
            return 0;
        }
    }

    if (out_len)
        *out_len = st.dst_pos;
    return 1;
}

/* -------------------------------------------------------------------------
 * ZIP archive reader (disk or memory input)
 * ------------------------------------------------------------------------- */

struct ZipArchive {
    int            is_memory;
    HANDLE         hFile;
    const uint8_t *mem;
    uint64_t       base_offset;
    uint64_t       size;

    ZipEntry      *entries;
    size_t         num_entries;
};

static int zip_read_at(ZipArchive *z, uint64_t pos, void *buf, size_t len)
{
    if (len == 0)
        return 1;
    if (pos > z->size || len > z->size - pos)
        return 0;

    if (z->is_memory) {
        memcpy(buf, z->mem + pos, len);
        return 1;
    } else {
        LARGE_INTEGER li;
        size_t total = 0;
        uint8_t *p = (uint8_t *)buf;

        li.QuadPart = (LONGLONG)(z->base_offset + pos);
        if (!SetFilePointerEx(z->hFile, li, NULL, FILE_BEGIN))
            return 0;
        while (total < len) {
            DWORD chunk = (len - total > 0x1000000u) ? 0x1000000u : (DWORD)(len - total);
            DWORD got = 0;
            if (!ReadFile(z->hFile, p + total, chunk, &got, NULL) || got == 0)
                return 0;
            total += got;
        }
        return 1;
    }
}

static wchar_t *decode_zip_filename(const char *raw, size_t len, uint16_t flags)
{
    UINT cp = CP_UTF8;
    DWORD mb_flags = MB_ERR_INVALID_CHARS;
    int need;
    wchar_t *w;

    if (len == 0)
        return NULL;

    if (flags & 0x0800u) {
        /* Explicit UTF-8 flag */
        cp = CP_UTF8;
        mb_flags = 0;
    } else {
        /* Try strict UTF-8 first, then fall back to system ANSI (e.g. Shift-JIS) */
        need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw, (int)len, NULL, 0);
        if (need <= 0) {
            cp = CP_ACP;
            mb_flags = 0;
        }
    }

    need = MultiByteToWideChar(cp, mb_flags, raw, (int)len, NULL, 0);
    if (need <= 0)
        return NULL;
    w = (wchar_t *)malloc(((size_t)need + 1) * sizeof(wchar_t));
    if (!w)
        return NULL;
    if (MultiByteToWideChar(cp, mb_flags, raw, (int)len, w, need) <= 0) {
        free(w);
        return NULL;
    }
    w[need] = L'\0';
    return w;
}

int ifcover_zip_is_input(const IfCoverInput *in)
{
    uint8_t hdr[4];
    if (!in) return 0;

    if (in->is_memory) {
        if (!in->mem || in->mem_size < 4)
            return 0;
        memcpy(hdr, in->mem, 4);
    } else {
        HANDLE h;
        DWORD got = 0;
        if (!in->path || !in->path[0])
            return 0;
        h = CreateFileW(
            in->path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE)
            return 0;
        if (in->offset > 0) {
            LARGE_INTEGER li;
            li.QuadPart = (LONGLONG)in->offset;
            if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN)) {
                CloseHandle(h);
                return 0;
            }
        }
        if (!ReadFile(h, hdr, 4, &got, NULL) || got < 4) {
            CloseHandle(h);
            return 0;
        }
        CloseHandle(h);
    }

    return (hdr[0] == 'P' && hdr[1] == 'K' &&
            ((hdr[2] == 3 && hdr[3] == 4) || (hdr[2] == 5 && hdr[3] == 6)));
}

ZipArchive *ifcover_zip_open(const IfCoverInput *in)
{
    ZipArchive *z = NULL;
    uint8_t *tail = NULL;
    uint8_t *cd_buf = NULL;
    size_t tail_len;
    uint64_t tail_pos;
    int64_t eocd_rel = -1;
    uint64_t eocd_pos = 0;
    uint64_t cd_offset = 0;
    uint64_t cd_size = 0;
    uint64_t total_entries = 0;
    size_t pos, idx;

    if (!in)
        return NULL;

    z = (ZipArchive *)calloc(1, sizeof(ZipArchive));
    if (!z)
        return NULL;
    z->hFile = INVALID_HANDLE_VALUE;

    if (in->is_memory) {
        if (!in->mem || in->mem_size < 22)
            goto fail;
        z->is_memory = 1;
        z->mem = in->mem;
        z->size = (uint64_t)in->mem_size;
    } else {
        LARGE_INTEGER fsize;
        uint64_t offset;
        if (!in->path || !in->path[0])
            goto fail;
        z->hFile = CreateFileW(
            in->path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (z->hFile == INVALID_HANDLE_VALUE)
            goto fail;
        if (!GetFileSizeEx(z->hFile, &fsize) || fsize.QuadPart < 22)
            goto fail;
        offset = (in->offset > 0) ? (uint64_t)in->offset : 0ULL;
        if (offset >= (uint64_t)fsize.QuadPart ||
            (uint64_t)fsize.QuadPart - offset < 22)
            goto fail;
        z->base_offset = offset;
        z->size = (uint64_t)fsize.QuadPart - offset;
    }

    /* Quick magic check before scanning tail for EOCD */
    {
        uint8_t sig[4];
        if (!zip_read_at(z, 0, sig, 4) ||
            sig[0] != 'P' || sig[1] != 'K' ||
            !((sig[2] == 3 && sig[3] == 4) || (sig[2] == 5 && sig[3] == 6))) {
            goto fail;
        }
    }

    /* Read tail (up to 65557 bytes) to locate EOCD (0x06054b50) */
    tail_len = (z->size < 65557ULL) ? (size_t)z->size : 65557u;
    tail_pos = z->size - (uint64_t)tail_len;
    tail = (uint8_t *)malloc(tail_len);
    if (!tail || !zip_read_at(z, tail_pos, tail, tail_len))
        goto fail;

    for (pos = tail_len - 22; ; pos--) {
        if (rd32(tail + pos) == 0x06054b50u) {
            uint16_t comment_len = rd16(tail + pos + 20);
            if (pos + 22 + comment_len == tail_len) {
                eocd_rel = (int64_t)pos;
                break;
            }
        }
        if (pos == 0)
            break;
    }
    if (eocd_rel < 0)
        goto fail;

    /* Reject multi-disk archives */
    {
        uint16_t disk_no = rd16(tail + eocd_rel + 4);
        uint16_t cd_disk = rd16(tail + eocd_rel + 6);
        if (disk_no != 0 && disk_no != 0xFFFFu)
            goto fail;
        if (cd_disk != 0 && cd_disk != 0xFFFFu)
            goto fail;
    }

    eocd_pos = tail_pos + (uint64_t)eocd_rel;
    total_entries = rd16(tail + eocd_rel + 10);
    cd_size = rd32(tail + eocd_rel + 12);
    cd_offset = rd32(tail + eocd_rel + 16);

    /* Check ZIP64 EOCD Locator immediately preceding EOCD */
    if (eocd_pos >= 20 &&
        (total_entries == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_offset == 0xFFFFFFFFu)) {
        uint8_t loc[20];
        if (zip_read_at(z, eocd_pos - 20, loc, 20) && rd32(loc) == 0x07064b50u) {
            uint64_t z64_eocd_pos = rd64(loc + 8);
            uint32_t total_disks = rd32(loc + 16);
            uint8_t rec[56];
            if (total_disks > 1)
                goto fail;
            if (zip_read_at(z, z64_eocd_pos, rec, 56) && rd32(rec) == 0x06064b50u) {
                total_entries = rd64(rec + 32);
                cd_size = rd64(rec + 40);
                cd_offset = rd64(rec + 48);
            }
        }
    }

    free(tail);
    tail = NULL;

    if (total_entries == 0 || total_entries > 200000ULL)
        goto fail;
    if (cd_size == 0 || cd_size > 64ULL * 1024ULL * 1024ULL)
        goto fail;
    if (cd_offset > z->size || cd_size > z->size - cd_offset)
        goto fail;

    cd_buf = (uint8_t *)malloc((size_t)cd_size);
    if (!cd_buf || !zip_read_at(z, cd_offset, cd_buf, (size_t)cd_size))
        goto fail;

    z->entries = (ZipEntry *)calloc((size_t)total_entries, sizeof(ZipEntry));
    if (!z->entries)
        goto fail;

    pos = 0;
    idx = 0;
    while (pos + 46 <= (size_t)cd_size && idx < (size_t)total_entries) {
        uint16_t flags, method, fname_len, extra_len, cmt_len;
        uint64_t comp_sz, uncomp_sz, lhdr_off;
        uint32_t ext_attr;
        wchar_t *wname;
        size_t wlen;

        if (rd32(cd_buf + pos) != 0x02014b50u)
            break;

        flags = rd16(cd_buf + pos + 8);
        method = rd16(cd_buf + pos + 10);
        comp_sz = rd32(cd_buf + pos + 20);
        uncomp_sz = rd32(cd_buf + pos + 24);
        fname_len = rd16(cd_buf + pos + 28);
        extra_len = rd16(cd_buf + pos + 30);
        cmt_len = rd16(cd_buf + pos + 32);
        ext_attr = rd32(cd_buf + pos + 38);
        lhdr_off = rd32(cd_buf + pos + 42);

        if (pos + 46 + fname_len + extra_len + cmt_len > (size_t)cd_size)
            break;

        /* Parse ZIP64 extra field (header ID 0x0001) if needed */
        if (uncomp_sz == 0xFFFFFFFFu || comp_sz == 0xFFFFFFFFu || lhdr_off == 0xFFFFFFFFu) {
            const uint8_t *ex = cd_buf + pos + 46 + fname_len;
            size_t ex_pos = 0;
            while (ex_pos + 4 <= extra_len) {
                uint16_t hid = rd16(ex + ex_pos);
                uint16_t hsz = rd16(ex + ex_pos + 2);
                ex_pos += 4;
                if (ex_pos + hsz > extra_len)
                    break;
                if (hid == 0x0001u) {
                    size_t p64 = 0;
                    if (uncomp_sz == 0xFFFFFFFFu && p64 + 8 <= hsz) {
                        uncomp_sz = rd64(ex + ex_pos + p64);
                        p64 += 8;
                    }
                    if (comp_sz == 0xFFFFFFFFu && p64 + 8 <= hsz) {
                        comp_sz = rd64(ex + ex_pos + p64);
                        p64 += 8;
                    }
                    if (lhdr_off == 0xFFFFFFFFu && p64 + 8 <= hsz) {
                        lhdr_off = rd64(ex + ex_pos + p64);
                        p64 += 8;
                    }
                    break;
                }
                ex_pos += hsz;
            }
        }

        wname = decode_zip_filename((const char *)(cd_buf + pos + 46), fname_len, flags);
        if (wname && wname[0]) {
            wlen = wcslen(wname);
            z->entries[idx].path = wname;
            z->entries[idx].local_hdr_offset = lhdr_off;
            z->entries[idx].comp_size = comp_sz;
            z->entries[idx].uncomp_size = uncomp_sz;
            z->entries[idx].method = method;
            z->entries[idx].flags = flags;
            z->entries[idx].is_encrypted = (flags & 0x0001u) ? 1 : 0;
            z->entries[idx].is_dir =
                (wname[wlen - 1] == L'/' || wname[wlen - 1] == L'\\' ||
                 (ext_attr & 0x10u) != 0) ? 1 : 0;
            idx++;
        } else {
            free(wname);
        }

        pos += 46 + (size_t)fname_len + (size_t)extra_len + (size_t)cmt_len;
    }

    free(cd_buf);
    z->num_entries = idx;
    if (z->num_entries == 0)
        goto fail;

    return z;

fail:
    free(tail);
    free(cd_buf);
    ifcover_zip_close(z);
    return NULL;
}

void ifcover_zip_close(ZipArchive *z)
{
    size_t i;
    if (!z)
        return;
    if (z->entries) {
        for (i = 0; i < z->num_entries; i++)
            free(z->entries[i].path);
        free(z->entries);
    }
    if (!z->is_memory && z->hFile != INVALID_HANDLE_VALUE)
        CloseHandle(z->hFile);
    free(z);
}

size_t ifcover_zip_num_entries(const ZipArchive *z)
{
    return z ? z->num_entries : 0;
}

const ZipEntry *ifcover_zip_get_entry(const ZipArchive *z, size_t index)
{
    if (!z || index >= z->num_entries)
        return NULL;
    return &z->entries[index];
}

int ifcover_zip_extract(
    ZipArchive *z,
    size_t index,
    size_t max_bytes,
    uint8_t **out_buf,
    size_t *out_size)
{
    const ZipEntry *e;
    uint8_t lhdr[30];
    uint16_t lfname_len, lextra_len;
    uint64_t data_off;

    if (!z || index >= z->num_entries || !out_buf || !out_size)
        return 0;
    *out_buf = NULL;
    *out_size = 0;

    e = &z->entries[index];
    if (e->is_dir || e->is_encrypted)
        return 0;
    if (e->uncomp_size == 0 || e->uncomp_size > (uint64_t)max_bytes)
        return 0;
    if (e->method != 0 && e->method != 8)
        return 0; /* Unsupported compression method; caller may fall back to 7z.dll */

    if (!zip_read_at(z, e->local_hdr_offset, lhdr, 30))
        return 0;
    if (rd32(lhdr) != 0x04034b50u)
        return 0;

    lfname_len = rd16(lhdr + 26);
    lextra_len = rd16(lhdr + 28);
    data_off = e->local_hdr_offset + 30ULL + (uint64_t)lfname_len + (uint64_t)lextra_len;

    if (e->method == 0) {
        /* Store: read directly without decompression */
        uint8_t *buf;
        if (e->comp_size != e->uncomp_size && e->comp_size > 0)
            return 0;
        buf = (uint8_t *)malloc((size_t)e->uncomp_size);
        if (!buf)
            return 0;
        if (!zip_read_at(z, data_off, buf, (size_t)e->uncomp_size)) {
            free(buf);
            return 0;
        }
        *out_buf = buf;
        *out_size = (size_t)e->uncomp_size;
        return 1;
    } else {
        /* Deflate */
        uint8_t *comp_buf;
        uint8_t *out;
        size_t actual_len = 0;
        if (e->comp_size == 0 || e->comp_size > (uint64_t)max_bytes + 65536ULL)
            return 0;
        comp_buf = (uint8_t *)malloc((size_t)e->comp_size);
        if (!comp_buf)
            return 0;
        if (!zip_read_at(z, data_off, comp_buf, (size_t)e->comp_size)) {
            free(comp_buf);
            return 0;
        }
        out = (uint8_t *)malloc((size_t)e->uncomp_size);
        if (!out) {
            free(comp_buf);
            return 0;
        }
        if (!raw_inflate(comp_buf, (size_t)e->comp_size, out, (size_t)e->uncomp_size, &actual_len) ||
            actual_len == 0) {
            free(comp_buf);
            free(out);
            return 0;
        }
        free(comp_buf);
        *out_buf = out;
        *out_size = actual_len;
        return 1;
    }
}
