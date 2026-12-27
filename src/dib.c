#define COBJMACROS
#define INITGUID
#include "dib.h"
#include "config.h"
#include "turbojpeg.h"
#include <objbase.h>
#include <wincodec.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* -------------------------------------------------------------------------
 * Dynamic sibling Susie 00IN plugin fallback (no hardcoded plugin names)
 * ------------------------------------------------------------------------- */

typedef int (WINAPI *SpiGetPluginInfoFunc)(int infono, LPSTR buf, int buflen);
typedef int (WINAPI *SpiIsSupportedFunc)(LPCSTR filename, void *dw);
typedef int (WINAPI *SpiIsSupportedWFunc)(LPCWSTR filename, void *dw);
typedef int (WINAPI *SpiGetPictureFunc)(
    LPCSTR buf, LONG_PTR len, unsigned int flag,
    HLOCAL *pHBInfo, HLOCAL *pHBm,
    SUSIE_PROGRESS lpProgressCallback, LONG_PTR lData);
typedef int (WINAPI *SpiGetPictureWFunc)(
    LPCWSTR buf, LONG_PTR len, unsigned int flag,
    HLOCAL *pHBInfo, HLOCAL *pHBm,
    SUSIE_PROGRESS lpProgressCallback, LONG_PTR lData);
typedef int (WINAPI *SpiGetPictureInfoFunc)(
    LPCSTR buf, LONG_PTR len, unsigned int flag, PictureInfo *lpInfo);
typedef int (WINAPI *SpiGetPictureInfoWFunc)(
    LPCWSTR buf, LONG_PTR len, unsigned int flag, PictureInfo *lpInfo);

#define MAX_SIBLING_PLUGINS 64

typedef struct SiblingPlugin {
    HMODULE                mod;
    SpiIsSupportedFunc     is_supported_a;
    SpiIsSupportedWFunc    is_supported_w;
    SpiGetPictureFunc      get_picture;
    SpiGetPictureWFunc     get_picture_w;
    SpiGetPictureFunc      get_preview;
    SpiGetPictureWFunc     get_preview_w;
    SpiGetPictureInfoFunc  get_info;
    SpiGetPictureInfoWFunc get_info_w;
    char                   ext_filter[512];
    wchar_t                filename[MAX_PATH];
} SiblingPlugin;

static CRITICAL_SECTION g_sibling_cs;
static int g_sibling_cs_init = 0;
static int g_siblings_loaded = 0;
static SiblingPlugin g_siblings[MAX_SIBLING_PLUGINS];
static int g_num_siblings = 0;
static volatile LONG g_fallback_depth = 0;

void ifcover_dib_init(void)
{
    if (!g_sibling_cs_init) {
        InitializeCriticalSection(&g_sibling_cs);
        g_sibling_cs_init = 1;
    }
}

void ifcover_dib_shutdown(void)
{
    if (g_sibling_cs_init) {
        DeleteCriticalSection(&g_sibling_cs);
        g_sibling_cs_init = 0;
    }
}

static int is_jpeg_header(const uint8_t *data, size_t size)
{
    return (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF);
}

static int ext_list_contains_a(const char *filter, const char *ext_no_dot)
{
    const char *p = filter;
    size_t elen;
    if (!filter || !ext_no_dot || !ext_no_dot[0]) return 0;
    elen = strlen(ext_no_dot);
    while (*p) {
        const char *s;
        size_t slen;
        while (*p == ' ' || *p == ';' || *p == ',') p++;
        if (!*p) break;
        s = p;
        while (*p && *p != ';' && *p != ',' && *p != ' ') p++;
        slen = (size_t)(p - s);
        /* Strip leading "*." or "." */
        if (slen >= 2 && s[0] == '*' && s[1] == '.') { s += 2; slen -= 2; }
        else if (slen >= 1 && s[0] == '.') { s += 1; slen -= 1; }
        if (slen == elen && _strnicmp(s, ext_no_dot, elen) == 0)
            return 1;
    }
    return 0;
}

static int is_wildcard_or_container_filter(const char *filter)
{
    if (!filter || !filter[0])
        return 1;
    if (strcmp(filter, "*.*") == 0 || strcmp(filter, "*") == 0)
        return 1;
    /* Skip meta/archive plugins to avoid recursion or external-command loops */
    if (ext_list_contains_a(filter, "zip") ||
        ext_list_contains_a(filter, "rar") ||
        ext_list_contains_a(filter, "7z") ||
        ext_list_contains_a(filter, "pdf") ||
        ext_list_contains_a(filter, "epub"))
        return 1;
    return 0;
}

static int is_plugin_excluded_w(const wchar_t *filename, const wchar_t *exclude_list)
{
    const wchar_t *p = exclude_list;
    size_t flen, stem_len;
    const wchar_t *dot;

    if (!filename || !filename[0] || !exclude_list || !exclude_list[0])
        return 0;

    flen = wcslen(filename);
    dot = wcsrchr(filename, L'.');
    stem_len = dot ? (size_t)(dot - filename) : flen;

    while (*p) {
        const wchar_t *s, *e;
        size_t tlen;
        while (*p == L' ' || *p == L'\t' || *p == L';' || *p == L',') p++;
        if (!*p) break;
        s = p;
        while (*p && *p != L';' && *p != L',') p++;
        e = p;
        while (e > s && (e[-1] == L' ' || e[-1] == L'\t')) e--;
        tlen = (size_t)(e - s);
        if (tlen == 0) continue;
        if ((tlen == flen && _wcsnicmp(filename, s, tlen) == 0) ||
            (tlen == stem_len && _wcsnicmp(filename, s, tlen) == 0)) {
            return 1;
        }
    }
    return 0;
}

