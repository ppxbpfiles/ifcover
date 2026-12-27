#include "config.h"
#include <stdio.h>
#include <wchar.h>

static HMODULE g_module = NULL;

void ifcover_set_module(HMODULE hModule)
{
    g_module = hModule;
}

HMODULE ifcover_get_module(void)
{
    return g_module;
}

DWORD ifcover_get_plugin_dir(wchar_t *buf, DWORD cap)
{
    DWORD len;
    if (!buf || cap < 4 || !g_module)
        return 0;

    len = GetModuleFileNameW(g_module, buf, cap);
    if (len == 0 || len >= cap)
        return 0;

    while (len > 0 && buf[len - 1] != L'\\' && buf[len - 1] != L'/')
        len--;

    buf[len] = L'\0';
    return len;
}

static HMODULE try_load_path(const wchar_t *dir, const wchar_t *sub, const wchar_t *name)
{
    wchar_t path[MAX_PATH * 2];
    size_t dlen = wcslen(dir);
    size_t slen = sub ? wcslen(sub) : 0;
    size_t nlen = wcslen(name);

    if (dlen + slen + nlen + 2 >= (sizeof(path) / sizeof(path[0])))
        return NULL;

    wcscpy(path, dir);
    if (slen > 0)
        wcscat(path, sub);
    wcscat(path, name);

    HMODULE h = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h)
        h = LoadLibraryW(path);
    return h;
}

HMODULE ifcover_load_companion_dll(const wchar_t *dll_name)
{
    wchar_t dir[MAX_PATH * 2];
    HMODULE h = NULL;

    if (!dll_name || !dll_name[0])
        return NULL;

    if (ifcover_get_plugin_dir(dir, (DWORD)(sizeof(dir) / sizeof(dir[0]))) > 0) {
        h = try_load_path(dir, NULL, dll_name);
        if (h)
            return h;

        h = try_load_path(dir, L"..\\", dll_name);
        if (h)
            return h;
    }

    /* Avoid CWD DLL hijacking: search only Application Dir + System32 */
    h = LoadLibraryExW(dll_name, NULL, 0x00000200u | 0x00000800u);
    if (!h) {
        wchar_t sysdir[MAX_PATH * 2];
        UINT slen = GetSystemDirectoryW(sysdir, (UINT)(sizeof(sysdir) / sizeof(sysdir[0]) - 2));
        if (slen > 0 && slen + 1 + wcslen(dll_name) + 1 < (sizeof(sysdir) / sizeof(sysdir[0]))) {
            if (sysdir[slen - 1] != L'\\') {
                sysdir[slen++] = L'\\';
                sysdir[slen] = L'\0';
            }
            wcscat(sysdir, dll_name);
            h = LoadLibraryW(sysdir);
        }
    }
    return h;
}

static int get_ini_path(wchar_t *ini, DWORD cap)
{
    DWORD len = ifcover_get_plugin_dir(ini, cap);
    if (len == 0 || len + 16 >= cap)
        return 0;
    wcscat(ini, L"ifcover.ini");
    return 1;
}

