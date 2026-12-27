#include "susie.h"
#include "config.h"
#include "dib.h"
#include "badge.h"
#include "config_dlg.h"
#include "pdf_handler.h"
#include "archive_handler.h"
#include "mobi_handler.h"
#include "fb2_handler.h"
#include "cad_handler.h"
#include "raw_handler.h"
#include "audio_handler.h"
#include "thumb_handler.h"
#include "version_info.h"
#include <stdlib.h>

#ifndef IFCOVER_VERSION
#define IFCOVER_VERSION "v1.3.1"
#endif
#ifndef IFCOVER_BUILD_DATE
#define IFCOVER_BUILD_DATE "unknown"
#endif
#define IFC_W2(x) L##x
#define IFC_W(x)  IFC_W2(x)
#include <string.h>
#include <wchar.h>

static const char *const g_plugin_info_a[] = {
    "00IN",
    "PDF, Archive, RAW & Media Cover Plug-in (ifcover) " IFCOVER_VERSION " (" IFCOVER_BUILD_DATE ")",
    "*.PDF;*.AI;*.EPUB;*.AZW3;*.MOBI;*.AZW;*.PRC;*.FB2;*.DWG;*.DXF;*.PSD;*.PSB;*.BLEND;*.DOCX;*.XLSX;*.PPTX;*.ODT;*.ODS;*.ODP;*.ZIP;*.CBZ;*.RAR;*.CBR;*.7Z;*.CB7;*.CBT;*.TAR;*.LZH;*.LHA",
    "PDF / Ebook / CAD / Design / Office / Archive Cover",
    "*.DNG;*.CR2;*.CR3;*.CRW;*.NEF;*.NRW;*.ARW;*.SR2;*.SRF;*.ORF;*.RW2;*.RAF;*.PEF;*.RWL;*.SRW;*.X3F;*.MRW;*.MDC;*.DCR;*.K25;*.KDC;*.ERF;*.IIQ;*.3FR;*.FFF;*.MEF;*.MOS;*.RMF;*.STI;*.RAW",
    "Camera RAW Preview",
    "*.MP3;*.FLAC;*.M4A;*.M4B;*.OGG;*.OPUS;*.WMA;*.WAV;*.AIF;*.AIFF;*.DSF;*.WV;*.APE;*.MPC;*.MKA;*.MP4;*.M4V;*.MOV;*.MKV;*.WEBM",
    "Audio / Video Cover Art"
};

static const wchar_t *const g_plugin_info_w[] = {
    L"00IN",
    L"PDF, Archive, RAW & Media Cover Plug-in (ifcover) " IFC_W(IFCOVER_VERSION) L" (" IFC_W(IFCOVER_BUILD_DATE) L")",
    L"*.PDF;*.AI;*.EPUB;*.AZW3;*.MOBI;*.AZW;*.PRC;*.FB2;*.DWG;*.DXF;*.PSD;*.PSB;*.BLEND;*.DOCX;*.XLSX;*.PPTX;*.ODT;*.ODS;*.ODP;*.ZIP;*.CBZ;*.RAR;*.CBR;*.7Z;*.CB7;*.CBT;*.TAR;*.LZH;*.LHA",
    L"PDF / Ebook / CAD / Design / Office / Archive Cover",
    L"*.DNG;*.CR2;*.CR3;*.CRW;*.NEF;*.NRW;*.ARW;*.SR2;*.SRF;*.ORF;*.RW2;*.RAF;*.PEF;*.RWL;*.SRW;*.X3F;*.MRW;*.MDC;*.DCR;*.K25;*.KDC;*.ERF;*.IIQ;*.3FR;*.FFF;*.MEF;*.MOS;*.RMF;*.STI;*.RAW",
    L"Camera RAW Preview",
    L"*.MP3;*.FLAC;*.M4A;*.M4B;*.OGG;*.OPUS;*.WMA;*.WAV;*.AIF;*.AIFF;*.DSF;*.WV;*.APE;*.MPC;*.MKA;*.MP4;*.M4V;*.MOV;*.MKV;*.WEBM",
    L"Audio / Video Cover Art"
};

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        ifcover_set_module((HMODULE)hinstDLL);
        ifcover_dib_init();
        ifcover_pdf_init();
        ifcover_archive_init();
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (lpvReserved == NULL) {
            ifcover_archive_shutdown();
            ifcover_pdf_shutdown();
            ifcover_dib_shutdown();
        }
    }
    return TRUE;
}