static void ensure_sibling_plugins_loaded(void)
{
    wchar_t dir[MAX_PATH * 2];
    wchar_t self_path[MAX_PATH * 2];
    wchar_t pattern[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    HANDLE hf;
    HMODULE self_mod;

    if (g_siblings_loaded)
        return;

    if (g_sibling_cs_init)
        EnterCriticalSection(&g_sibling_cs);
    if (g_siblings_loaded) {
        if (g_sibling_cs_init) LeaveCriticalSection(&g_sibling_cs);
        return;
    }
    g_siblings_loaded = 1;

    self_mod = ifcover_get_module();
    self_path[0] = L'\0';
    if (self_mod)
        GetModuleFileNameW(self_mod, self_path, (DWORD)(sizeof(self_path) / sizeof(self_path[0])));

    if (ifcover_get_plugin_dir(dir, (DWORD)(sizeof(dir) / sizeof(dir[0]))) == 0) {
        if (g_sibling_cs_init) LeaveCriticalSection(&g_sibling_cs);
        return;
    }

#ifdef _WIN64
    wcscpy(pattern, dir);
    wcscat(pattern, L"*.sph");
#else
    wcscpy(pattern, dir);
    wcscat(pattern, L"*.spi");
#endif

    hf = FindFirstFileW(pattern, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            wchar_t full[MAX_PATH * 2];
            HMODULE mod;
            SpiGetPluginInfoFunc get_pinfo;
            char ptype[32] = "";
            char pexts[512] = "";
            int already_loaded = 0;

            if (g_num_siblings >= MAX_SIBLING_PLUGINS)
                break;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            if (wcslen(dir) + wcslen(fd.cFileName) + 2 >= (sizeof(full) / sizeof(full[0])))
                continue;

            wcscpy(full, dir);
            wcscat(full, fd.cFileName);

            if (self_path[0] && _wcsicmp(full, self_path) == 0)
                continue;

            /* Avoid loading a second copy of ourselves via link/alias */
            mod = GetModuleHandleW(full);
            if (mod) {
                already_loaded = 1;
            } else {
                mod = LoadLibraryExW(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
                if (!mod)
                    mod = LoadLibraryW(full);
            }
            if (!mod)
                continue;
            if (mod == self_mod) {
                if (!already_loaded) FreeLibrary(mod);
                continue;
            }

            get_pinfo = (SpiGetPluginInfoFunc)GetProcAddress(mod, "GetPluginInfo");
            if (!get_pinfo || get_pinfo(0, ptype, sizeof(ptype)) < 4 || strcmp(ptype, "00IN") != 0) {
                if (!already_loaded) FreeLibrary(mod);
                continue;
            }

            pexts[0] = '\0';
            for (int infono = 2; infono < 64; infono += 2) {
                char seg[256];
                seg[0] = '\0';
                if (get_pinfo(infono, seg, sizeof(seg)) <= 0 || !seg[0])
                    break;
                if (pexts[0] && strlen(pexts) + 1 < sizeof(pexts) - 1)
                    strcat(pexts, ";");
                if (strlen(pexts) + strlen(seg) < sizeof(pexts) - 1)
                    strcat(pexts, seg);
                else
                    break;
            }
            if (is_wildcard_or_container_filter(pexts)) {
                if (!already_loaded) FreeLibrary(mod);
                continue;
            }

            {
                SiblingPlugin sp;
                memset(&sp, 0, sizeof(sp));
                sp.mod            = mod;
                sp.is_supported_a = (SpiIsSupportedFunc)GetProcAddress(mod, "IsSupported");
                sp.is_supported_w = (SpiIsSupportedWFunc)GetProcAddress(mod, "IsSupportedW");
                sp.get_picture    = (SpiGetPictureFunc)GetProcAddress(mod, "GetPicture");
                sp.get_picture_w  = (SpiGetPictureWFunc)GetProcAddress(mod, "GetPictureW");
                sp.get_preview    = (SpiGetPictureFunc)GetProcAddress(mod, "GetPreview");
                sp.get_preview_w  = (SpiGetPictureWFunc)GetProcAddress(mod, "GetPreviewW");
                sp.get_info       = (SpiGetPictureInfoFunc)GetProcAddress(mod, "GetPictureInfo");
                sp.get_info_w     = (SpiGetPictureInfoWFunc)GetProcAddress(mod, "GetPictureInfoW");
                memcpy(sp.ext_filter, pexts, sizeof(sp.ext_filter));
                sp.ext_filter[sizeof(sp.ext_filter) - 1] = '\0';
                wcsncpy(sp.filename, fd.cFileName, MAX_PATH - 1);
                sp.filename[MAX_PATH - 1] = L'\0';

                if (sp.get_picture && (sp.is_supported_w || sp.is_supported_a)) {
                    g_siblings[g_num_siblings++] = sp;
                } else if (!already_loaded) {
                    FreeLibrary(mod);
                }
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }

    if (g_sibling_cs_init)
        LeaveCriticalSection(&g_sibling_cs);
}

static void extract_ext_ascii(const wchar_t *hint_name, char *out_ext, size_t cap)
{
    const wchar_t *dot = NULL, *p = hint_name;
    out_ext[0] = '\0';
    if (!hint_name) return;
    while (*p) {
        if (*p == L'/' || *p == L'\\') dot = NULL;
        else if (*p == L'.') dot = p + 1;
        p++;
    }
    if (dot && dot[0]) {
        WideCharToMultiByte(CP_ACP, 0, dot, -1, out_ext, (int)cap, NULL, NULL);
    }
}

static int sibling_plugin_supports(
    const SiblingPlugin *sp,
    const wchar_t *hint_w,
    const char *hint_a,
    uint8_t hdr[2048])
{
    if (sp->is_supported_w)
        return sp->is_supported_w(hint_w, hdr) != 0;
    if (sp->is_supported_a)
        return sp->is_supported_a(hint_a, hdr) != 0;
    return 0;
}

static int susie_token_rank_w(const wchar_t *name, const wchar_t *list)
{
    const wchar_t *p;
    int rank = 0;
    size_t nlen;
    if (!name || !name[0] || !list || !list[0])
        return 0;
    nlen = wcslen(name);
    p = list;
    while (*p) {
        const wchar_t *tok;
        size_t tlen = 0;
        while (*p == L',' || *p == L';' || *p == L' ' || *p == L'\t') p++;
        if (!*p) break;
        tok = p;
        while (*p && *p != L',' && *p != L';') p++;
        tlen = (size_t)(p - tok);
        while (tlen > 0 && (tok[tlen - 1] == L' ' || tok[tlen - 1] == L'\t')) tlen--;
        if (tlen > 0) {
            rank++;
            if (tlen == nlen && _wcsnicmp(tok, name, tlen) == 0)
                return rank;
        }
    }
    return 0;
}

static int susie_find_ext_rule_w(const wchar_t *name, const wchar_t *rules, wchar_t *out, size_t cap)
{
    const wchar_t *p;
    size_t nlen;
    if (out && cap > 0) out[0] = L'\0';
    if (!name || !name[0] || !rules || !rules[0])
        return 0;
    nlen = wcslen(name);
    p = rules;
    while (*p) {
        const wchar_t *entry = p, *eq = NULL;
        size_t elen, klen;
        while (*p && *p != L'|') {
            if (*p == L'=' && !eq) eq = p;
            p++;
        }
        elen = (size_t)(p - entry);
        if (*p == L'|') p++;
        if (!eq || elen == 0) continue;
        while (entry < eq && (*entry == L' ' || *entry == L'\t')) entry++;
        klen = (size_t)(eq - entry);
        while (klen > 0 && (entry[klen - 1] == L' ' || entry[klen - 1] == L'\t')) klen--;
        if (klen == nlen && _wcsnicmp(entry, name, klen) == 0) {
            const wchar_t *val = eq + 1;
            size_t vlen = (size_t)((entry + (elen - (size_t)(entry - (eq - klen)))) - val);
            (void)vlen;
            {
                const wchar_t *vend = eq + 1;
                while (*vend && *vend != L'|') vend++;
                while (val < vend && (*val == L' ' || *val == L'\t')) val++;
                while (vend > val && (vend[-1] == L' ' || vend[-1] == L'\t')) vend--;
                if (vend > val) {
                    size_t copy_n = (size_t)(vend - val);
                    if (out && cap > 0) {
                        if (copy_n >= cap) copy_n = cap - 1;
                        memcpy(out, val, copy_n * sizeof(wchar_t));
                        out[copy_n] = L'\0';
                    }
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int susie_ext_matches_rule_w(const wchar_t *path, const wchar_t *rule)
{
    const wchar_t *dot = NULL, *p = path;
    const wchar_t *ext;
    size_t elen;
    if (!rule || !rule[0]) return 1;
    if (!path || !path[0]) return 0;
    while (*p) {
        if (*p == L'\\' || *p == L'/') dot = NULL;
        else if (*p == L'.') dot = p + 1;
        p++;
    }
    if (!dot || !dot[0]) return 0;
    ext = dot;
    elen = wcslen(ext);

    p = rule;
    while (*p) {
        const wchar_t *tok;
        size_t tlen;
        while (*p == L';' || *p == L',' || *p == L' ' || *p == L'\t') p++;
        if (!*p) break;
        tok = p;
        while (*p && *p != L';' && *p != L',' && *p != L' ' && *p != L'\t') p++;
        tlen = (size_t)(p - tok);
        if (tlen == 1 && tok[0] == L'*') return 1;
        if (tlen == 3 && tok[0] == L'*' && tok[1] == L'.' && tok[2] == L'*') return 1;
        if (tlen >= 2 && tok[0] == L'*' && tok[1] == L'.') { tok += 2; tlen -= 2; }
        else if (tlen >= 1 && tok[0] == L'.') { tok += 1; tlen -= 1; }
        if (tlen == elen && _wcsnicmp(tok, ext, elen) == 0)
            return 1;
    }
    return 0;
}

static int build_ordered_sibling_indices(const IfCoverConfig *cfg, int *order, int max_n)
{
    int n = g_num_siblings;
    int i, j;
    if (n > max_n) n = max_n;
    for (i = 0; i < n; i++) order[i] = i;

    for (i = 0; i < n; i++) {
        for (j = i + 1; j < n; j++) {
            int ia = order[i], ib = order[j];
            int ra = (cfg && cfg->susie_priority[0]) ? susie_token_rank_w(g_siblings[ia].filename, cfg->susie_priority) : 0;
            int rb = (cfg && cfg->susie_priority[0]) ? susie_token_rank_w(g_siblings[ib].filename, cfg->susie_priority) : 0;
            int swap = 0;
            if (ra > 0 && rb > 0) swap = (rb < ra);
            else if (rb > 0) swap = 1;
            else if (ra == 0 && rb == 0) swap = (_wcsicmp(g_siblings[ib].filename, g_siblings[ia].filename) < 0);
            if (swap) {
                order[i] = ib;
                order[j] = ia;
            }
        }
    }
    return n;
}

int ifcover_list_sibling_plugins(const IfCoverConfig *cfg, IfCoverSusieDesc *out, int max_out)
{
    int order[MAX_SIBLING_PLUGINS];
    int n, i;
    if (!out || max_out <= 0) return 0;
    ensure_sibling_plugins_loaded();
    n = build_ordered_sibling_indices(cfg, order, MAX_SIBLING_PLUGINS);
    if (n > max_out) n = max_out;
    for (i = 0; i < n; i++) {
        const SiblingPlugin *sp = &g_siblings[order[i]];
        IfCoverSusieDesc *d = &out[i];
        memset(d, 0, sizeof(*d));
        wcsncpy(d->name, sp->filename, MAX_PATH - 1);
        d->name[MAX_PATH - 1] = L'\0';
        MultiByteToWideChar(CP_ACP, 0, sp->ext_filter, -1, d->default_exts, 160);
        d->default_exts[159] = L'\0';
        if (cfg)
            susie_find_ext_rule_w(sp->filename, cfg->susie_ext_rules, d->custom_exts, 160);
        d->enabled = (cfg && is_plugin_excluded_w(sp->filename, cfg->susie_exclude)) ? 0 : 1;
    }
    return n;
}

static int try_sibling_plugins(
    const IfCoverConfig *cfg,
    const uint8_t *data,
    size_t size,
    int want_info_only,
    int max_size,
    const wchar_t *hint_name,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    uint8_t hdr[2048];
    const wchar_t *hw = (hint_name && hint_name[0]) ? hint_name : L"image.bin";
    char ha[260] = "image.bin";
    char ext_a[32] = "";
    int order[MAX_SIBLING_PLUGINS];
    int n_ord, pass, i;
    int ret = SPI_NOT_SUPPORT;

    if (InterlockedIncrement(&g_fallback_depth) > 1) {
        InterlockedDecrement(&g_fallback_depth);
        return SPI_NOT_SUPPORT;
    }

    ensure_sibling_plugins_loaded();
    if (g_num_siblings == 0) {
        InterlockedDecrement(&g_fallback_depth);
        return SPI_NOT_SUPPORT;
    }

    n_ord = build_ordered_sibling_indices(cfg, order, MAX_SIBLING_PLUGINS);
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, data, (size < sizeof(hdr)) ? size : sizeof(hdr));
    WideCharToMultiByte(CP_ACP, 0, hw, -1, ha, sizeof(ha), NULL, NULL);
    extract_ext_ascii(hw, ext_a, sizeof(ext_a));

    /* Pass 0: plugins whose custom/declared extension filter matches hint_name; Pass 1: remaining plugins */
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < n_ord; i++) {
            const SiblingPlugin *sp = &g_siblings[order[i]];
            wchar_t custom_rule[160];
            int has_rule = (cfg && susie_find_ext_rule_w(sp->filename, cfg->susie_ext_rules, custom_rule, 160));
            int ext_match;
            if (cfg && is_plugin_excluded_w(sp->filename, cfg->susie_exclude))
                continue;
            if (has_rule) {
                if (!susie_ext_matches_rule_w(hw, custom_rule))
                    continue;
                ext_match = 1;
            } else {
                ext_match = (ext_a[0] != '\0') && ext_list_contains_a(sp->ext_filter, ext_a);
            }
            if ((pass == 0 && !ext_match) || (pass == 1 && ext_match))
                continue;

            if (!sibling_plugin_supports(sp, hw, ha, hdr))
                continue;

            if (want_info_only) {
                if (sp->get_info) {
                    int r = sp->get_info((LPCSTR)data, (LONG_PTR)size, SPI_INPUT_MEMORY, lpInfo);
                    if (r == SPI_ALL_RIGHT && lpInfo->width > 0 && lpInfo->height > 0) {
                        ret = SPI_ALL_RIGHT;
                        goto done;
                    }
                }
            } else {
                int r = SPI_NOT_SUPPORT;
                if (max_size > 0 && sp->get_preview) {
                    *pHBInfo = NULL;
                    *pHBm = NULL;
                    r = sp->get_preview(
                        (LPCSTR)data, (LONG_PTR)size, SPI_INPUT_MEMORY,
                        pHBInfo, pHBm, NULL, 0);
                    if (r == SPI_ALL_RIGHT && *pHBInfo && *pHBm) {
                        ret = SPI_ALL_RIGHT;
                        goto done;
                    }
                    if (*pHBInfo) { LocalFree(*pHBInfo); *pHBInfo = NULL; }
                    if (*pHBm)    { LocalFree(*pHBm);    *pHBm = NULL; }
                }
                if (sp->get_picture) {
                    *pHBInfo = NULL;
                    *pHBm = NULL;
                    r = sp->get_picture(
                        (LPCSTR)data, (LONG_PTR)size, SPI_INPUT_MEMORY,
                        pHBInfo, pHBm, NULL, 0);
                    if (r == SPI_ALL_RIGHT && *pHBInfo && *pHBm) {
                        ret = SPI_ALL_RIGHT;
                        goto done;
                    }
                    if (*pHBInfo) { LocalFree(*pHBInfo); *pHBInfo = NULL; }
                    if (*pHBm)    { LocalFree(*pHBm);    *pHBm = NULL; }
                }
            }
        }
    }

done:
    InterlockedDecrement(&g_fallback_depth);
    return ret;
}

/* -------------------------------------------------------------------------
 * Optional ImageMagick external process fallback (stdin -> stdout BMP3 pipe)
 * ------------------------------------------------------------------------- */

static int resolve_im_exe(const wchar_t *spec, wchar_t *out, DWORD cap)
{
    wchar_t dir[MAX_PATH * 2];
    int has_sep;

    if (!spec || !spec[0] || !out || cap < 4)
        return 0;

    has_sep = (wcschr(spec, L'\\') != NULL || wcschr(spec, L'/') != NULL || wcschr(spec, L':') != NULL);
    if (has_sep) {
        /* Explicit absolute or relative path */
        if (spec[0] != L'\\' && spec[0] != L'/' && wcschr(spec, L':') == NULL) {
            if (ifcover_get_plugin_dir(dir, (DWORD)(sizeof(dir) / sizeof(dir[0]))) > 0 &&
                wcslen(dir) + wcslen(spec) + 1 < cap) {
                wcscpy(out, dir);
                wcscat(out, spec);
                if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES)
                    return 1;
            }
        }
        if (wcslen(spec) < cap && GetFileAttributesW(spec) != INVALID_FILE_ATTRIBUTES) {
            wcscpy(out, spec);
            return 1;
        }
        return 0;
    }

    /* Filename only (e.g. magick.exe): plugin dir -> plugin\tools -> parent dir -> PATH */
    if (ifcover_get_plugin_dir(dir, (DWORD)(sizeof(dir) / sizeof(dir[0]))) > 0) {
        if (wcslen(dir) + wcslen(spec) + 1 < cap) {
            wcscpy(out, dir);
            wcscat(out, spec);
            if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES)
                return 1;
        }
        if (wcslen(dir) + 6 + wcslen(spec) + 1 < cap) {
            wcscpy(out, dir);
            wcscat(out, L"tools\\");
            wcscat(out, spec);
            if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES)
                return 1;
        }
        if (wcslen(dir) + 3 + wcslen(spec) + 1 < cap) {
            wcscpy(out, dir);
            wcscat(out, L"..\\");
            wcscat(out, spec);
            if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES)
                return 1;
        }
    }

    /* Search PATH environment variable explicitly (avoid SearchPathW's CWD lookup) */
    {
        DWORD plen = GetEnvironmentVariableW(L"PATH", NULL, 0);
        if (plen > 0 && plen < 65536) {
            wchar_t *pbuf = (wchar_t *)malloc((size_t)(plen + 1) * sizeof(wchar_t));
            if (pbuf) {
                if (GetEnvironmentVariableW(L"PATH", pbuf, plen + 1) > 0) {
                    wchar_t *cur = pbuf;
                    while (*cur) {
                        wchar_t *semi = wcschr(cur, L';');
                        size_t dlen;
                        if (semi) *semi = L'\0';
                        while (*cur == L' ' || *cur == L'"') cur++;
                        dlen = wcslen(cur);
                        while (dlen > 0 && (cur[dlen - 1] == L' ' || cur[dlen - 1] == L'"'))
                            cur[--dlen] = L'\0';
                        if (dlen > 0 && !(dlen == 1 && cur[0] == L'.')) {
                            size_t need_slash = (cur[dlen - 1] != L'\\' && cur[dlen - 1] != L'/') ? 1 : 0;
                            if (dlen + need_slash + wcslen(spec) + 1 < cap) {
                                wcscpy(out, cur);
                                if (need_slash) wcscat(out, L"\\");
                                wcscat(out, spec);
                                if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) {
                                    free(pbuf);
                                    return 1;
                                }
                            }
                        }
                        if (!semi) break;
                        cur = semi + 1;
                    }
                }
                free(pbuf);
            }
        }
    }
    return 0;
}

