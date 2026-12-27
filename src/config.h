#ifndef IFCOVER_CONFIG_H
#define IFCOVER_CONFIG_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

enum {
    IFCOVER_SORT_NATURAL = 0,
    IFCOVER_SORT_NAME    = 1,
    IFCOVER_SORT_ARCHIVE = 2
};

enum {
    IFCOVER_FALLBACK_SUSIE_FIRST = 0, /* Susie -> (ImageMagick if enabled) */
    IFCOVER_FALLBACK_MAGICK_FIRST = 1,/* (ImageMagick if enabled) -> Susie */
    IFCOVER_FALLBACK_MAGICK_ONLY = 2, /* ImageMagick only (if enabled), no Susie */
    IFCOVER_FALLBACK_NONE        = 3  /* WIC only */
};

#define IFCOVER_DEFAULT_IM_EXE  L"magick.exe"
#define IFCOVER_DEFAULT_IM_ARGS L"{in} {resize} -background white -alpha remove -alpha off -depth 8 bmp3:-"
#define IFCOVER_DEFAULT_PREVIEW_ONLY_EXTS \
    L"*.PDF;*.EPUB;*.AZW3;*.MOBI;*.AZW;*.PRC;*.FB2;*.DOCX;*.XLSX;*.PPTX;*.ODT;*.ODS;*.ODP;" \
    L"*.ZIP;*.CBZ;*.RAR;*.CBR;*.7Z;*.CB7;*.CBT;*.TAR;*.LZH;*.LHA;" \
    L"*.MP3;*.FLAC;*.M4A;*.M4B;*.OGG;*.OPUS;*.WMA;*.WAV;*.AIF;*.AIFF;*.DSF;*.WV;*.APE;*.MPC;*.MKA;" \
    L"*.MP4;*.M4V;*.MOV;*.MKV;*.WEBM"

typedef struct IfCoverConfig {
    int     max_picture_size;     /* Max pixel dimension for PDF in GetPicture (default 1600) */
    int     max_preview_size;     /* Max pixel dimension in GetPreview (default 512) */
    int     pdf_dpi;              /* Base DPI for PDF in GetPicture (default 150) */
    int     rar_fast_first_image; /* Use UnRAR DLL first-image fast path for RAR (default 1) */
    int     prefer_cover_name;    /* Prefer cover/folder/front/表紙 filenames in archives (default 1) */
    int     sort_order;           /* 0=natural, 1=name, 2=archive (default 0) */
    int     overlay_badge;        /* 0=off, 1=all, 2=preview-only (default 0) */
    int     use_imagemagick;      /* 0=off (default), 1=on */
    int     fallback_order;       /* IFCOVER_FALLBACK_* (default SUSIE_FIRST) */
    int     im_timeout_ms;        /* Process timeout in ms (default 10000) */
    wchar_t im_exe[MAX_PATH];     /* Executable name or path (default magick.exe) */
    wchar_t im_args[512];         /* Argument template */
    wchar_t susie_exclude[512];     /* Semicolon/comma-separated sibling plugin names to exclude */
    wchar_t susie_priority[512];    /* Comma/semicolon-separated sibling plugin priority order */
    wchar_t susie_ext_rules[2048];  /* Pipe-separated plugin=*.ext1;*.ext2 rules */
    wchar_t preview_only_exts[512]; /* Semicolon-separated extensions (or *) to handle in GetPreview only */
} IfCoverConfig;

void ifcover_set_module(HMODULE hModule);
HMODULE ifcover_get_module(void);

/* Writes plugin directory ending with '\\' (returns length, 0 on failure) */
DWORD ifcover_get_plugin_dir(wchar_t *buf, DWORD cap);

/* Loads a companion DLL from <plugin_dir>, <plugin_dir>\.., or default search path */
HMODULE ifcover_load_companion_dll(const wchar_t *dll_name);

/* Reads/writes optional ifcover.ini next to the plugin */
void ifcover_get_config(IfCoverConfig *cfg);
int  ifcover_save_config(const IfCoverConfig *cfg);

/* Returns 1 if ext (without dot, or NULL) is configured as preview-only */
int  ifcover_is_preview_only_ext(const IfCoverConfig *cfg, const wchar_t *ext);

#endif /* IFCOVER_CONFIG_H */