/* -------------------------------------------------------------------------
 * Header & extension detection helpers
 * ------------------------------------------------------------------------- */

static const wchar_t *get_ext_w(const wchar_t *path)
{
    const wchar_t *dot = NULL;
    const wchar_t *p = path;
    if (!path) return NULL;
    while (*p) {
        if (*p == L'/' || *p == L'\\')
            dot = NULL;
        else if (*p == L'.')
            dot = p + 1;
        p++;
    }
    return dot;
}

static int is_pdf_magic(const uint8_t *buf, size_t len)
{
    size_t limit = (len < 1024) ? len : 1024;
    size_t i;
    if (limit < 5) return 0;
    for (i = 0; i + 5 <= limit; i++) {
        if (buf[i] == '%' && memcmp(buf + i, "%PDF-", 5) == 0)
            return 1;
    }
    return 0;
}

static int is_zip_magic(const uint8_t *buf, size_t len)
{
    if (len < 4) return 0;
    return (buf[0] == 'P' && buf[1] == 'K' &&
            ((buf[2] == 3 && buf[3] == 4) || (buf[2] == 5 && buf[3] == 6)));
}

static int is_rar_magic(const uint8_t *buf, size_t len)
{
    if (len >= 7 && memcmp(buf, "Rar!\x1a\x07\x00", 7) == 0)
        return 1;
    if (len >= 8 && memcmp(buf, "Rar!\x1a\x07\x01\x00", 8) == 0)
        return 1;
    return 0;
}

static int is_7z_magic(const uint8_t *buf, size_t len)
{
    static const uint8_t sig[6] = { '7', 'z', 0xBC, 0xAF, 0x27, 0x1C };
    return (len >= 6 && memcmp(buf, sig, 6) == 0);
}

static int is_lzh_magic(const uint8_t *buf, size_t len)
{
    return (len >= 7 &&
            buf[2] == '-' && buf[3] == 'l' &&
            (buf[4] == 'h' || buf[4] == 'z') &&
            buf[6] == '-');
}

static int is_tar_magic(const uint8_t *buf, size_t len)
{
    if (len >= 263 && memcmp(buf + 257, "ustar", 5) == 0)
        return 1;
    /* Legacy v7 tar header checksum verification (512-byte header) */
    if (len >= 512 && buf[0] != 0) {
        uint32_t stored = 0, calc = 0;
        int i, has_digits = 0;
        for (i = 148; i < 156; i++) {
            if (buf[i] >= '0' && buf[i] <= '7') {
                stored = (stored << 3) | (uint32_t)(buf[i] - '0');
                has_digits = 1;
            }
        }
        if (has_digits) {
            for (i = 0; i < 512; i++)
                calc += (i >= 148 && i < 156) ? (uint32_t)' ' : (uint32_t)buf[i];
            if (calc == stored)
                return 1;
        }
    }
    return 0;
}

static int is_archive_magic(const uint8_t *buf, size_t len)
{
    return (is_zip_magic(buf, len) ||
            is_rar_magic(buf, len) ||
            is_7z_magic(buf, len) ||
            is_lzh_magic(buf, len) ||
            is_tar_magic(buf, len));
}

static int is_supported_archive_ext(const wchar_t *ext)
{
    static const wchar_t *const exts[] = {
        L"epub", L"zip", L"cbz", L"rar", L"cbr", L"7z", L"cb7", L"cbt", L"tar", L"lzh", L"lha"
    };
    size_t i;
    if (!ext) return 0;
    for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (_wcsicmp(ext, exts[i]) == 0)
            return 1;
    }
    return 0;
}

static int is_supported_office_ext(const wchar_t *ext)
{
    static const wchar_t *const exts[] = {
        L"docx", L"xlsx", L"pptx", L"odt", L"ods", L"odp"
    };
    size_t i;
    if (!ext) return 0;
    for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (_wcsicmp(ext, exts[i]) == 0)
            return 1;
    }
    return 0;
}