static void detect_im_ext(const uint8_t *data, size_t size, const wchar_t *hint_name, wchar_t *out, size_t cap)
{
    out[0] = L'\0';
    if (size >= 12) {
        if (memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0) { wcsncpy(out, L"webp", cap - 1); return; }
        if (memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0)                       { wcsncpy(out, L"png",  cap - 1); return; }
        if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF)           { wcsncpy(out, L"jpg",  cap - 1); return; }
        if (memcmp(data, "GIF8", 4) == 0)                                     { wcsncpy(out, L"gif",  cap - 1); return; }
        if (data[0] == 'B' && data[1] == 'M')                                 { wcsncpy(out, L"bmp",  cap - 1); return; }
        if (memcmp(data, "8BPS", 4) == 0)                                     { wcsncpy(out, L"psd",  cap - 1); return; }
        if ((data[0] == 0xFF && data[1] == 0x0A) ||
            memcmp(data, "\x00\x00\x00\x0CJXL ", 8) == 0)                     { wcsncpy(out, L"jxl",  cap - 1); return; }
        if (memcmp(data + 4, "ftyp", 4) == 0) {
            if (memcmp(data + 8, "crx ", 4) == 0) {
                wcsncpy(out, L"cr3", cap - 1); return;
            }
            if (memcmp(data + 8, "avif", 4) == 0 || memcmp(data + 8, "avis", 4) == 0) {
                wcsncpy(out, L"avif", cap - 1); return;
            }
            wcsncpy(out, L"heic", cap - 1); return;
        }
    }

    if (hint_name && hint_name[0]) {
        const wchar_t *dot = NULL, *p = hint_name;
        while (*p) {
            if (*p == L'/' || *p == L'\\') dot = NULL;
            else if (*p == L'.') dot = p + 1;
            p++;
        }
        if (dot && dot[0] && _wcsicmp(dot, L"bin") != 0) {
            size_t o = 0;
            while (dot[o] && o + 1 < cap && o < 8) {
                wchar_t c = dot[o];
                if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) {
                    out[o++] = c;
                } else if (c >= L'A' && c <= L'Z') {
                    out[o++] = (wchar_t)(c - L'A' + L'a');
                } else {
                    out[0] = L'\0';
                    return;
                }
            }
            out[o] = L'\0';
        }
    }
}

static void append_w(wchar_t *dst, size_t cap, size_t *pos, const wchar_t *src)
{
    while (*src && *pos + 1 < cap)
        dst[(*pos)++] = *src++;
    dst[*pos] = L'\0';
}

static void build_im_cmdline(
    const wchar_t *exe_path,
    const wchar_t *tmpl,
    const wchar_t *ext_w,
    int max_size,
    wchar_t *out,
    size_t cap)
{
    size_t pos = 0;
    const wchar_t *p = tmpl;
    wchar_t in_tok[32];
    wchar_t resize_tok[64];
    wchar_t max_tok[32];

    if (ext_w && ext_w[0])
        swprintf(in_tok, 32, L"%ls:-[0]", ext_w);
    else
        wcscpy(in_tok, L"-[0]");

    if (max_size > 0) {
        swprintf(resize_tok, 64, L"-thumbnail \"%dx%d>\"", max_size, max_size);
        swprintf(max_tok, 32, L"%d", max_size);
    } else {
        resize_tok[0] = L'\0';
        wcscpy(max_tok, L"0");
    }

    append_w(out, cap, &pos, L"\"");
    append_w(out, cap, &pos, exe_path);
    append_w(out, cap, &pos, L"\" ");

    while (*p && pos + 1 < cap) {
        if (wcsncmp(p, L"{in}", 4) == 0) {
            append_w(out, cap, &pos, in_tok);
            p += 4;
        } else if (wcsncmp(p, L"{ext}", 5) == 0) {
            append_w(out, cap, &pos, ext_w ? ext_w : L"");
            p += 5;
        } else if (wcsncmp(p, L"{resize}", 8) == 0) {
            append_w(out, cap, &pos, resize_tok);
            p += 8;
        } else if (wcsncmp(p, L"{max}", 5) == 0) {
            append_w(out, cap, &pos, max_tok);
            p += 5;
        } else {
            out[pos++] = *p++;
            out[pos] = L'\0';
        }
    }
}

typedef struct ImWriterCtx {
    HANDLE         hPipe;
    const uint8_t *data;
    size_t         size;
} ImWriterCtx;

static DWORD WINAPI im_writer_thread(LPVOID param)
{
    ImWriterCtx *ctx = (ImWriterCtx *)param;
    size_t sent = 0;
    while (sent < ctx->size) {
        DWORD chunk = ((ctx->size - sent) > 65536) ? 65536 : (DWORD)(ctx->size - sent);
        DWORD written = 0;
        if (!WriteFile(ctx->hPipe, ctx->data + sent, chunk, &written, NULL) || written == 0)
            break;
        sent += written;
    }
    CloseHandle(ctx->hPipe);
    return 0;
}

typedef struct ImReaderCtx {
    HANDLE   hPipe;
    uint8_t *buf;
    size_t   size;
    size_t   cap;
    size_t   max_bytes;
    int      overflow;
} ImReaderCtx;

static DWORD WINAPI im_reader_thread(LPVOID param)
{
    ImReaderCtx *ctx = (ImReaderCtx *)param;
    uint8_t tmp[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(ctx->hPipe, tmp, sizeof(tmp), &got, NULL) || got == 0)
            break;
        if (ctx->size + got > ctx->max_bytes) {
            ctx->overflow = 1;
            break;
        }
        if (ctx->size + got > ctx->cap) {
            size_t nc = ctx->cap ? ctx->cap * 2 : 131072;
            while (nc < ctx->size + got) nc *= 2;
            if (nc > ctx->max_bytes) nc = ctx->max_bytes;
            uint8_t *nb = (uint8_t *)realloc(ctx->buf, nc);
            if (!nb) {
                ctx->overflow = 1;
                break;
            }
            ctx->buf = nb;
            ctx->cap = nc;
        }
        memcpy(ctx->buf + ctx->size, tmp, got);
        ctx->size += got;
    }
    CloseHandle(ctx->hPipe);
    return 0;
}