void ifcover_get_config(IfCoverConfig *cfg)
{
    wchar_t ini[MAX_PATH * 2];
    wchar_t sbuf[64];

    cfg->max_picture_size = 1600;
    cfg->max_preview_size = 512;
    cfg->pdf_dpi = 150;
    cfg->rar_fast_first_image = 1;
    cfg->prefer_cover_name = 1;
    cfg->sort_order = IFCOVER_SORT_NATURAL;
    cfg->overlay_badge = 0;
    cfg->use_imagemagick = 0;
    cfg->fallback_order = IFCOVER_FALLBACK_SUSIE_FIRST;
    cfg->im_timeout_ms = 10000;
    wcsncpy(cfg->im_exe, IFCOVER_DEFAULT_IM_EXE, MAX_PATH - 1);
    cfg->im_exe[MAX_PATH - 1] = L'\0';
    wcsncpy(cfg->im_args, IFCOVER_DEFAULT_IM_ARGS, 511);
    cfg->im_args[511] = L'\0';
    cfg->susie_exclude[0] = L'\0';
    cfg->susie_priority[0] = L'\0';
    cfg->susie_ext_rules[0] = L'\0';
    wcsncpy(cfg->preview_only_exts, IFCOVER_DEFAULT_PREVIEW_ONLY_EXTS, 511);
    cfg->preview_only_exts[511] = L'\0';

    if (!get_ini_path(ini, (DWORD)(sizeof(ini) / sizeof(ini[0]))))
        return;
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES)
        return;

    {
        int v = (int)GetPrivateProfileIntW(L"ifcover", L"MaxPictureSize", cfg->max_picture_size, ini);
        if (v >= 64 && v <= 8192)
            cfg->max_picture_size = v;

        v = (int)GetPrivateProfileIntW(L"ifcover", L"MaxPreviewSize", cfg->max_preview_size, ini);
        if (v >= 0 && v <= 4096)
            cfg->max_preview_size = v;

        v = (int)GetPrivateProfileIntW(L"ifcover", L"PdfDpi", cfg->pdf_dpi, ini);
        if (v >= 36 && v <= 600)
            cfg->pdf_dpi = v;

        v = (int)GetPrivateProfileIntW(L"ifcover", L"RarFastFirstImage", cfg->rar_fast_first_image, ini);
        cfg->rar_fast_first_image = (v != 0) ? 1 : 0;

        v = (int)GetPrivateProfileIntW(L"ifcover", L"PreferCoverName", cfg->prefer_cover_name, ini);
        cfg->prefer_cover_name = (v != 0) ? 1 : 0;

        v = (int)GetPrivateProfileIntW(L"ifcover", L"OverlayBadge", cfg->overlay_badge, ini);
        cfg->overlay_badge = (v == 2) ? 2 : ((v != 0) ? 1 : 0);

        v = (int)GetPrivateProfileIntW(L"ifcover", L"UseImageMagick", cfg->use_imagemagick, ini);
        cfg->use_imagemagick = (v != 0) ? 1 : 0;

        v = (int)GetPrivateProfileIntW(L"ifcover", L"ImageMagickTimeoutMs", cfg->im_timeout_ms, ini);
        if (v >= 500 && v <= 120000)
            cfg->im_timeout_ms = v;

        sbuf[0] = L'\0';
        GetPrivateProfileStringW(L"ifcover", L"SortOrder", L"natural", sbuf, 64, ini);
        if (_wcsicmp(sbuf, L"name") == 0 || wcscmp(sbuf, L"1") == 0)
            cfg->sort_order = IFCOVER_SORT_NAME;
        else if (_wcsicmp(sbuf, L"archive") == 0 || wcscmp(sbuf, L"2") == 0)
            cfg->sort_order = IFCOVER_SORT_ARCHIVE;
        else
            cfg->sort_order = IFCOVER_SORT_NATURAL;

        sbuf[0] = L'\0';
        GetPrivateProfileStringW(L"ifcover", L"FallbackOrder", L"susie", sbuf, 64, ini);
        if (_wcsicmp(sbuf, L"magick") == 0 || _wcsicmp(sbuf, L"magick_first") == 0 || wcscmp(sbuf, L"1") == 0)
            cfg->fallback_order = IFCOVER_FALLBACK_MAGICK_FIRST;
        else if (_wcsicmp(sbuf, L"magick_only") == 0 || wcscmp(sbuf, L"2") == 0)
            cfg->fallback_order = IFCOVER_FALLBACK_MAGICK_ONLY;
        else if (_wcsicmp(sbuf, L"none") == 0 || wcscmp(sbuf, L"3") == 0)
            cfg->fallback_order = IFCOVER_FALLBACK_NONE;
        else
            cfg->fallback_order = IFCOVER_FALLBACK_SUSIE_FIRST;

        GetPrivateProfileStringW(L"ifcover", L"ImageMagickExe", IFCOVER_DEFAULT_IM_EXE, cfg->im_exe, MAX_PATH, ini);
        if (!cfg->im_exe[0]) {
            wcsncpy(cfg->im_exe, IFCOVER_DEFAULT_IM_EXE, MAX_PATH - 1);
            cfg->im_exe[MAX_PATH - 1] = L'\0';
        }

        GetPrivateProfileStringW(L"ifcover", L"ImageMagickArgs", IFCOVER_DEFAULT_IM_ARGS, cfg->im_args, 512, ini);
        if (!cfg->im_args[0]) {
            wcsncpy(cfg->im_args, IFCOVER_DEFAULT_IM_ARGS, 511);
            cfg->im_args[511] = L'\0';
        }

        GetPrivateProfileStringW(L"ifcover", L"SusieExclude", L"", cfg->susie_exclude, 512, ini);
        GetPrivateProfileStringW(L"ifcover", L"SusiePriority", L"", cfg->susie_priority, 512, ini);
        GetPrivateProfileStringW(L"ifcover", L"SusieExtRules", L"", cfg->susie_ext_rules, 2048, ini);
        GetPrivateProfileStringW(L"ifcover", L"PreviewOnlyExts", IFCOVER_DEFAULT_PREVIEW_ONLY_EXTS, cfg->preview_only_exts, 512, ini);
    }
}