static int is_supported_mobi_ext(const wchar_t *ext)
{
    static const wchar_t *const exts[] = {
        L"azw3", L"mobi", L"azw", L"prc"
    };
    size_t i;
    if (!ext) return 0;
    for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (_wcsicmp(ext, exts[i]) == 0)
            return 1;
    }
    return 0;
}

static int is_epub_zip_header(const uint8_t *buf, size_t len)
{
    if (!is_zip_magic(buf, len) || len < 58)
        return 0;
    return (memcmp(buf + 30, "mimetype", 8) == 0 &&
            memcmp(buf + 38, "application/epub+zip", 20) == 0);
}

static wchar_t *ansi_to_wide(LPCSTR s)
{
    int need;
    wchar_t *w;
    if (!s) return NULL;
    need = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    w = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_ACP, 0, s, -1, w, need) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

enum {
    INPUT_KIND_ARCHIVE = 0,
    INPUT_KIND_PDF     = 1,
    INPUT_KIND_MOBI    = 2,
    INPUT_KIND_FB2     = 3,
    INPUT_KIND_DWG     = 4,
    INPUT_KIND_DXF     = 5,
    INPUT_KIND_RAW     = 6,
    INPUT_KIND_AUDIO   = 7,
    INPUT_KIND_THUMB   = 8
};

static int detect_input_kind(const IfCoverInput *in, char *badge_label, size_t badge_cap)
{
    uint8_t hdr[2048];
    size_t hdr_len = 0;
    const wchar_t *ext = (!in->is_memory && in->path) ? get_ext_w(in->path) : NULL;

    if (badge_label && badge_cap > 0)
        badge_label[0] = '\0';

    if (in->is_memory) {
        hdr_len = (in->mem_size < sizeof(hdr)) ? in->mem_size : sizeof(hdr);
        if (hdr_len > 0)
            memcpy(hdr, in->mem, hdr_len);
    } else if (in->path && in->path[0]) {
        HANDLE h = CreateFileW(
            in->path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD got = 0;
            if (in->offset > 0) {
                LARGE_INTEGER li;
                li.QuadPart = (LONGLONG)in->offset;
                SetFilePointerEx(h, li, NULL, FILE_BEGIN);
            }
            if (ReadFile(h, hdr, sizeof(hdr), &got, NULL))
                hdr_len = got;
            CloseHandle(h);
        }
    }

    if (badge_label && badge_cap > 1) {
        if (ext && ext[0]) {
            size_t i = 0;
            while (ext[i] && i + 1 < badge_cap && i < 6) {
                wchar_t c = ext[i];
                if (c >= L'a' && c <= L'z') c = (wchar_t)(c - L'a' + L'A');
                badge_label[i] = (c < 128) ? (char)c : '?';
                i++;
            }
            badge_label[i] = '\0';
        } else if (hdr_len > 0) {
            const char *lbl = "ARC";
            if (is_pdf_magic(hdr, hdr_len)) lbl = "PDF";
            else if (ifcover_is_mobi_magic(hdr, hdr_len)) lbl = "MOBI";
            else if (ifcover_is_fb2_magic(hdr, hdr_len)) lbl = "FB2";
            else if (ifcover_is_dwg_magic(hdr, hdr_len)) lbl = "DWG";
            else if (ifcover_is_dxf_magic(hdr, hdr_len)) lbl = "DXF";
            else if (ifcover_is_thumb_magic(hdr, hdr_len, 0)) lbl = (hdr[0] == '8') ? "PSD" : "BLEND";
            else if (ifcover_is_audio_magic(hdr, hdr_len, 0)) lbl = "MEDIA";
            else if (ifcover_is_raw_magic(hdr, hdr_len, 0)) lbl = "RAW";
            else if (is_epub_zip_header(hdr, hdr_len)) lbl = "EPUB";
            else if (is_zip_magic(hdr, hdr_len)) lbl = "ZIP";
            else if (is_rar_magic(hdr, hdr_len)) lbl = "RAR";
            else if (is_7z_magic(hdr, hdr_len)) lbl = "7Z";
            else if (is_lzh_magic(hdr, hdr_len)) lbl = "LZH";
            else if (is_tar_magic(hdr, hdr_len)) lbl = "TAR";
            strncpy(badge_label, lbl, badge_cap - 1);
            badge_label[badge_cap - 1] = '\0';
        }
    }

    if (hdr_len > 0) {
        int has_raw_ext = (ext && ifcover_is_supported_raw_ext(ext));
        int has_audio_ext = (ext && ifcover_is_supported_audio_ext(ext));
        int has_thumb_ext = (ext && ifcover_is_supported_thumb_ext(ext));
        if (is_pdf_magic(hdr, hdr_len))
            return INPUT_KIND_PDF;
        if (ifcover_is_mobi_magic(hdr, hdr_len))
            return INPUT_KIND_MOBI;
        if (ifcover_is_fb2_magic(hdr, hdr_len))
            return INPUT_KIND_FB2;
        if (ifcover_is_dwg_magic(hdr, hdr_len))
            return INPUT_KIND_DWG;
        if (ifcover_is_dxf_magic(hdr, hdr_len))
            return INPUT_KIND_DXF;
        if (ifcover_is_thumb_magic(hdr, hdr_len, has_thumb_ext))
            return INPUT_KIND_THUMB;
        if (ifcover_is_audio_magic(hdr, hdr_len, has_audio_ext))
            return INPUT_KIND_AUDIO;
        if (ifcover_is_raw_magic(hdr, hdr_len, has_raw_ext))
            return INPUT_KIND_RAW;
        if (has_raw_ext && !is_archive_magic(hdr, hdr_len))
            return INPUT_KIND_RAW;
        return INPUT_KIND_ARCHIVE;
    }

    if (ext) {
        if (_wcsicmp(ext, L"pdf") == 0 || _wcsicmp(ext, L"ai") == 0) return INPUT_KIND_PDF;
        if (is_supported_mobi_ext(ext)) return INPUT_KIND_MOBI;
        if (_wcsicmp(ext, L"fb2") == 0) return INPUT_KIND_FB2;
        if (_wcsicmp(ext, L"dwg") == 0) return INPUT_KIND_DWG;
        if (_wcsicmp(ext, L"dxf") == 0) return INPUT_KIND_DXF;
        if (ifcover_is_supported_thumb_ext(ext)) return INPUT_KIND_THUMB;
        if (ifcover_is_supported_audio_ext(ext)) return INPUT_KIND_AUDIO;
        if (ifcover_is_supported_raw_ext(ext)) return INPUT_KIND_RAW;
    }
    return INPUT_KIND_ARCHIVE;
}