static int parse_bmp_to_susie(
    const uint8_t *bmp,
    size_t bmp_len,
    int want_info_only,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    const BITMAPFILEHEADER *bfh;
    const BITMAPINFOHEADER *bih;
    int w, h, top_down, bpp;
    size_t src_stride, need_bytes;
    const uint8_t *pixels;

    if (!bmp || bmp_len < sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER))
        return SPI_NOT_SUPPORT;

    bfh = (const BITMAPFILEHEADER *)bmp;
    bih = (const BITMAPINFOHEADER *)(bmp + sizeof(BITMAPFILEHEADER));
    if (bfh->bfType != 0x4D42 /* 'BM' */)
        return SPI_NOT_SUPPORT;
    if (bih->biSize < sizeof(BITMAPINFOHEADER) || bih->biCompression != BI_RGB)
        return SPI_NOT_SUPPORT;

    w = bih->biWidth;
    h = bih->biHeight;
    top_down = (h < 0);
    if (h < 0) h = -h;
    bpp = bih->biBitCount;

    if (w <= 0 || h <= 0 || w > 32768 || h > 32768 || (bpp != 24 && bpp != 32))
        return SPI_NOT_SUPPORT;

    if (want_info_only) {
        memset(lpInfo, 0, sizeof(*lpInfo));
        lpInfo->width = w;
        lpInfo->height = h;
        lpInfo->colorDepth = 24;
        return SPI_ALL_RIGHT;
    }

    src_stride = (size_t)(((uint64_t)w * (uint64_t)(bpp / 8) + 3ULL) & ~3ULL);
    if ((uint64_t)src_stride * (uint64_t)h > (256ULL * 1024ULL * 1024ULL))
        return SPI_NO_MEMORY;
    need_bytes = src_stride * (size_t)h;
    if (bfh->bfOffBits >= bmp_len || need_bytes > bmp_len - bfh->bfOffBits)
        return SPI_OUT_OF_ORDER;

    pixels = bmp + bfh->bfOffBits;

    if (bpp == 24 && !top_down) {
        /* Already bottom-up 24bpp BI_RGB: copy directly into Susie HLOCALs */
        HLOCAL hInfo = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, sizeof(BITMAPINFOHEADER));
        HLOCAL hBm = LocalAlloc(LMEM_MOVEABLE, need_bytes);
        BITMAPINFO *dst_bmi;
        uint8_t *dst_bits;
        if (!hInfo || !hBm) {
            if (hInfo) LocalFree(hInfo);
            if (hBm) LocalFree(hBm);
            return SPI_NO_MEMORY;
        }
        dst_bmi = (BITMAPINFO *)LocalLock(hInfo);
        dst_bits = (uint8_t *)LocalLock(hBm);
        if (!dst_bmi || !dst_bits) {
            if (dst_bmi) LocalUnlock(hInfo);
            if (dst_bits) LocalUnlock(hBm);
            LocalFree(hInfo);
            LocalFree(hBm);
            return SPI_MEMORY_ERROR;
        }
        dst_bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        dst_bmi->bmiHeader.biWidth = w;
        dst_bmi->bmiHeader.biHeight = h;
        dst_bmi->bmiHeader.biPlanes = 1;
        dst_bmi->bmiHeader.biBitCount = 24;
        dst_bmi->bmiHeader.biCompression = BI_RGB;
        dst_bmi->bmiHeader.biSizeImage = (DWORD)need_bytes;
        memcpy(dst_bits, pixels, need_bytes);
        LocalUnlock(hInfo);
        LocalUnlock(hBm);
        *pHBInfo = hInfo;
        *pHBm = hBm;
        return SPI_ALL_RIGHT;
    }

    if (bpp == 24 && top_down)
        return ifcover_dib_from_bgr24_topdown(pixels, w, h, (int)src_stride, pHBInfo, pHBm);

    /* 32bpp -> bottom-up 24bpp */
    {
        size_t dst_stride = (size_t)(((uint64_t)w * 3ULL + 3ULL) & ~3ULL);
        size_t dst_bytes = dst_stride * (size_t)h;
        HLOCAL hInfo = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, sizeof(BITMAPINFOHEADER));
        HLOCAL hBm = LocalAlloc(LMEM_MOVEABLE, dst_bytes);
        BITMAPINFO *dst_bmi;
        uint8_t *dst_bits;
        int y, x;
        if (!hInfo || !hBm) {
            if (hInfo) LocalFree(hInfo);
            if (hBm) LocalFree(hBm);
            return SPI_NO_MEMORY;
        }
        dst_bmi = (BITMAPINFO *)LocalLock(hInfo);
        dst_bits = (uint8_t *)LocalLock(hBm);
        dst_bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        dst_bmi->bmiHeader.biWidth = w;
        dst_bmi->bmiHeader.biHeight = h;
        dst_bmi->bmiHeader.biPlanes = 1;
        dst_bmi->bmiHeader.biBitCount = 24;
        dst_bmi->bmiHeader.biCompression = BI_RGB;
        dst_bmi->bmiHeader.biSizeImage = (DWORD)dst_bytes;
        for (y = 0; y < h; y++) {
            int sy = top_down ? (h - 1 - y) : y;
            const uint8_t *sr = pixels + (size_t)sy * src_stride;
            uint8_t *dr = dst_bits + (size_t)y * dst_stride;
            for (x = 0; x < w; x++) {
                dr[x * 3 + 0] = sr[x * 4 + 0];
                dr[x * 3 + 1] = sr[x * 4 + 1];
                dr[x * 3 + 2] = sr[x * 4 + 2];
            }
            if (dst_stride > (size_t)w * 3)
                memset(dr + (size_t)w * 3, 0, dst_stride - (size_t)w * 3);
        }
        LocalUnlock(hInfo);
        LocalUnlock(hBm);
        *pHBInfo = hInfo;
        *pHBm = hBm;
        return SPI_ALL_RIGHT;
    }
}

static int try_imagemagick(
    const IfCoverConfig *cfg,
    const uint8_t *data,
    size_t size,
    int want_info_only,
    int max_size,
    const wchar_t *hint_name,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    wchar_t exe_path[MAX_PATH * 2];
    wchar_t ext_w[16];
    wchar_t cmdline[1536];
    SECURITY_ATTRIBUTES sa;
    HANDLE hInRd = NULL, hInWr = NULL;
    HANDLE hOutRd = NULL, hOutWr = NULL;
    HANDLE hNul = INVALID_HANDLE_VALUE;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ImWriterCtx wctx;
    ImReaderCtx rctx;
    HANDLE hWrThread = NULL, hRdThread = NULL;
    DWORD wait_res, exit_code = 1;
    int ret = SPI_NOT_SUPPORT;

    if (!cfg || !cfg->use_imagemagick)
        return SPI_NOT_SUPPORT;
    if (!resolve_im_exe(cfg->im_exe, exe_path, (DWORD)(sizeof(exe_path) / sizeof(exe_path[0]))))
        return SPI_NOT_SUPPORT;

    detect_im_ext(data, size, hint_name, ext_w, sizeof(ext_w) / sizeof(ext_w[0]));
    build_im_cmdline(
        exe_path, cfg->im_args, ext_w,
        want_info_only ? 0 : max_size,
        cmdline, sizeof(cmdline) / sizeof(cmdline[0]));

    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&hInRd, &hInWr, &sa, 0))
        return SPI_OTHER_ERROR;
    SetHandleInformation(hInWr, HANDLE_FLAG_INHERIT, 0);

    if (!CreatePipe(&hOutRd, &hOutWr, &sa, 0)) {
        CloseHandle(hInRd); CloseHandle(hInWr);
        return SPI_OTHER_ERROR;
    }
    SetHandleInformation(hOutRd, HANDLE_FLAG_INHERIT, 0);

    hNul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = hInRd;
    si.hStdOutput = hOutWr;
    si.hStdError = (hNul != INVALID_HANDLE_VALUE) ? hNul : hOutWr;

    if (!CreateProcessW(exe_path, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(hInRd); CloseHandle(hInWr);
        CloseHandle(hOutRd); CloseHandle(hOutWr);
        if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
        return SPI_NOT_SUPPORT;
    }

    /* Close child-side pipe ends in parent so EOF propagates cleanly */
    CloseHandle(hInRd);
    CloseHandle(hOutWr);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);

    wctx.hPipe = hInWr;
    wctx.data = data;
    wctx.size = size;

    memset(&rctx, 0, sizeof(rctx));
    rctx.hPipe = hOutRd;
    rctx.max_bytes = 64ULL * 1024ULL * 1024ULL;

    hWrThread = CreateThread(NULL, 0, im_writer_thread, &wctx, 0, NULL);
    hRdThread = CreateThread(NULL, 0, im_reader_thread, &rctx, 0, NULL);
    if (!hWrThread || !hRdThread) {
        TerminateProcess(pi.hProcess, 1);
        if (hWrThread) { WaitForSingleObject(hWrThread, 2000); CloseHandle(hWrThread); } else CloseHandle(hInWr);
        if (hRdThread) { WaitForSingleObject(hRdThread, 2000); CloseHandle(hRdThread); } else CloseHandle(hOutRd);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        free(rctx.buf);
        return SPI_NO_MEMORY;
    }

    wait_res = WaitForSingleObject(pi.hProcess, (DWORD)cfg->im_timeout_ms);
    if (wait_res != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
    } else {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    }

    WaitForSingleObject(hRdThread, 2000);
    WaitForSingleObject(hWrThread, 2000);
    CloseHandle(hRdThread);
    CloseHandle(hWrThread);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (wait_res == WAIT_OBJECT_0 && exit_code == 0 && !rctx.overflow && rctx.buf && rctx.size > 0) {
        ret = parse_bmp_to_susie(rctx.buf, rctx.size, want_info_only, lpInfo, pHBInfo, pHBm);
    }

    free(rctx.buf);
    return ret;
}

