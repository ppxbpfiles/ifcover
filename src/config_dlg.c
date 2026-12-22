#include "config_dlg.h"
#include "config.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum {
    IDC_EDIT_MAX_PIC   = 1001,
    IDC_EDIT_MAX_PREV  = 1002,
    IDC_EDIT_PDF_DPI   = 1003,
    IDC_COMBO_SORT     = 1004,
    IDC_CHK_COVER      = 1005,
    IDC_CHK_RAR_FAST   = 1006,
    IDC_CHK_BADGE      = 1007,
    IDC_COMBO_FALLBACK = 1008,
    IDC_EDIT_SUSIE_EX  = 1009,
    IDC_EDIT_IM_EXE    = 1010,
    IDC_EDIT_IM_ARGS   = 1011,
    IDC_EDIT_PREV_ONLY = 1012
};

/* Unified UI dropdown indices for "標準で開けない画像の処理" */
enum {
    UI_FB_SUSIE_ONLY  = 0, /* FallbackOrder=susie,       UseImageMagick=0 (default) */
    UI_FB_SUSIE_IM    = 1, /* FallbackOrder=susie,       UseImageMagick=1 */
    UI_FB_IM_SUSIE    = 2, /* FallbackOrder=magick,      UseImageMagick=1 */
    UI_FB_IM_ONLY     = 3, /* FallbackOrder=magick_only, UseImageMagick=1 */
    UI_FB_NONE        = 4  /* FallbackOrder=none,        UseImageMagick=0 */
};

typedef struct DlgBuf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} DlgBuf;

static int db_reserve(DlgBuf *b, size_t extra)
{
    if (b->len + extra <= b->cap) return 1;
    size_t nc = b->cap ? b->cap * 2 : 2048;
    while (nc < b->len + extra) nc *= 2;
    uint8_t *nd = (uint8_t *)realloc(b->data, nc);
    if (!nd) return 0;
    b->data = nd;
    b->cap = nc;
    return 1;
}

static void db_align4(DlgBuf *b)
{
    while (b->len & 3) {
        if (!db_reserve(b, 1)) return;
        b->data[b->len++] = 0;
    }
}