/* -------------------------------------------------------------------------
 * Susie 00IN exported functions (Unicode *W, ANSI, and ConfigurationDlg)
 * ------------------------------------------------------------------------- */

int WINAPI GetPluginInfo(int infono, LPSTR buf, int buflen)
{
    const char *src;
    size_t slen, copy_len;

    if (!buf || buflen <= 0 || infono < 0 ||
        infono >= (int)(sizeof(g_plugin_info_a) / sizeof(g_plugin_info_a[0]))) {
        return 0;
    }

    src = g_plugin_info_a[infono];
    slen = strlen(src);
    copy_len = (slen < (size_t)(buflen - 1)) ? slen : (size_t)(buflen - 1);
    memcpy(buf, src, copy_len);
    buf[copy_len] = '\0';
    return (int)copy_len;
}

int WINAPI GetPluginInfoW(int infono, LPWSTR buf, int buflen)
{
    const wchar_t *src;
    size_t slen, copy_len;

    if (!buf || buflen <= 0 || infono < 0 ||
        infono >= (int)(sizeof(g_plugin_info_w) / sizeof(g_plugin_info_w[0]))) {
        return 0;
    }

    src = g_plugin_info_w[infono];
    slen = wcslen(src);
    copy_len = (slen < (size_t)(buflen - 1)) ? slen : (size_t)(buflen - 1);
    memcpy(buf, src, copy_len * sizeof(wchar_t));
    buf[copy_len] = L'\0';
    return (int)copy_len;
}