static int run_fallbacks(
    const uint8_t *data,
    size_t size,
    int want_info_only,
    int max_size,
    const wchar_t *hint_name,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    int ret = SPI_NOT_SUPPORT;

    ifcover_get_config(&cfg);
    if (cfg.fallback_order == IFCOVER_FALLBACK_NONE)
        return SPI_NOT_SUPPORT;

    if (cfg.fallback_order == IFCOVER_FALLBACK_MAGICK_ONLY) {
        return try_imagemagick(&cfg, data, size, want_info_only, max_size, hint_name, lpInfo, pHBInfo, pHBm);
    }

    if (cfg.fallback_order == IFCOVER_FALLBACK_MAGICK_FIRST) {
        ret = try_imagemagick(&cfg, data, size, want_info_only, max_size, hint_name, lpInfo, pHBInfo, pHBm);
        if (ret == SPI_ALL_RIGHT)
            return SPI_ALL_RIGHT;
        return try_sibling_plugins(&cfg, data, size, want_info_only, max_size, hint_name, lpInfo, pHBInfo, pHBm);
    }

    /* Default: IFCOVER_FALLBACK_SUSIE_FIRST */
    ret = try_sibling_plugins(&cfg, data, size, want_info_only, max_size, hint_name, lpInfo, pHBInfo, pHBm);
    if (ret == SPI_ALL_RIGHT)
        return SPI_ALL_RIGHT;
    return try_imagemagick(&cfg, data, size, want_info_only, max_size, hint_name, lpInfo, pHBInfo, pHBm);
}

/* -------------------------------------------------------------------------
 * Built-in libjpeg-turbo direct-to-Susie-DIB decoder
 * ------------------------------------------------------------------------- */

static int decode_jpeg_turbo_dib(
    const uint8_t *data,
    size_t size,
    int max_size,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    tjhandle tj = NULL;
    int w = 0, h = 0, subsamp = 0, colorspace = 0;
    int out_w, out_h;
    size_t stride, img_bytes;
    HLOCAL hInfo = NULL, hBm = NULL;
    BITMAPINFO *bmi = NULL;
    uint8_t *bits = NULL;
    int flags = TJFLAG_BOTTOMUP | TJFLAG_FASTDCT;
    int ret = SPI_NOT_SUPPORT;

    if (!data || size == 0 || size > 0x7FFFFFFFUL)
        return SPI_NOT_SUPPORT;

    tj = tjInitDecompress();
    if (!tj)
        return SPI_NO_MEMORY;

    if (tjDecompressHeader3(tj, data, (unsigned long)size, &w, &h, &subsamp, &colorspace) != 0 ||
        w <= 0 || h <= 0 || w > 32768 || h > 32768) {
        tjDestroy(tj);
        return SPI_NOT_SUPPORT;
    }

    out_w = w;
    out_h = h;
    if (max_size > 0 && (w > max_size || h > max_size)) {
        int nfactors = 0;
        tjscalingfactor *factors = tjGetScalingFactors(&nfactors);
        if (factors && nfactors > 0) {
            int i;
            int best_w = w, best_h = h;
            int best_max = (w > h) ? w : h;
            int min_accept = (max_size * 3) / 4;
            int smallest_w = w, smallest_h = h, smallest_max = best_max;

            for (i = 0; i < nfactors; i++) {
                int sw = TJSCALED(w, factors[i]);
                int sh = TJSCALED(h, factors[i]);
                int sm = (sw > sh) ? sw : sh;
                if (sw <= 0 || sh <= 0) continue;
                if (sm < smallest_max) {
                    smallest_max = sm;
                    smallest_w = sw;
                    smallest_h = sh;
                }
                if (sm >= min_accept && sm < best_max) {
                    best_max = sm;
                    best_w = sw;
                    best_h = sh;
                }
            }
            if (best_max < ((w > h) ? w : h)) {
                out_w = best_w;
                out_h = best_h;
            } else if (smallest_max < ((w > h) ? w : h)) {
                out_w = smallest_w;
                out_h = smallest_h;
            }
        }
    }

    stride = (size_t)(((uint64_t)out_w * 3ULL + 3ULL) & ~3ULL);
    if ((uint64_t)stride * (uint64_t)out_h > (256ULL * 1024ULL * 1024ULL)) {
        tjDestroy(tj);
        return SPI_NO_MEMORY;
    }
    img_bytes = stride * (size_t)out_h;

    hInfo = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, sizeof(BITMAPINFOHEADER));
    if (!hInfo) {
        tjDestroy(tj);
        return SPI_NO_MEMORY;
    }
    hBm = LocalAlloc(LMEM_MOVEABLE, img_bytes);
    if (!hBm) {
        LocalFree(hInfo);
        tjDestroy(tj);
        return SPI_NO_MEMORY;
    }

    bmi = (BITMAPINFO *)LocalLock(hInfo);
    bits = (uint8_t *)LocalLock(hBm);
    if (!bmi || !bits) {
        if (bmi) LocalUnlock(hInfo);
        if (bits) LocalUnlock(hBm);
        LocalFree(hInfo);
        LocalFree(hBm);
        tjDestroy(tj);
        return SPI_MEMORY_ERROR;
    }

    bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi->bmiHeader.biWidth = out_w;
    bmi->bmiHeader.biHeight = out_h;
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = 24;
    bmi->bmiHeader.biCompression = BI_RGB;
    bmi->bmiHeader.biSizeImage = (DWORD)img_bytes;

    if (stride > (size_t)out_w * 3) {
        int y;
        size_t pad = stride - (size_t)out_w * 3;
        for (y = 0; y < out_h; y++)
            memset(bits + (size_t)y * stride + (size_t)out_w * 3, 0, pad);
    }

    if (tjDecompress2(tj, data, (unsigned long)size, bits, out_w, (int)stride, out_h, TJPF_BGR, flags) == 0) {
        LocalUnlock(hInfo);
        LocalUnlock(hBm);
        *pHBInfo = hInfo;
        *pHBm = hBm;
        ret = SPI_ALL_RIGHT;
    } else {
        LocalUnlock(hInfo);
        LocalUnlock(hBm);
        LocalFree(hInfo);
        LocalFree(hBm);
        ret = SPI_OUT_OF_ORDER;
    }

    tjDestroy(tj);
    return ret;
}

static int decode_jpeg_turbo_info(const uint8_t *data, size_t size, PictureInfo *lpInfo)
{
    tjhandle tj;
    int w = 0, h = 0, subsamp = 0, colorspace = 0;

    if (!data || size == 0 || size > 0x7FFFFFFFUL || !lpInfo)
        return SPI_NOT_SUPPORT;

    tj = tjInitDecompress();
    if (!tj)
        return SPI_NO_MEMORY;

    if (tjDecompressHeader3(tj, data, (unsigned long)size, &w, &h, &subsamp, &colorspace) == 0 &&
        w > 0 && h > 0) {
        memset(lpInfo, 0, sizeof(*lpInfo));
        lpInfo->width = w;
        lpInfo->height = h;
        lpInfo->colorDepth = 24;
        tjDestroy(tj);
        return SPI_ALL_RIGHT;
    }

    tjDestroy(tj);
    return SPI_NOT_SUPPORT;
}

/* -------------------------------------------------------------------------
 * Raw top-down BGR/BGRA -> bottom-up 24bpp Susie DIB helpers
 * ------------------------------------------------------------------------- */

int ifcover_dib_from_bgr24_topdown(
    const uint8_t *src_bgr,
    int width,
    int height,
    int src_stride,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    size_t dst_stride;
    size_t img_bytes;
    HLOCAL hInfo = NULL;
    HLOCAL hBm = NULL;
    BITMAPINFO *bmi;
    uint8_t *dst;
    int y;

    if (!src_bgr || width <= 0 || height <= 0 || !pHBInfo || !pHBm)
        return SPI_OTHER_ERROR;

    if ((uint64_t)width * 3ULL + 3ULL > 0x7FFFFFFFULL)
        return SPI_NO_MEMORY;
    dst_stride = (size_t)(((uint64_t)width * 3ULL + 3ULL) & ~3ULL);
    if ((uint64_t)dst_stride * (uint64_t)height > (256ULL * 1024ULL * 1024ULL))
        return SPI_NO_MEMORY;
    img_bytes = dst_stride * (size_t)height;

    hInfo = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, sizeof(BITMAPINFOHEADER));
    if (!hInfo)
        return SPI_NO_MEMORY;

    hBm = LocalAlloc(LMEM_MOVEABLE, img_bytes);
    if (!hBm) {
        LocalFree(hInfo);
        return SPI_NO_MEMORY;
    }

    bmi = (BITMAPINFO *)LocalLock(hInfo);
    dst = (uint8_t *)LocalLock(hBm);
    if (!bmi || !dst) {
        if (bmi) LocalUnlock(hInfo);
        if (dst) LocalUnlock(hBm);
        LocalFree(hInfo);
        LocalFree(hBm);
        return SPI_MEMORY_ERROR;
    }

    bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi->bmiHeader.biWidth = width;
    bmi->bmiHeader.biHeight = height;
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = 24;
    bmi->bmiHeader.biCompression = BI_RGB;
    bmi->bmiHeader.biSizeImage = (DWORD)img_bytes;

    for (y = 0; y < height; y++) {
        const uint8_t *srow = src_bgr + (size_t)(height - 1 - y) * (size_t)src_stride;
        uint8_t *drow = dst + (size_t)y * dst_stride;
        memcpy(drow, srow, (size_t)width * 3);
        if (dst_stride > (size_t)width * 3)
            memset(drow + (size_t)width * 3, 0, dst_stride - (size_t)width * 3);
    }

    LocalUnlock(hInfo);
    LocalUnlock(hBm);

    *pHBInfo = hInfo;
    *pHBm = hBm;
    return SPI_ALL_RIGHT;
}