int ifcover_save_config(const IfCoverConfig *cfg)
{
    wchar_t ini[MAX_PATH * 2];
    wchar_t num[32];
    const wchar_t *sort_str;
    const wchar_t *fb_str;

    if (!cfg || !get_ini_path(ini, (DWORD)(sizeof(ini) / sizeof(ini[0]))))
        return 0;

    swprintf(num, 32, L"%d", cfg->max_picture_size);
    if (!WritePrivateProfileStringW(L"ifcover", L"MaxPictureSize", num, ini))
        return 0;

    swprintf(num, 32, L"%d", cfg->max_preview_size);
    WritePrivateProfileStringW(L"ifcover", L"MaxPreviewSize", num, ini);

    swprintf(num, 32, L"%d", cfg->pdf_dpi);
    WritePrivateProfileStringW(L"ifcover", L"PdfDpi", num, ini);

    WritePrivateProfileStringW(L"ifcover", L"RarFastFirstImage", cfg->rar_fast_first_image ? L"1" : L"0", ini);
    WritePrivateProfileStringW(L"ifcover", L"PreferCoverName", cfg->prefer_cover_name ? L"1" : L"0", ini);
    WritePrivateProfileStringW(L"ifcover", L"OverlayBadge",
        (cfg->overlay_badge == 2) ? L"2" : (cfg->overlay_badge ? L"1" : L"0"), ini);

    if (cfg->sort_order == IFCOVER_SORT_NAME)
        sort_str = L"name";
    else if (cfg->sort_order == IFCOVER_SORT_ARCHIVE)
        sort_str = L"archive";
    else
        sort_str = L"natural";
    WritePrivateProfileStringW(L"ifcover", L"SortOrder", sort_str, ini);

    WritePrivateProfileStringW(L"ifcover", L"UseImageMagick", cfg->use_imagemagick ? L"1" : L"0", ini);

    if (cfg->fallback_order == IFCOVER_FALLBACK_MAGICK_FIRST)
        fb_str = L"magick";
    else if (cfg->fallback_order == IFCOVER_FALLBACK_MAGICK_ONLY)
        fb_str = L"magick_only";
    else if (cfg->fallback_order == IFCOVER_FALLBACK_NONE)
        fb_str = L"none";
    else
        fb_str = L"susie";
    WritePrivateProfileStringW(L"ifcover", L"FallbackOrder", fb_str, ini);

    swprintf(num, 32, L"%d", cfg->im_timeout_ms);
    WritePrivateProfileStringW(L"ifcover", L"ImageMagickTimeoutMs", num, ini);

    WritePrivateProfileStringW(L"ifcover", L"ImageMagickExe",
        cfg->im_exe[0] ? cfg->im_exe : IFCOVER_DEFAULT_IM_EXE, ini);
    WritePrivateProfileStringW(L"ifcover", L"ImageMagickArgs",
        cfg->im_args[0] ? cfg->im_args : IFCOVER_DEFAULT_IM_ARGS, ini);
    WritePrivateProfileStringW(L"ifcover", L"SusieExclude", cfg->susie_exclude, ini);
    WritePrivateProfileStringW(L"ifcover", L"SusiePriority", cfg->susie_priority, ini);
    WritePrivateProfileStringW(L"ifcover", L"SusieExtRules", cfg->susie_ext_rules, ini);
    WritePrivateProfileStringW(L"ifcover", L"PreviewOnlyExts", cfg->preview_only_exts, ini);
    return 1;
}

int ifcover_is_preview_only_ext(const IfCoverConfig *cfg, const wchar_t *ext)
{
    const wchar_t *p;

    if (!cfg || !cfg->preview_only_exts[0])
        return 0;

    p = cfg->preview_only_exts;
    while (*p) {
        const wchar_t *tok;
        size_t tlen = 0;

        while (*p == L';' || *p == L',' || *p == L' ' || *p == L'\t')
            p++;
        if (!*p)
            break;

        tok = p;
        while (*p && *p != L';' && *p != L',' && *p != L' ' && *p != L'\t') {
            p++;
            tlen++;
        }

        /* Allow wildcard "*" or "all" for all formats */
        if ((tlen == 1 && tok[0] == L'*') ||
            (tlen == 3 && _wcsnicmp(tok, L"all", 3) == 0)) {
            return 1;
        }

        /* Strip optional leading "*." or "." */
        if (tlen >= 2 && tok[0] == L'*' && tok[1] == L'.') {
            tok += 2;
            tlen -= 2;
        } else if (tlen >= 1 && tok[0] == L'.') {
            tok += 1;
            tlen -= 1;
        }

        if (ext && ext[0] && tlen > 0 && wcslen(ext) == tlen &&
            _wcsnicmp(tok, ext, tlen) == 0) {
            return 1;
        }
    }

    return 0;
}