int WINAPI IsSupportedW(LPCWSTR filename, void *dw)
{
    uint8_t local_buf[2048];
    const uint8_t *hdr = NULL;
    size_t hdr_len = 0;
    const wchar_t *ext = (filename && filename[0]) ? get_ext_w(filename) : NULL;

    if (((ULONG_PTR)dw & ~(ULONG_PTR)0xFFFFULL) == 0) {
        HANDLE h = (HANDLE)dw;
        if (h != NULL && h != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER zero = {{0}}, saved = {{0}};
            DWORD got = 0;
            BOOL has_pos = SetFilePointerEx(h, zero, &saved, FILE_CURRENT);
            if (ReadFile(h, local_buf, sizeof(local_buf), &got, NULL) && got > 0) {
                hdr = local_buf;
                hdr_len = got;
            }
            if (has_pos)
                SetFilePointerEx(h, saved, NULL, FILE_BEGIN);
        }
    } else {
        hdr = (const uint8_t *)dw;
        hdr_len = 2048;
    }

    if (!hdr || hdr_len < 4)
        return 0;

    if (ext) {
        if (_wcsicmp(ext, L"pdf") == 0 || _wcsicmp(ext, L"ai") == 0)
            return is_pdf_magic(hdr, hdr_len);
        if (is_supported_mobi_ext(ext))
            return ifcover_is_mobi_magic(hdr, hdr_len);
        if (_wcsicmp(ext, L"fb2") == 0)
            return ifcover_is_fb2_magic(hdr, hdr_len);
        if (_wcsicmp(ext, L"dwg") == 0)
            return ifcover_is_dwg_magic(hdr, hdr_len);
        if (_wcsicmp(ext, L"dxf") == 0)
            return ifcover_is_dxf_magic(hdr, hdr_len);
        if (ifcover_is_supported_thumb_ext(ext))
            return ifcover_is_thumb_magic(hdr, hdr_len, 1);
        if (ifcover_is_supported_audio_ext(ext))
            return ifcover_is_audio_magic(hdr, hdr_len, 1);
        if (ifcover_is_supported_raw_ext(ext))
            return ifcover_is_raw_magic(hdr, hdr_len, 1);
        if (is_supported_office_ext(ext))
            return is_zip_magic(hdr, hdr_len);
        if (is_supported_archive_ext(ext))
            return is_archive_magic(hdr, hdr_len);
        return 0;
    }

    if (is_pdf_magic(hdr, hdr_len))
        return 1;
    if (ifcover_is_mobi_magic(hdr, hdr_len))
        return 1;
    if (ifcover_is_fb2_magic(hdr, hdr_len))
        return 1;
    if (ifcover_is_dwg_magic(hdr, hdr_len))
        return 1;
    if (ifcover_is_dxf_magic(hdr, hdr_len))
        return 1;
    if (ifcover_is_thumb_magic(hdr, hdr_len, 0))
        return 1;
    if (ifcover_is_audio_magic(hdr, hdr_len, 0))
        return 1;
    if (ifcover_is_raw_magic(hdr, hdr_len, 0))
        return 1;
    if (is_rar_magic(hdr, hdr_len) || is_7z_magic(hdr, hdr_len) ||
        is_lzh_magic(hdr, hdr_len) || is_tar_magic(hdr, hdr_len))
        return 1;
    if (is_epub_zip_header(hdr, hdr_len))
        return 1;

    return 0;
}

int WINAPI IsSupported(LPCSTR filename, void *dw)
{
    wchar_t *wname = ansi_to_wide(filename);
    int ret = IsSupportedW(wname, dw);
    free(wname);
    return ret;
}

static int build_input_w(LPCWSTR buf, LONG_PTR len, unsigned int flag, IfCoverInput *in)
{
    unsigned int mode = flag & 7u;
    memset(in, 0, sizeof(*in));
    if (mode == SPI_INPUT_DISK) {
        if (!buf || !buf[0]) return SPI_FILE_READ_ERROR;
        in->is_memory = 0;
        in->path = buf;
        in->offset = len;
        return SPI_ALL_RIGHT;
    } else if (mode == SPI_INPUT_MEMORY) {
        if (!buf || len <= 0) return SPI_NOT_SUPPORT;
        in->is_memory = 1;
        in->mem = (const uint8_t *)buf;
        in->mem_size = (size_t)len;
        return SPI_ALL_RIGHT;
    }
    return SPI_NOT_SUPPORT;
}