static int dib_from_bgra32_topdown(
    const uint8_t *src_bgra,
    int width,
    int height,
    int src_stride,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    size_t dst_stride;
    size_t img_bytes;
    HLOCAL hInfo = NULL;
    HLOCAL hBm = NULL;
    BITMAPINFO *bmi;
    uint8_t *dst;
    int y, x;

    if (!src_bgra || width <= 0 || height <= 0 || !pHBInfo || !pHBm)
        return SPI_OTHER_ERROR;

    dst_stride = (size_t)(((uint64_t)width * 3ULL + 3ULL) & ~3ULL);
    if ((uint64_t)dst_stride * (uint64_t)height > (256ULL * 1024ULL * 1024ULL))
        return SPI_NO_MEMORY;
    img_bytes = dst_stride * (size_t)height;

    hInfo = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, sizeof(BITMAPINFOHEADER));
    if (!hInfo)
        return SPI_NO_MEMORY;

    hBm = LocalAlloc(LMEM_MOVEABLE, img_bytes);
    if (!hBm) {
        LocalFree(hInfo);
        return SPI_NO_MEMORY;
    }

    bmi = (BITMAPINFO *)LocalLock(hInfo);
    dst = (uint8_t *)LocalLock(hBm);
    if (!bmi || !dst) {
        if (bmi) LocalUnlock(hInfo);
        if (dst) LocalUnlock(hBm);
        LocalFree(hInfo);
        LocalFree(hBm);
        return SPI_MEMORY_ERROR;
    }

    bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi->bmiHeader.biWidth = width;
    bmi->bmiHeader.biHeight = height;
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = 24;
    bmi->bmiHeader.biCompression = BI_RGB;
    bmi->bmiHeader.biSizeImage = (DWORD)img_bytes;

    for (y = 0; y < height; y++) {
        const uint8_t *srow = src_bgra + (size_t)(height - 1 - y) * (size_t)src_stride;
        uint8_t *drow = dst + (size_t)y * dst_stride;
        for (x = 0; x < width; x++) {
            uint8_t b = srow[x * 4 + 0];
            uint8_t g = srow[x * 4 + 1];
            uint8_t r = srow[x * 4 + 2];
            uint8_t a = srow[x * 4 + 3];
            if (a == 255) {
                drow[x * 3 + 0] = b;
                drow[x * 3 + 1] = g;
                drow[x * 3 + 2] = r;
            } else if (a == 0) {
                drow[x * 3 + 0] = 255;
                drow[x * 3 + 1] = 255;
                drow[x * 3 + 2] = 255;
            } else {
                uint32_t inv = 255u - (uint32_t)a;
                drow[x * 3 + 0] = (uint8_t)((b * a + 255u * inv + 127u) / 255u);
                drow[x * 3 + 1] = (uint8_t)((g * a + 255u * inv + 127u) / 255u);
                drow[x * 3 + 2] = (uint8_t)((r * a + 255u * inv + 127u) / 255u);
            }
        }
        if (dst_stride > (size_t)width * 3)
            memset(drow + (size_t)width * 3, 0, dst_stride - (size_t)width * 3);
    }

    LocalUnlock(hInfo);
    LocalUnlock(hBm);

    *pHBInfo = hInfo;
    *pHBm = hBm;
    return SPI_ALL_RIGHT;
}

/* -------------------------------------------------------------------------
 * Public image decoding entry points (libjpeg-turbo -> WIC -> sibling 00IN)
 * ------------------------------------------------------------------------- */

int ifcover_decode_image_dib(
    const uint8_t *data,
    size_t size,
    int max_size,
    const wchar_t *hint_name,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    HRESULT hrCom;
    BOOL needUninit = FALSE;
    HRESULT hr;
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *converter = NULL;
    IWICBitmapSource *source = NULL;
    UINT w = 0, h = 0;
    UINT out_w, out_h;
    uint8_t *bgra = NULL;
    size_t bgra_stride;
    size_t bgra_size;
    int ret = SPI_NOT_SUPPORT;

    if (!data || size == 0 || size > 0x7FFFFFFFUL || !pHBInfo || !pHBm)
        return SPI_NOT_SUPPORT;

    /* 1. Built-in libjpeg-turbo direct-to-DIB decoding for JPEG */
    if (is_jpeg_header(data, size)) {
        if (decode_jpeg_turbo_dib(data, size, max_size, pHBInfo, pHBm) == SPI_ALL_RIGHT)
            return SPI_ALL_RIGHT;
    }

    /* 2. Windows Imaging Component (WIC) */
    hrCom = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (hrCom == S_OK || hrCom == S_FALSE) {
        needUninit = TRUE;
    } else if (hrCom != RPC_E_CHANGED_MODE) {
        goto fallback_plugins;
    }

    hr = CoCreateInstance(
        &CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory)
        goto cleanup;

    hr = IWICImagingFactory_CreateStream(factory, &stream);
    if (FAILED(hr) || !stream)
        goto cleanup;

    hr = IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)size);
    if (FAILED(hr))
        goto cleanup;

    hr = IWICImagingFactory_CreateDecoderFromStream(
        factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder)
        goto cleanup;

    hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || !frame)
        goto cleanup;

    hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (FAILED(hr) || w == 0 || h == 0 || w > 32768 || h > 32768)
        goto cleanup;

    out_w = w;
    out_h = h;
    source = (IWICBitmapSource *)frame;

    if (max_size > 0 && ((int)w > max_size || (int)h > max_size)) {
        if (w >= h) {
            out_w = (UINT)max_size;
            out_h = (UINT)(((uint64_t)h * (uint64_t)max_size + w / 2) / w);
        } else {
            out_h = (UINT)max_size;
            out_w = (UINT)(((uint64_t)w * (uint64_t)max_size + h / 2) / h);
        }
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;

        hr = IWICImagingFactory_CreateBitmapScaler(factory, &scaler);
        if (SUCCEEDED(hr) && scaler) {
            hr = IWICBitmapScaler_Initialize(
                scaler, source, out_w, out_h, WICBitmapInterpolationModeLinear);
            if (SUCCEEDED(hr)) {
                source = (IWICBitmapSource *)scaler;
            } else {
                out_w = w;
                out_h = h;
            }
        } else {
            out_w = w;
            out_h = h;
        }
    }

    hr = IWICImagingFactory_CreateFormatConverter(factory, &converter);
    if (FAILED(hr) || !converter)
        goto cleanup;

    if (is_jpeg_header(data, size)) {
        size_t bgr_stride = (size_t)(((uint64_t)out_w * 3ULL + 3ULL) & ~3ULL);
        size_t bgr_size = bgr_stride * (size_t)out_h;
        hr = IWICFormatConverter_Initialize(
            converter, source, &GUID_WICPixelFormat24bppBGR,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
        if (SUCCEEDED(hr) && (uint64_t)bgr_stride * (uint64_t)out_h <= (256ULL * 1024ULL * 1024ULL)) {
            bgra = (uint8_t *)malloc(bgr_size);
            if (!bgra) {
                ret = SPI_NO_MEMORY;
                goto cleanup;
            }
            hr = IWICFormatConverter_CopyPixels(
                converter, NULL, (UINT)bgr_stride, (UINT)bgr_size, bgra);
            if (SUCCEEDED(hr)) {
                ret = ifcover_dib_from_bgr24_topdown(
                    bgra, (int)out_w, (int)out_h, (int)bgr_stride, pHBInfo, pHBm);
                goto cleanup;
            }
            free(bgra);
            bgra = NULL;
        }
    }

    hr = IWICFormatConverter_Initialize(
        converter, source, &GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr))
        goto cleanup;

    bgra_stride = (size_t)out_w * 4;
    if ((uint64_t)bgra_stride * (uint64_t)out_h > (256ULL * 1024ULL * 1024ULL)) {
        ret = SPI_NO_MEMORY;
        goto cleanup;
    }
    bgra_size = bgra_stride * (size_t)out_h;
    bgra = (uint8_t *)malloc(bgra_size);
    if (!bgra) {
        ret = SPI_NO_MEMORY;
        goto cleanup;
    }

    hr = IWICFormatConverter_CopyPixels(
        converter, NULL, (UINT)bgra_stride, (UINT)bgra_size, bgra);
    if (FAILED(hr)) {
        ret = SPI_OUT_OF_ORDER;
        goto cleanup;
    }

    ret = dib_from_bgra32_topdown(bgra, (int)out_w, (int)out_h, (int)bgra_stride, pHBInfo, pHBm);

cleanup:
    if (bgra) free(bgra);
    if (converter) IWICFormatConverter_Release(converter);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    if (needUninit) CoUninitialize();

    if (ret == SPI_ALL_RIGHT)
        return SPI_ALL_RIGHT;

    /* 3. Configured fallbacks (sibling Susie 00IN plugins / ImageMagick) */
fallback_plugins:
    return run_fallbacks(data, size, 0, max_size, hint_name, NULL, pHBInfo, pHBm);
}

int ifcover_decode_image_info(
    const uint8_t *data,
    size_t size,
    const wchar_t *hint_name,
    PictureInfo *lpInfo)
{
    HRESULT hrCom;
    BOOL needUninit = FALSE;
    HRESULT hr;
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    UINT w = 0, h = 0;
    int ret = SPI_NOT_SUPPORT;

    if (!data || size == 0 || size > 0x7FFFFFFFUL || !lpInfo)
        return SPI_NOT_SUPPORT;

    if (is_jpeg_header(data, size)) {
        if (decode_jpeg_turbo_info(data, size, lpInfo) == SPI_ALL_RIGHT)
            return SPI_ALL_RIGHT;
    }

    hrCom = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (hrCom == S_OK || hrCom == S_FALSE) {
        needUninit = TRUE;
    } else if (hrCom != RPC_E_CHANGED_MODE) {
        goto fallback_plugins;
    }

    hr = CoCreateInstance(
        &CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory)
        goto cleanup;

    hr = IWICImagingFactory_CreateStream(factory, &stream);
    if (FAILED(hr) || !stream)
        goto cleanup;

    hr = IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)size);
    if (FAILED(hr))
        goto cleanup;

    hr = IWICImagingFactory_CreateDecoderFromStream(
        factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder)
        goto cleanup;

    hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || !frame)
        goto cleanup;

    hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (FAILED(hr) || w == 0 || h == 0)
        goto cleanup;

    memset(lpInfo, 0, sizeof(*lpInfo));
    lpInfo->width = (long)w;
    lpInfo->height = (long)h;
    lpInfo->colorDepth = 24;
    ret = SPI_ALL_RIGHT;

cleanup:
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    if (needUninit) CoUninitialize();

    if (ret == SPI_ALL_RIGHT)
        return SPI_ALL_RIGHT;

fallback_plugins:
    return run_fallbacks(data, size, 1, 0, hint_name, lpInfo, NULL, NULL);
}

/* -------------------------------------------------------------------------
 * EXIF Orientation transform (2..8) for 24bpp / 32bpp Susie DIBs
 * ------------------------------------------------------------------------- */