static void db_write(DlgBuf *b, const void *src, size_t n)
{
    if (!db_reserve(b, n)) return;
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void db_word(DlgBuf *b, WORD v)
{
    db_write(b, &v, sizeof(v));
}

static void db_wstr(DlgBuf *b, const wchar_t *s)
{
    db_write(b, s, (wcslen(s) + 1) * sizeof(wchar_t));
}

static void db_add_item(
    DlgBuf *b,
    DWORD style,
    short x, short y, short cx, short cy,
    WORD id,
    WORD atom_class,
    const wchar_t *text)
{
    DLGITEMTEMPLATE it;
    db_align4(b);
    memset(&it, 0, sizeof(it));
    it.style = style | WS_CHILD | WS_VISIBLE;
    it.x = x; it.y = y; it.cx = cx; it.cy = cy;
    it.id = id;
    db_write(b, &it, sizeof(it));
    db_word(b, 0xFFFF);
    db_word(b, atom_class);
    db_wstr(b, text ? text : L"");
    db_word(b, 0);
}

static int cfg_to_ui_fb(const IfCoverConfig *cfg)
{
    if (cfg->fallback_order == IFCOVER_FALLBACK_NONE)
        return UI_FB_NONE;
    if (!cfg->use_imagemagick)
        return (cfg->fallback_order == IFCOVER_FALLBACK_MAGICK_ONLY) ? UI_FB_NONE : UI_FB_SUSIE_ONLY;
    if (cfg->fallback_order == IFCOVER_FALLBACK_MAGICK_FIRST)
        return UI_FB_IM_SUSIE;
    if (cfg->fallback_order == IFCOVER_FALLBACK_MAGICK_ONLY)
        return UI_FB_IM_ONLY;
    return UI_FB_SUSIE_IM;
}

static void update_im_fields_enabled(HWND hDlg)
{
    HWND hCombo = GetDlgItem(hDlg, IDC_COMBO_FALLBACK);
    LRESULT sel = hCombo ? SendMessageW(hCombo, CB_GETCURSEL, 0, 0) : 0;
    BOOL use_susie = (sel == UI_FB_SUSIE_ONLY || sel == UI_FB_SUSIE_IM || sel == UI_FB_IM_SUSIE);
    BOOL use_im = (sel == UI_FB_SUSIE_IM || sel == UI_FB_IM_SUSIE || sel == UI_FB_IM_ONLY);
    HWND hEx = GetDlgItem(hDlg, IDC_EDIT_SUSIE_EX);
    HWND hExe = GetDlgItem(hDlg, IDC_EDIT_IM_EXE);
    HWND hArgs = GetDlgItem(hDlg, IDC_EDIT_IM_ARGS);
    if (hEx) EnableWindow(hEx, use_susie);
    if (hExe) EnableWindow(hExe, use_im);
    if (hArgs) EnableWindow(hArgs, use_im);
}

static INT_PTR CALLBACK config_dlg_proc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG: {
        IfCoverConfig cfg;
        HWND hCombo;
        ifcover_get_config(&cfg);

        SetDlgItemInt(hDlg, IDC_EDIT_MAX_PIC,  (UINT)cfg.max_picture_size, FALSE);
        SetDlgItemInt(hDlg, IDC_EDIT_MAX_PREV, (UINT)cfg.max_preview_size, FALSE);
        SetDlgItemInt(hDlg, IDC_EDIT_PDF_DPI,  (UINT)cfg.pdf_dpi, FALSE);

        hCombo = GetDlgItem(hDlg, IDC_COMBO_SORT);
        if (hCombo) {
            SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"\u6570\u5024\u9806 (natural)");
            SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"\u6587\u5B57\u9806 (name)");
            SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"\u683C\u7D0D\u9806 (archive)");
            SendMessageW(hCombo, CB_SETCURSEL, (WPARAM)cfg.sort_order, 0);
        }

        CheckDlgButton(hDlg, IDC_CHK_COVER,    cfg.prefer_cover_name ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_CHK_RAR_FAST, cfg.rar_fast_first_image ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_CHK_BADGE,    cfg.overlay_badge ? BST_CHECKED : BST_UNCHECKED);

        hCombo = GetDlgItem(hDlg, IDC_COMBO_FALLBACK);
        if (hCombo) {
            SendMessageW(hCombo, CB_ADDSTRING, 0,
                (LPARAM)L"\u4ED6\u306ESusie\u30D7\u30E9\u30B0\u30A4\u30F3\u306E\u307F (\u65E2\u5B9A)");
            SendMessageW(hCombo, CB_ADDSTRING, 0,
                (LPARAM)L"\u4ED6\u306ESusie\u30D7\u30E9\u30B0\u30A4\u30F3 \u2192 ImageMagick");
            SendMessageW(hCombo, CB_ADDSTRING, 0,
                (LPARAM)L"ImageMagick \u2192 \u4ED6\u306ESusie\u30D7\u30E9\u30B0\u30A4\u30F3");
            SendMessageW(hCombo, CB_ADDSTRING, 0,
                (LPARAM)L"ImageMagick \u306E\u307F");
            SendMessageW(hCombo, CB_ADDSTRING, 0,
                (LPARAM)L"\u4F7F\u308F\u306A\u3044 (Windows\u6A19\u6E96\u306E\u307F)");
            SendMessageW(hCombo, CB_SETCURSEL, (WPARAM)cfg_to_ui_fb(&cfg), 0);
        }

        SetDlgItemTextW(hDlg, IDC_EDIT_SUSIE_EX, cfg.susie_exclude);
        SetDlgItemTextW(hDlg, IDC_EDIT_IM_EXE,   cfg.im_exe);
        SetDlgItemTextW(hDlg, IDC_EDIT_IM_ARGS,  cfg.im_args);
        SetDlgItemTextW(hDlg, IDC_EDIT_PREV_ONLY, cfg.preview_only_exts);
        update_im_fields_enabled(hDlg);
        return TRUE;
    }

    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_COMBO_FALLBACK && HIWORD(wParam) == CBN_SELCHANGE) {
            update_im_fields_enabled(hDlg);
            return TRUE;
        }
        if (LOWORD(wParam) == IDOK) {
            IfCoverConfig cfg;
            BOOL ok = FALSE;
            int v;
            HWND hCombo;
            int prev_badge;

            ifcover_get_config(&cfg);
            prev_badge = cfg.overlay_badge;

            v = (int)GetDlgItemInt(hDlg, IDC_EDIT_MAX_PIC, &ok, FALSE);
            if (ok && v >= 64 && v <= 8192) cfg.max_picture_size = v;

            v = (int)GetDlgItemInt(hDlg, IDC_EDIT_MAX_PREV, &ok, FALSE);
            if (ok && v >= 0 && v <= 4096) cfg.max_preview_size = v;

            v = (int)GetDlgItemInt(hDlg, IDC_EDIT_PDF_DPI, &ok, FALSE);
            if (ok && v >= 36 && v <= 600) cfg.pdf_dpi = v;

            hCombo = GetDlgItem(hDlg, IDC_COMBO_SORT);
            if (hCombo) {
                LRESULT sel = SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel <= 2) cfg.sort_order = (int)sel;
            }

            cfg.prefer_cover_name    = (IsDlgButtonChecked(hDlg, IDC_CHK_COVER) == BST_CHECKED) ? 1 : 0;
            cfg.rar_fast_first_image = (IsDlgButtonChecked(hDlg, IDC_CHK_RAR_FAST) == BST_CHECKED) ? 1 : 0;
            if (IsDlgButtonChecked(hDlg, IDC_CHK_BADGE) == BST_CHECKED)
                cfg.overlay_badge = (prev_badge == 2) ? 2 : 1;
            else
                cfg.overlay_badge = 0;

            hCombo = GetDlgItem(hDlg, IDC_COMBO_FALLBACK);
            if (hCombo) {
                LRESULT sel = SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
                switch (sel) {
                case UI_FB_SUSIE_ONLY:
                    cfg.fallback_order = IFCOVER_FALLBACK_SUSIE_FIRST;
                    cfg.use_imagemagick = 0;
                    break;
                case UI_FB_SUSIE_IM:
                    cfg.fallback_order = IFCOVER_FALLBACK_SUSIE_FIRST;
                    cfg.use_imagemagick = 1;
                    break;
                case UI_FB_IM_SUSIE:
                    cfg.fallback_order = IFCOVER_FALLBACK_MAGICK_FIRST;
                    cfg.use_imagemagick = 1;
                    break;
                case UI_FB_IM_ONLY:
                    cfg.fallback_order = IFCOVER_FALLBACK_MAGICK_ONLY;
                    cfg.use_imagemagick = 1;
                    break;
                case UI_FB_NONE:
                    cfg.fallback_order = IFCOVER_FALLBACK_NONE;
                    cfg.use_imagemagick = 0;
                    break;
                default:
                    break;
                }
            }

            GetDlgItemTextW(hDlg, IDC_EDIT_SUSIE_EX, cfg.susie_exclude, 512);
            GetDlgItemTextW(hDlg, IDC_EDIT_IM_EXE,   cfg.im_exe,        MAX_PATH);
            GetDlgItemTextW(hDlg, IDC_EDIT_IM_ARGS,  cfg.im_args,       512);
            GetDlgItemTextW(hDlg, IDC_EDIT_PREV_ONLY, cfg.preview_only_exts, 512);

            ifcover_save_config(&cfg);
            EndDialog(hDlg, IDOK);
            return TRUE;
        } else if (LOWORD(wParam) == IDCANCEL) {
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static int show_settings_dialog(HWND parent)
{
    DlgBuf b;
    DLGTEMPLATE dt;
    INT_PTR res;

    memset(&b, 0, sizeof(b));
    memset(&dt, 0, sizeof(dt));
    dt.style = DS_MODALFRAME | DS_CENTER | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU;
    dt.cdit = 23;
    dt.x = 0; dt.y = 0; dt.cx = 276; dt.cy = 294;

    db_write(&b, &dt, sizeof(dt));
    db_word(&b, 0);
    db_word(&b, 0);
    db_wstr(&b, L"ifcover \u8A2D\u5B9A");
    db_word(&b, 9);
    db_wstr(&b, L"MS UI Gothic");

    /* 1-2: MaxPictureSize */
    db_add_item(&b, SS_LEFT, 10, 12, 178, 10, 0xFFFF, 0x0082,
        L"PDF \u901A\u5E38\u8868\u793A\u306E\u6700\u5927\u8FBA (px):");
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_RIGHT, 194, 10, 70, 13,
        IDC_EDIT_MAX_PIC, 0x0081, L"");

    /* 3-4: MaxPreviewSize */
    db_add_item(&b, SS_LEFT, 10, 29, 178, 10, 0xFFFF, 0x0082,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u6700\u5927\u8FBA (0=\u7121\u7E2E\u5C0F, px):");
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_RIGHT, 194, 27, 70, 13,
        IDC_EDIT_MAX_PREV, 0x0081, L"");

    /* 5-6: PdfDpi */
    db_add_item(&b, SS_LEFT, 10, 46, 178, 10, 0xFFFF, 0x0082,
        L"PDF \u57FA\u6E96\u89E3\u50CF\u5EA6 (DPI):");
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_RIGHT, 194, 44, 70, 13,
        IDC_EDIT_PDF_DPI, 0x0081, L"");

    /* 7-8: SortOrder */
    db_add_item(&b, SS_LEFT, 10, 65, 118, 10, 0xFFFF, 0x0082,
        L"\u66F8\u5EAB\u5185\u753B\u50CF\u306E\u4E26\u3073\u9806:");
    db_add_item(&b, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 132, 63, 132, 60,
        IDC_COMBO_SORT, 0x0085, L"");

    /* 9-11: Checkboxes */
    db_add_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 10, 84, 254, 12,
        IDC_CHK_COVER, 0x0080,
        L"\u8868\u7D19\u30D5\u30A1\u30A4\u30EB\u540D (cover / \u8868\u7D19 \u7B49) \u3092\u512A\u5148\u3059\u308B");
    db_add_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 10, 99, 254, 12,
        IDC_CHK_RAR_FAST, 0x0080,
        L"RAR \u306E\u5148\u982D\u753B\u50CF\u3092\u9AD8\u901F\u5C55\u958B\u3059\u308B (UnRAR DLL)");
    db_add_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 10, 114, 254, 12,
        IDC_CHK_BADGE, 0x0080,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u306B\u5F62\u5F0F\u30D0\u30C3\u30B8\u3092\u8868\u793A\u3059\u308B");

    /* 12-13: Unified fallback selector (plain Japanese) */
    db_add_item(&b, SS_LEFT, 10, 135, 118, 10, 0xFFFF, 0x0082,
        L"\u6A19\u6E96\u3067\u958B\u3051\u306A\u3044\u753B\u50CF\u306E\u51E6\u7406:");
    db_add_item(&b, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 132, 133, 132, 85,
        IDC_COMBO_FALLBACK, 0x0085, L"");

    /* 14-15: SusieExclude */
    db_add_item(&b, SS_LEFT, 10, 155, 254, 10, 0xFFFF, 0x0082,
        L"Susie \u81EA\u52D5\u63A2\u7D22\u304B\u3089\u9664\u5916\u3059\u308B\u30D7\u30E9\u30B0\u30A4\u30F3 (; \u533A\u5207\u308A):");
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 10, 166, 254, 13,
        IDC_EDIT_SUSIE_EX, 0x0081, L"");

    /* 16-17: ImageMagickExe */
    db_add_item(&b, SS_LEFT, 10, 184, 254, 10, 0xFFFF, 0x0082,
        L"ImageMagick \u5B9F\u884C\u30D5\u30A1\u30A4\u30EB (\u30D5\u30A1\u30A4\u30EB\u540D\u307E\u305F\u306F\u30D1\u30B9):");
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 10, 195, 254, 13,
        IDC_EDIT_IM_EXE, 0x0081, L"");

    /* 18-19: ImageMagickArgs */
    db_add_item(&b, SS_LEFT, 10, 213, 254, 10, 0xFFFF, 0x0082,
        L"ImageMagick \u5F15\u6570 ({in} {ext} {resize} {max}):");
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 10, 224, 254, 13,
        IDC_EDIT_IM_ARGS, 0x0081, L"");

    /* 20-21: PreviewOnlyExts */
    db_add_item(&b, SS_LEFT, 10, 242, 254, 10, 0xFFFF, 0x0082,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u306E\u307F\u8868\u793A\u3059\u308B\u62E1\u5F35\u5B50 (; \u533A\u5207\u308A\u3001* \u3067\u5168\u5F62\u5F0F):");
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 10, 253, 254, 13,
        IDC_EDIT_PREV_ONLY, 0x0081, L"");

    /* 22-23: Buttons */
    db_add_item(&b, BS_DEFPUSHBUTTON | WS_TABSTOP, 154, 273, 52, 15, IDOK, 0x0080, L"OK");
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 212, 273, 52, 15, IDCANCEL, 0x0080, L"\u30AD\u30E3\u30F3\u30BB\u30EB");

    res = DialogBoxIndirectParamW(
        ifcover_get_module(),
        (LPCDLGTEMPLATEW)b.data,
        parent,
        config_dlg_proc,
        0);

    free(b.data);
    return (res == -1) ? SPI_WINDOW_ERROR : SPI_ALL_RIGHT;
}