static int is_preview_only_input(const IfCoverConfig *cfg, const IfCoverInput *in,
                                 const char *badge_label, int kind)
{
    if (!cfg || !cfg->preview_only_exts[0])
        return 0;
    if (in && !in->is_memory && in->path) {
        const wchar_t *ext = get_ext_w(in->path);
        if (ext && ifcover_is_preview_only_ext(cfg, ext))
            return 1;
    }
    if (badge_label && badge_label[0]) {
        wchar_t wlbl[16];
        size_t i = 0;
        while (badge_label[i] && i + 1 < 16) {
            wlbl[i] = (wchar_t)(unsigned char)badge_label[i];
            i++;
        }
        wlbl[i] = L'\0';
        if (ifcover_is_preview_only_ext(cfg, wlbl))
            return 1;
    }
    if (kind == INPUT_KIND_PDF && ifcover_is_preview_only_ext(cfg, L"PDF"))
        return 1;
    if (kind == INPUT_KIND_AUDIO &&
        (ifcover_is_preview_only_ext(cfg, L"MP3") || ifcover_is_preview_only_ext(cfg, L"MP4")))
        return 1;
    return 0;
}

int WINAPI GetPictureInfoW(LPCWSTR buf, LONG_PTR len, unsigned int flag, PictureInfo *lpInfo)
{
    IfCoverInput in;
    IfCoverConfig cfg;
    char badge_label[16] = "";
    int err, kind;

    if (!lpInfo)
        return SPI_OTHER_ERROR;

    err = build_input_w(buf, len, flag, &in);
    if (err != SPI_ALL_RIGHT)
        return err;

    kind = detect_input_kind(&in, badge_label, sizeof(badge_label));
    ifcover_get_config(&cfg);
    if (is_preview_only_input(&cfg, &in, badge_label, kind))
        return SPI_NOT_SUPPORT;
    if (kind == INPUT_KIND_PDF)
        return ifcover_pdf_get_info(&in, lpInfo);
    if (kind == INPUT_KIND_MOBI)
        return ifcover_mobi_get_info(&in, lpInfo);
    if (kind == INPUT_KIND_FB2)
        return ifcover_fb2_get_info(&in, lpInfo);
    if (kind == INPUT_KIND_DWG)
        return ifcover_dwg_get_info(&in, lpInfo);
    if (kind == INPUT_KIND_DXF)
        return ifcover_dxf_get_info(&in, lpInfo);
    if (kind == INPUT_KIND_RAW)
        return ifcover_raw_get_info(&in, lpInfo);
    if (kind == INPUT_KIND_THUMB)
        return ifcover_thumb_get_info(&in, lpInfo);
    if (kind == INPUT_KIND_AUDIO)
        return ifcover_audio_get_info(&in, lpInfo);

    return ifcover_archive_get_info(&in, lpInfo);
}

int WINAPI GetPictureInfo(LPCSTR buf, LONG_PTR len, unsigned int flag, PictureInfo *lpInfo)
{
    if ((flag & 7u) == SPI_INPUT_DISK) {
        wchar_t *wpath = ansi_to_wide(buf);
        int ret;
        if (!wpath) return SPI_NO_MEMORY;
        ret = GetPictureInfoW(wpath, len, flag, lpInfo);
        free(wpath);
        return ret;
    }
    return GetPictureInfoW((LPCWSTR)buf, len, flag, lpInfo);
}