int ifcover_dib_apply_orientation(HLOCAL *pHBInfo, HLOCAL *pHBm, int orientation)
{
    BITMAPINFO *sbmi, *dbmi;
    const uint8_t *sbits;
    uint8_t *dbits;
    int sw, sh, bpp, top_down, dw, dh;
    size_t sstride, dstride, dbytes, px_bytes;
    HLOCAL hNewInfo = NULL, hNewBm = NULL;
    int sy, sx;

    if (!pHBInfo || !pHBm || !*pHBInfo || !*pHBm)
        return SPI_OTHER_ERROR;
    if (orientation < 2 || orientation > 8)
        return SPI_ALL_RIGHT;

    sbmi = (BITMAPINFO *)LocalLock(*pHBInfo);
    sbits = (const uint8_t *)LocalLock(*pHBm);
    if (!sbmi || !sbits) {
        if (sbmi) LocalUnlock(*pHBInfo);
        if (sbits) LocalUnlock(*pHBm);
        return SPI_MEMORY_ERROR;
    }

    sw = sbmi->bmiHeader.biWidth;
    sh = sbmi->bmiHeader.biHeight;
    top_down = (sh < 0);
    if (sh < 0) sh = -sh;
    bpp = sbmi->bmiHeader.biBitCount;

    if (sbmi->bmiHeader.biCompression != BI_RGB ||
        (bpp != 24 && bpp != 32) || sw <= 0 || sh <= 0) {
        LocalUnlock(*pHBInfo);
        LocalUnlock(*pHBm);
        return SPI_ALL_RIGHT;
    }

    dw = (orientation >= 5) ? sh : sw;
    dh = (orientation >= 5) ? sw : sh;
    px_bytes = (size_t)(bpp / 8);
    sstride = (size_t)(((uint64_t)sw * px_bytes + 3ULL) & ~3ULL);
    dstride = (size_t)(((uint64_t)dw * px_bytes + 3ULL) & ~3ULL);
    if ((uint64_t)dstride * (uint64_t)dh > (256ULL * 1024ULL * 1024ULL)) {
        LocalUnlock(*pHBInfo);
        LocalUnlock(*pHBm);
        return SPI_NO_MEMORY;
    }
    dbytes = dstride * (size_t)dh;

    hNewInfo = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, sizeof(BITMAPINFOHEADER));
    hNewBm = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, dbytes);
    if (!hNewInfo || !hNewBm) {
        if (hNewInfo) LocalFree(hNewInfo);
        if (hNewBm) LocalFree(hNewBm);
        LocalUnlock(*pHBInfo);
        LocalUnlock(*pHBm);
        return SPI_NO_MEMORY;
    }

    dbmi = (BITMAPINFO *)LocalLock(hNewInfo);
    dbits = (uint8_t *)LocalLock(hNewBm);
    if (!dbmi || !dbits) {
        if (dbmi) LocalUnlock(hNewInfo);
        if (dbits) LocalUnlock(hNewBm);
        LocalFree(hNewInfo);
        LocalFree(hNewBm);
        LocalUnlock(*pHBInfo);
        LocalUnlock(*pHBm);
        return SPI_MEMORY_ERROR;
    }

    dbmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    dbmi->bmiHeader.biWidth = dw;
    dbmi->bmiHeader.biHeight = dh; /* Bottom-up standard Susie DIB */
    dbmi->bmiHeader.biPlanes = 1;
    dbmi->bmiHeader.biBitCount = (WORD)bpp;
    dbmi->bmiHeader.biCompression = BI_RGB;
    dbmi->bmiHeader.biSizeImage = (DWORD)dbytes;

    for (sy = 0; sy < sh; sy++) {
        int srow_idx = top_down ? sy : (sh - 1 - sy);
        const uint8_t *srow = sbits + (size_t)srow_idx * sstride;
        for (sx = 0; sx < sw; sx++) {
            int dx, dy, drow_idx;
            const uint8_t *sp = srow + (size_t)sx * px_bytes;
            uint8_t *dp;

            switch (orientation) {
            case 2: dx = sw - 1 - sx; dy = sy;          break;
            case 3: dx = sw - 1 - sx; dy = sh - 1 - sy; break;
            case 4: dx = sx;          dy = sh - 1 - sy; break;
            case 5: dx = sy;          dy = sx;          break;
            case 6: dx = sh - 1 - sy; dy = sx;          break;
            case 7: dx = sh - 1 - sy; dy = sw - 1 - sx; break;
            case 8: dx = sy;          dy = sw - 1 - sx; break;
            default: dx = sx;         dy = sy;          break;
            }

            drow_idx = dh - 1 - dy;
            dp = dbits + (size_t)drow_idx * dstride + (size_t)dx * px_bytes;
            dp[0] = sp[0];
            dp[1] = sp[1];
            dp[2] = sp[2];
            if (px_bytes == 4) dp[3] = sp[3];
        }
    }

    LocalUnlock(hNewInfo);
    LocalUnlock(hNewBm);
    LocalUnlock(*pHBInfo);
    LocalUnlock(*pHBm);

    LocalFree(*pHBInfo);
    LocalFree(*pHBm);
    *pHBInfo = hNewInfo;
    *pHBm = hNewBm;
    return SPI_ALL_RIGHT;
}

/* -------------------------------------------------------------------------
 * RAW fallback decoder (WIC -> sibling Susie 00IN -> ImageMagick)
 * Uses direct file path when available to avoid loading 50MB+ RAWs into RAM.
 * ------------------------------------------------------------------------- */

static int try_wic_file(
    const wchar_t *path,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    HRESULT hrCom, hr;
    BOOL needUninit = FALSE;
    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *converter = NULL;
    IWICBitmapSource *source = NULL;
    UINT w = 0, h = 0, out_w, out_h;
    uint8_t *bgra = NULL;
    int ret = SPI_NOT_SUPPORT;

    if (!path || !path[0])
        return SPI_NOT_SUPPORT;

    hrCom = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (hrCom == S_OK || hrCom == S_FALSE) {
        needUninit = TRUE;
    } else if (hrCom != RPC_E_CHANGED_MODE) {
        return SPI_NOT_SUPPORT;
    }

    hr = CoCreateInstance(
        &CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory)
        goto cleanup;

    hr = IWICImagingFactory_CreateDecoderFromFilename(
        factory, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder)
        goto cleanup;

    hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || !frame)
        goto cleanup;

    hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (FAILED(hr) || w == 0 || h == 0 || w > 32768 || h > 32768)
        goto cleanup;

    if (want_info_only) {
        memset(lpInfo, 0, sizeof(*lpInfo));
        lpInfo->width = (long)w;
        lpInfo->height = (long)h;
        lpInfo->colorDepth = 24;
        ret = SPI_ALL_RIGHT;
        goto cleanup;
    }

    out_w = w;
    out_h = h;
    source = (IWICBitmapSource *)frame;
    if (max_size > 0 && ((int)w > max_size || (int)h > max_size)) {
        if (w >= h) {
            out_w = (UINT)max_size;
            out_h = (UINT)(((uint64_t)h * (uint64_t)max_size + w / 2) / w);
        } else {
            out_h = (UINT)max_size;
            out_w = (UINT)(((uint64_t)w * (uint64_t)max_size + h / 2) / h);
        }
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
        hr = IWICImagingFactory_CreateBitmapScaler(factory, &scaler);
        if (SUCCEEDED(hr) && scaler &&
            SUCCEEDED(IWICBitmapScaler_Initialize(scaler, source, out_w, out_h, WICBitmapInterpolationModeLinear))) {
            source = (IWICBitmapSource *)scaler;
        } else {
            out_w = w;
            out_h = h;
        }
    }

    hr = IWICImagingFactory_CreateFormatConverter(factory, &converter);
    if (FAILED(hr) || !converter)
        goto cleanup;
    hr = IWICFormatConverter_Initialize(
        converter, source, &GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr))
        goto cleanup;

    {
        size_t stride = (size_t)out_w * 4;
        size_t sz = stride * (size_t)out_h;
        if ((uint64_t)stride * (uint64_t)out_h > (256ULL * 1024ULL * 1024ULL)) {
            ret = SPI_NO_MEMORY;
            goto cleanup;
        }
        bgra = (uint8_t *)malloc(sz);
        if (!bgra) {
            ret = SPI_NO_MEMORY;
            goto cleanup;
        }
        hr = IWICFormatConverter_CopyPixels(converter, NULL, (UINT)stride, (UINT)sz, bgra);
        if (SUCCEEDED(hr))
            ret = dib_from_bgra32_topdown(bgra, (int)out_w, (int)out_h, (int)stride, pHBInfo, pHBm);
    }

cleanup:
    if (bgra) free(bgra);
    if (converter) IWICFormatConverter_Release(converter);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (factory) IWICImagingFactory_Release(factory);
    if (needUninit) CoUninitialize();
    return ret;
}