int WINAPI ifcover_configuration_dlg(HWND parent, int fnc)
{
    if (fnc == 0) {
        MessageBoxW(
            parent,
            L"PDF, Archive, RAW & Media Cover Plug-in (ifcover) v1.30\n\n"
            L"\u5BFE\u5FDC\u5F62\u5F0F: PDF / AI / EPUB / AZW3 / MOBI / AZW / PRC / FB2 /\n"
            L"DWG / DXF / PSD / PSB / BLEND / DOCX / XLSX / PPTX / ODT / ODS / ODP /\n"
            L"ZIP / CBZ / RAR / CBR / 7Z / CB7 / CBT / TAR / LZH / LHA /\n"
            L"RAW (DNG / CR2 / CR3 / NEF / ARW / ORF / RW2 / RAF / PEF \u7B49) /\n"
            L"Audio (MP3 / FLAC / M4A / M4B / OGG / OPUS / WMA / WAV / AIFF)\n\n"
            L"This software is based in part on the work of the\n"
            L"Independent JPEG Group (libjpeg-turbo).",
            L"ifcover - About",
            MB_OK | MB_ICONINFORMATION);
        return SPI_ALL_RIGHT;
    }
    if (fnc == 1) {
        return show_settings_dialog(parent);
    }
    return SPI_NO_FUNCTION;
}