static int get_image_common_w(
    LPCWSTR buf,
    LONG_PTR len,
    unsigned int flag,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm,
    SUSIE_PROGRESS lpProgressCallback,
    LONG_PTR lData)
{
    IfCoverInput in;
    char badge_label[16] = "";
    int err, kind;

    if (!pHBInfo || !pHBm)
        return SPI_OTHER_ERROR;
    *pHBInfo = NULL;
    *pHBm = NULL;

    err = build_input_w(buf, len, flag, &in);
    if (err != SPI_ALL_RIGHT)
        return err;

    if (lpProgressCallback && lpProgressCallback(0, 100, lData) != 0)
        return SPI_ABORT;

    kind = detect_input_kind(&in, badge_label, sizeof(badge_label));
    if (!is_preview) {
        IfCoverConfig cfg;
        ifcover_get_config(&cfg);
        if (is_preview_only_input(&cfg, &in, badge_label, kind))
            return SPI_NOT_SUPPORT;
    }
    if (kind == INPUT_KIND_PDF)
        err = ifcover_pdf_render(&in, is_preview, pHBInfo, pHBm);
    else if (kind == INPUT_KIND_MOBI)
        err = ifcover_mobi_render(&in, is_preview, pHBInfo, pHBm);
    else if (kind == INPUT_KIND_FB2)
        err = ifcover_fb2_render(&in, is_preview, pHBInfo, pHBm);
    else if (kind == INPUT_KIND_DWG)
        err = ifcover_dwg_render(&in, is_preview, pHBInfo, pHBm);
    else if (kind == INPUT_KIND_DXF)
        err = ifcover_dxf_render(&in, is_preview, pHBInfo, pHBm);
    else if (kind == INPUT_KIND_RAW)
        err = ifcover_raw_render(&in, is_preview, pHBInfo, pHBm);
    else if (kind == INPUT_KIND_THUMB)
        err = ifcover_thumb_render(&in, is_preview, pHBInfo, pHBm);
    else if (kind == INPUT_KIND_AUDIO)
        err = ifcover_audio_render(&in, is_preview, pHBInfo, pHBm);
    else
        err = ifcover_archive_render(&in, is_preview, pHBInfo, pHBm);

    if (err == SPI_ALL_RIGHT && *pHBInfo && *pHBm) {
        IfCoverConfig cfg;
        ifcover_get_config(&cfg);
        if (badge_label[0] &&
            (cfg.overlay_badge == 1 || (cfg.overlay_badge == 2 && is_preview))) {
            ifcover_draw_format_badge(*pHBInfo, *pHBm, badge_label);
        }
    }

    if (err == SPI_ALL_RIGHT && lpProgressCallback)
        lpProgressCallback(100, 100, lData);

    return err;
}

int WINAPI GetPictureW(
    LPCWSTR buf,
    LONG_PTR len,
    unsigned int flag,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm,
    SUSIE_PROGRESS lpProgressCallback,
    LONG_PTR lData)
{
    return get_image_common_w(buf, len, flag, 0, pHBInfo, pHBm, lpProgressCallback, lData);
}

int WINAPI GetPicture(
    LPCSTR buf,
    LONG_PTR len,
    unsigned int flag,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm,
    SUSIE_PROGRESS lpProgressCallback,
    LONG_PTR lData)
{
    if ((flag & 7u) == SPI_INPUT_DISK) {
        wchar_t *wpath = ansi_to_wide(buf);
        int ret;
        if (!wpath) return SPI_NO_MEMORY;
        ret = GetPictureW(wpath, len, flag, pHBInfo, pHBm, lpProgressCallback, lData);
        free(wpath);
        return ret;
    }
    return GetPictureW((LPCWSTR)buf, len, flag, pHBInfo, pHBm, lpProgressCallback, lData);
}

int WINAPI GetPreviewW(
    LPCWSTR buf,
    LONG_PTR len,
    unsigned int flag,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm,
    SUSIE_PROGRESS lpProgressCallback,
    LONG_PTR lData)
{
    return get_image_common_w(buf, len, flag, 1, pHBInfo, pHBm, lpProgressCallback, lData);
}

int WINAPI GetPreview(
    LPCSTR buf,
    LONG_PTR len,
    unsigned int flag,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm,
    SUSIE_PROGRESS lpProgressCallback,
    LONG_PTR lData)
{
    if ((flag & 7u) == SPI_INPUT_DISK) {
        wchar_t *wpath = ansi_to_wide(buf);
        int ret;
        if (!wpath) return SPI_NO_MEMORY;
        ret = GetPreviewW(wpath, len, flag, pHBInfo, pHBm, lpProgressCallback, lData);
        free(wpath);
        return ret;
    }
    return GetPreviewW((LPCWSTR)buf, len, flag, pHBInfo, pHBm, lpProgressCallback, lData);
}

int WINAPI ConfigurationDlg(HWND parent, int fnc)
{
    return ifcover_configuration_dlg(parent, fnc);
}