static int try_sibling_plugins_file(
    const IfCoverConfig *cfg,
    const wchar_t *path,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    uint8_t hdr[2048];
    char path_a[MAX_PATH * 2];
    char ext_a[32] = "";
    int pass, i;
    int ret = SPI_NOT_SUPPORT;
    HANDLE h;
    DWORD got = 0;

    if (!path || !path[0])
        return SPI_NOT_SUPPORT;

    if (InterlockedIncrement(&g_fallback_depth) > 1) {
        InterlockedDecrement(&g_fallback_depth);
        return SPI_NOT_SUPPORT;
    }

    ensure_sibling_plugins_loaded();
    if (g_num_siblings == 0) {
        InterlockedDecrement(&g_fallback_depth);
        return SPI_NOT_SUPPORT;
    }

    memset(hdr, 0, sizeof(hdr));
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        ReadFile(h, hdr, sizeof(hdr), &got, NULL);
        CloseHandle(h);
    }
    if (got < 4) {
        InterlockedDecrement(&g_fallback_depth);
        return SPI_NOT_SUPPORT;
    }

    path_a[0] = '\0';
    WideCharToMultiByte(CP_ACP, 0, path, -1, path_a, sizeof(path_a), NULL, NULL);
    extract_ext_ascii(path, ext_a, sizeof(ext_a));

    {
        int order[MAX_SIBLING_PLUGINS];
        int n_ord = build_ordered_sibling_indices(cfg, order, MAX_SIBLING_PLUGINS);
        for (pass = 0; pass < 2; pass++) {
            for (i = 0; i < n_ord; i++) {
                const SiblingPlugin *sp = &g_siblings[order[i]];
                wchar_t custom_rule[160];
                int has_rule = (cfg && susie_find_ext_rule_w(sp->filename, cfg->susie_ext_rules, custom_rule, 160));
                int ext_match;
                if (cfg && is_plugin_excluded_w(sp->filename, cfg->susie_exclude))
                    continue;
                if (has_rule) {
                    if (!susie_ext_matches_rule_w(path, custom_rule))
                        continue;
                    ext_match = 1;
                } else {
                    ext_match = (ext_a[0] != '\0') && ext_list_contains_a(sp->ext_filter, ext_a);
                }
                if ((pass == 0 && !ext_match) || (pass == 1 && ext_match))
                    continue;
                if (!sibling_plugin_supports(sp, path, path_a, hdr))
                    continue;

                if (want_info_only) {
                    int r = SPI_NOT_SUPPORT;
                    if (sp->get_info_w)
                        r = sp->get_info_w(path, 0, SPI_INPUT_DISK, lpInfo);
                    else if (sp->get_info && path_a[0])
                        r = sp->get_info(path_a, 0, SPI_INPUT_DISK, lpInfo);
                    if (r == SPI_ALL_RIGHT && lpInfo->width > 0 && lpInfo->height > 0) {
                        ret = SPI_ALL_RIGHT;
                        goto done;
                    }
                } else {
                    int r = SPI_NOT_SUPPORT;
                    if (max_size > 0 && (sp->get_preview_w || sp->get_preview)) {
                        *pHBInfo = NULL;
                        *pHBm = NULL;
                        if (sp->get_preview_w)
                            r = sp->get_preview_w(path, 0, SPI_INPUT_DISK, pHBInfo, pHBm, NULL, 0);
                        else if (path_a[0])
                            r = sp->get_preview(path_a, 0, SPI_INPUT_DISK, pHBInfo, pHBm, NULL, 0);
                        if (r == SPI_ALL_RIGHT && *pHBInfo && *pHBm) {
                            ret = SPI_ALL_RIGHT;
                            goto done;
                        }
                        if (*pHBInfo) { LocalFree(*pHBInfo); *pHBInfo = NULL; }
                        if (*pHBm)    { LocalFree(*pHBm);    *pHBm = NULL; }
                    }
                    if (sp->get_picture_w || sp->get_picture) {
                        *pHBInfo = NULL;
                        *pHBm = NULL;
                        if (sp->get_picture_w)
                            r = sp->get_picture_w(path, 0, SPI_INPUT_DISK, pHBInfo, pHBm, NULL, 0);
                        else if (path_a[0])
                            r = sp->get_picture(path_a, 0, SPI_INPUT_DISK, pHBInfo, pHBm, NULL, 0);
                        if (r == SPI_ALL_RIGHT && *pHBInfo && *pHBm) {
                            ret = SPI_ALL_RIGHT;
                            goto done;
                        }
                        if (*pHBInfo) { LocalFree(*pHBInfo); *pHBInfo = NULL; }
                        if (*pHBm)    { LocalFree(*pHBm);    *pHBm = NULL; }
                    }
                }
            }
        }
    }

done:
    InterlockedDecrement(&g_fallback_depth);
    return ret;
}

static int try_imagemagick_file_raw(
    const IfCoverConfig *cfg,
    const wchar_t *path,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    wchar_t exe_path[MAX_PATH * 2];
    wchar_t ext_w[16];
    wchar_t cmdline[2048];
    wchar_t in_tok[MAX_PATH * 2 + 16];
    wchar_t resize_tok[64];
    wchar_t max_tok[32];
    size_t pos = 0;
    const wchar_t *p;
    int has_dng_wb, has_auto_orient;
    SECURITY_ATTRIBUTES sa;
    HANDLE hOutRd = NULL, hOutWr = NULL, hNul = INVALID_HANDLE_VALUE;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ImReaderCtx rctx;
    HANDLE hRdThread = NULL;
    DWORD wait_res, exit_code = 1;
    int ret = SPI_NOT_SUPPORT;

    if (!cfg || !cfg->use_imagemagick || !path || !path[0])
        return SPI_NOT_SUPPORT;
    if (!resolve_im_exe(cfg->im_exe, exe_path, (DWORD)(sizeof(exe_path) / sizeof(exe_path[0]))))
        return SPI_NOT_SUPPORT;

    ext_w[0] = L'\0';
    detect_im_ext((const uint8_t *)"", 0, path, ext_w, sizeof(ext_w) / sizeof(ext_w[0]));

    {
        wchar_t full_in[MAX_PATH * 2];
        DWORD flen;
        const wchar_t *q;
        for (q = path; *q; q++) {
            if (*q < 0x20 || *q == L'"')
                return SPI_NOT_SUPPORT;
        }
        flen = GetFullPathNameW(path, (DWORD)(sizeof(full_in) / sizeof(full_in[0])), full_in, NULL);
        if (flen == 0 || flen >= (sizeof(full_in) / sizeof(full_in[0])) || full_in[flen - 1] == L'\\')
            return SPI_NOT_SUPPORT;
        if (flen + 4 >= (sizeof(in_tok) / sizeof(in_tok[0])))
            return SPI_NOT_SUPPORT;
        swprintf(in_tok, sizeof(in_tok) / sizeof(in_tok[0]), L"\"%ls\"", full_in);
    }

    if (!want_info_only && max_size > 0) {
        swprintf(resize_tok, 64, L"-thumbnail \"%dx%d>\"", max_size, max_size);
        swprintf(max_tok, 32, L"%d", max_size);
    } else {
        resize_tok[0] = L'\0';
        wcscpy(max_tok, L"0");
    }

    has_dng_wb = (wcsstr(cfg->im_args, L"dng:use-camera-wb") != NULL);
    has_auto_orient = (wcsstr(cfg->im_args, L"-auto-orient") != NULL);

    append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, L"\"");
    append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, exe_path);
    append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, L"\" ");
    if (!has_dng_wb)
        append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, L"-define dng:use-camera-wb=true ");

    p = cfg->im_args;
    while (*p && pos + 1 < (sizeof(cmdline) / sizeof(cmdline[0]))) {
        if (wcsncmp(p, L"{in}", 4) == 0) {
            append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, in_tok);
            if (!has_auto_orient)
                append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, L" -auto-orient");
            p += 4;
        } else if (wcsncmp(p, L"{ext}", 5) == 0) {
            append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, ext_w);
            p += 5;
        } else if (wcsncmp(p, L"{resize}", 8) == 0) {
            append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, resize_tok);
            p += 8;
        } else if (wcsncmp(p, L"{max}", 5) == 0) {
            append_w(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), &pos, max_tok);
            p += 5;
        } else {
            cmdline[pos++] = *p++;
            cmdline[pos] = L'\0';
        }
    }

    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&hOutRd, &hOutWr, &sa, 0))
        return SPI_OTHER_ERROR;
    SetHandleInformation(hOutRd, HANDLE_FLAG_INHERIT, 0);

    hNul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = (hNul != INVALID_HANDLE_VALUE) ? hNul : NULL;
    si.hStdOutput = hOutWr;
    si.hStdError = (hNul != INVALID_HANDLE_VALUE) ? hNul : hOutWr;

    if (!CreateProcessW(exe_path, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(hOutRd);
        CloseHandle(hOutWr);
        if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
        return SPI_NOT_SUPPORT;
    }

    CloseHandle(hOutWr);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);

    memset(&rctx, 0, sizeof(rctx));
    rctx.hPipe = hOutRd;
    rctx.max_bytes = 64ULL * 1024ULL * 1024ULL;

    hRdThread = CreateThread(NULL, 0, im_reader_thread, &rctx, 0, NULL);
    if (!hRdThread) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(hOutRd);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return SPI_NO_MEMORY;
    }

    wait_res = WaitForSingleObject(pi.hProcess, (DWORD)cfg->im_timeout_ms);
    if (wait_res != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
    } else {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    }

    WaitForSingleObject(hRdThread, 2000);
    CloseHandle(hRdThread);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (wait_res == WAIT_OBJECT_0 && exit_code == 0 && !rctx.overflow && rctx.buf && rctx.size > 0)
        ret = parse_bmp_to_susie(rctx.buf, rctx.size, want_info_only, lpInfo, pHBInfo, pHBm);

    free(rctx.buf);
    return ret;
}

int ifcover_decode_raw_fallback(
    const IfCoverInput *in,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    int ret;

    if (!in)
        return SPI_NOT_SUPPORT;

    /* Disk file without offset: avoid loading 50MB+ RAW into memory */
    if (!in->is_memory && in->path && in->path[0] && in->offset == 0) {
        /* 1. WIC (supports RAW natively when Windows Raw Image Extension is installed) */
        ret = try_wic_file(in->path, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
        if (ret == SPI_ALL_RIGHT)
            return SPI_ALL_RIGHT;

        /* 2. Configured fallback decoders (sibling Susie 00IN / ImageMagick) */
        ifcover_get_config(&cfg);
        if (cfg.fallback_order == IFCOVER_FALLBACK_NONE)
            return SPI_NOT_SUPPORT;

        if (cfg.fallback_order == IFCOVER_FALLBACK_MAGICK_ONLY) {
            return try_imagemagick_file_raw(&cfg, in->path, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
        }
        if (cfg.fallback_order == IFCOVER_FALLBACK_MAGICK_FIRST) {
            ret = try_imagemagick_file_raw(&cfg, in->path, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
            if (ret == SPI_ALL_RIGHT)
                return SPI_ALL_RIGHT;
            return try_sibling_plugins_file(&cfg, in->path, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
        }

        /* Default: IFCOVER_FALLBACK_SUSIE_FIRST */
        ret = try_sibling_plugins_file(&cfg, in->path, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
        if (ret == SPI_ALL_RIGHT)
            return SPI_ALL_RIGHT;
        return try_imagemagick_file_raw(&cfg, in->path, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
    }

    /* Memory input (or embedded offset): use memory decode pipeline */
    if (in->is_memory && in->mem && in->mem_size > 0) {
        if (want_info_only)
            return ifcover_decode_image_info(in->mem, in->mem_size, L"raw.dng", lpInfo);
        return ifcover_decode_image_dib(in->mem, in->mem_size, max_size, L"raw.dng", pHBInfo, pHBm);
    }

    return SPI_NOT_SUPPORT;
}
