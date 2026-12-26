#include "config_dlg.h"
#include "config.h"
#include "dib.h"
#include <commctrl.h>
#include <stdio.h>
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
    IDC_BTN_SUSIE_MGR  = 1009,
    IDC_LBL_SUSIE_STAT = 1013,
    IDC_EDIT_IM_EXE    = 1010,
    IDC_EDIT_IM_ARGS   = 1011,
    IDC_EDIT_PREV_ONLY = 1012,

    IDC_SM_LIST        = 1201,
    IDC_SM_UP          = 1202,
    IDC_SM_DOWN        = 1203,
    IDC_SM_ALL_ON      = 1204,
    IDC_SM_ALL_OFF     = 1205,
    IDC_SM_EXT_EDIT    = 1206,
    IDC_SM_EXT_APPLY   = 1207,
    IDC_SM_EXT_RESET   = 1208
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
    {
        size_t nc = b->cap ? b->cap * 2 : 2048;
        uint8_t *nd;
        while (nc < b->len + extra) nc *= 2;
        nd = (uint8_t *)realloc(b->data, nc);
        if (!nd) return 0;
        b->data = nd;
        b->cap = nc;
    }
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

static void db_add_item_class(
    DlgBuf *b,
    DWORD style,
    short x, short y, short cx, short cy,
    WORD id,
    const wchar_t *class_name,
    const wchar_t *text)
{
    DLGITEMTEMPLATE it;
    db_align4(b);
    memset(&it, 0, sizeof(it));
    it.style = style | WS_CHILD | WS_VISIBLE;
    it.x = x; it.y = y; it.cx = cx; it.cy = cy;
    it.id = id;
    db_write(b, &it, sizeof(it));
    db_wstr(b, class_name ? class_name : L"STATIC");
    db_wstr(b, text ? text : L"");
    db_word(b, 0);
}

/* -------------------------------------------------------------------------
 * Susie Plugin Manager Sub-Dialog (checkboxes, priority order, per-ext rules)
 * ------------------------------------------------------------------------- */

typedef struct SusieMgrState {
    IfCoverConfig   *cfg;
    IfCoverSusieDesc items[64];
    int              count;
    int              sel;
    int              updating_ui;
} SusieMgrState;

static void sm_format_ext_col(const IfCoverSusieDesc *d, wchar_t *buf, int cap)
{
    if (d->custom_exts[0]) {
        wcsncpy(buf, d->custom_exts, (size_t)(cap - 1));
        buf[cap - 1] = L'\0';
    } else if (d->default_exts[0]) {
        _snwprintf(buf, (size_t)(cap - 1), L"(\u6A19\u6E96) %ls", d->default_exts);
        buf[cap - 1] = L'\0';
    } else {
        wcsncpy(buf, L"(\u6A19\u6E96)", (size_t)(cap - 1));
        buf[cap - 1] = L'\0';
    }
}

static void sm_populate_list(HWND hDlg, SusieMgrState *st)
{
    HWND hLv = GetDlgItem(hDlg, IDC_SM_LIST);
    int i;
    if (!hLv || !st) return;

    st->updating_ui = 1;
    ListView_DeleteAllItems(hLv);
    for (i = 0; i < st->count; i++) {
        LVITEMW lvi;
        wchar_t ord[16];
        wchar_t extbuf[192];
        memset(&lvi, 0, sizeof(lvi));
        lvi.mask = LVIF_TEXT;
        lvi.iItem = i;
        lvi.pszText = st->items[i].name;
        ListView_InsertItem(hLv, &lvi);

        _snwprintf(ord, 15, L"%d", i + 1);
        ord[15] = L'\0';
        ListView_SetItemText(hLv, i, 1, ord);

        sm_format_ext_col(&st->items[i], extbuf, 192);
        ListView_SetItemText(hLv, i, 2, extbuf);

        ListView_SetCheckState(hLv, i, st->items[i].enabled ? TRUE : FALSE);
    }
    if (st->sel >= 0 && st->sel < st->count) {
        const wchar_t *shown = st->items[st->sel].custom_exts[0]
                             ? st->items[st->sel].custom_exts
                             : st->items[st->sel].default_exts;
        ListView_SetItemState(hLv, st->sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(hLv, st->sel, FALSE);
        SetDlgItemTextW(hDlg, IDC_SM_EXT_EDIT, shown);
    } else {
        SetDlgItemTextW(hDlg, IDC_SM_EXT_EDIT, L"");
    }
    st->updating_ui = 0;
}

static void sm_commit_cur_ext_edit(HWND hDlg, SusieMgrState *st)
{
    HWND hLv = GetDlgItem(hDlg, IDC_SM_LIST);
    if (!st || st->sel < 0 || st->sel >= st->count) return;
    {
        wchar_t buf[160];
        wchar_t extcol[192];
        wchar_t *s, *e;
        GetDlgItemTextW(hDlg, IDC_SM_EXT_EDIT, buf, 160);
        s = buf;
        while (*s == L' ' || *s == L'\t') s++;
        e = s + wcslen(s);
        while (e > s && (e[-1] == L' ' || e[-1] == L'\t')) e--;
        *e = L'\0';
        if (!s[0] || (st->items[st->sel].default_exts[0] && _wcsicmp(s, st->items[st->sel].default_exts) == 0)) {
            st->items[st->sel].custom_exts[0] = L'\0';
        } else {
            wcsncpy(st->items[st->sel].custom_exts, s, 159);
            st->items[st->sel].custom_exts[159] = L'\0';
        }
        if (hLv) {
            sm_format_ext_col(&st->items[st->sel], extcol, 192);
            ListView_SetItemText(hLv, st->sel, 2, extcol);
        }
    }
}

static void sm_sync_checks_from_list(HWND hDlg, SusieMgrState *st)
{
    HWND hLv = GetDlgItem(hDlg, IDC_SM_LIST);
    int i;
    if (!hLv || !st) return;
    for (i = 0; i < st->count; i++)
        st->items[i].enabled = ListView_GetCheckState(hLv, i) ? 1 : 0;
}

static INT_PTR CALLBACK susie_mgr_dlg_proc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
    SusieMgrState *st = (SusieMgrState *)(INT_PTR)GetWindowLongPtrW(hDlg, GWLP_USERDATA);

    switch (msg) {
    case WM_INITDIALOG: {
        HWND hLv;
        LVCOLUMNW col;
        st = (SusieMgrState *)lParam;
        SetWindowLongPtrW(hDlg, GWLP_USERDATA, (LONG_PTR)st);

        hLv = GetDlgItem(hDlg, IDC_SM_LIST);
        if (hLv) {
            ListView_SetExtendedListViewStyle(hLv,
                LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
            memset(&col, 0, sizeof(col));
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.cx = 165;
            col.pszText = L"\u6709\u52B9 / \u30D7\u30E9\u30B0\u30A4\u30F3";
            ListView_InsertColumn(hLv, 0, &col);
            col.cx = 46;
            col.pszText = L"\u512A\u5148";
            ListView_InsertColumn(hLv, 1, &col);
            col.cx = 225;
            col.pszText = L"\u5BFE\u8C61\u62E1\u5F35\u5B50";
            ListView_InsertColumn(hLv, 2, &col);
        }

        st->sel = (st->count > 0) ? 0 : -1;
        sm_populate_list(hDlg, st);
        return TRUE;
    }

    case WM_NOTIFY:
        if (st && !st->updating_ui && ((LPNMHDR)lParam)->idFrom == IDC_SM_LIST) {
            LPNMLISTVIEW nm = (LPNMLISTVIEW)lParam;
            if (nm->hdr.code == LVN_ITEMCHANGED) {
                if ((nm->uNewState & LVIS_SELECTED) && !(nm->uOldState & LVIS_SELECTED)) {
                    sm_commit_cur_ext_edit(hDlg, st);
                    st->sel = nm->iItem;
                    if (st->sel >= 0 && st->sel < st->count) {
                        const wchar_t *shown = st->items[st->sel].custom_exts[0]
                                             ? st->items[st->sel].custom_exts
                                             : st->items[st->sel].default_exts;
                        SetDlgItemTextW(hDlg, IDC_SM_EXT_EDIT, shown);
                    }
                }
                if ((nm->uChanged & LVIF_STATE) &&
                    ((nm->uNewState & LVIS_STATEIMAGEMASK) != (nm->uOldState & LVIS_STATEIMAGEMASK))) {
                    if (nm->iItem >= 0 && nm->iItem < st->count) {
                        st->items[nm->iItem].enabled =
                            (((nm->uNewState & LVIS_STATEIMAGEMASK) >> 12) == 2) ? 1 : 0;
                    }
                }
            }
        }
        break;

    case WM_COMMAND:
        if (!st) break;
        switch (LOWORD(wParam)) {
        case IDC_SM_UP:
            sm_commit_cur_ext_edit(hDlg, st);
            sm_sync_checks_from_list(hDlg, st);
            if (st->sel > 0 && st->sel < st->count) {
                IfCoverSusieDesc tmp = st->items[st->sel - 1];
                st->items[st->sel - 1] = st->items[st->sel];
                st->items[st->sel] = tmp;
                st->sel--;
                sm_populate_list(hDlg, st);
            }
            return TRUE;
        case IDC_SM_DOWN:
            sm_commit_cur_ext_edit(hDlg, st);
            sm_sync_checks_from_list(hDlg, st);
            if (st->sel >= 0 && st->sel + 1 < st->count) {
                IfCoverSusieDesc tmp = st->items[st->sel + 1];
                st->items[st->sel + 1] = st->items[st->sel];
                st->items[st->sel] = tmp;
                st->sel++;
                sm_populate_list(hDlg, st);
            }
            return TRUE;
        case IDC_SM_ALL_ON:
        case IDC_SM_ALL_OFF: {
            int val = (LOWORD(wParam) == IDC_SM_ALL_ON) ? 1 : 0;
            int i;
            sm_commit_cur_ext_edit(hDlg, st);
            for (i = 0; i < st->count; i++) st->items[i].enabled = val;
            sm_populate_list(hDlg, st);
            return TRUE;
        }
        case IDC_SM_EXT_APPLY:
            sm_commit_cur_ext_edit(hDlg, st);
            return TRUE;
        case IDC_SM_EXT_RESET:
            if (st->sel >= 0 && st->sel < st->count) {
                SetDlgItemTextW(hDlg, IDC_SM_EXT_EDIT, st->items[st->sel].default_exts);
            } else {
                SetDlgItemTextW(hDlg, IDC_SM_EXT_EDIT, L"");
            }
            sm_commit_cur_ext_edit(hDlg, st);
            return TRUE;
        case IDOK: {
            int i;
            IfCoverConfig *cfg = st->cfg;
            sm_commit_cur_ext_edit(hDlg, st);
            sm_sync_checks_from_list(hDlg, st);

            cfg->susie_priority[0]  = L'\0';
            cfg->susie_exclude[0]   = L'\0';
            cfg->susie_ext_rules[0] = L'\0';

            for (i = 0; i < st->count; i++) {
                size_t len = wcslen(cfg->susie_priority);
                if (len > 0 && len + 2 < 511) wcscat(cfg->susie_priority, L",");
                if (wcslen(cfg->susie_priority) + wcslen(st->items[i].name) + 1 < 511)
                    wcscat(cfg->susie_priority, st->items[i].name);

                if (!st->items[i].enabled) {
                    len = wcslen(cfg->susie_exclude);
                    if (len > 0 && len + 2 < 511) wcscat(cfg->susie_exclude, L";");
                    if (wcslen(cfg->susie_exclude) + wcslen(st->items[i].name) + 1 < 511)
                        wcscat(cfg->susie_exclude, st->items[i].name);
                }

                if (st->items[i].custom_exts[0]) {
                    wchar_t pair[320];
                    _snwprintf(pair, 319, L"%ls=%ls", st->items[i].name, st->items[i].custom_exts);
                    pair[319] = L'\0';
                    len = wcslen(cfg->susie_ext_rules);
                    if (len > 0 && len + 2 < 2047) wcscat(cfg->susie_ext_rules, L"|");
                    if (wcslen(cfg->susie_ext_rules) + wcslen(pair) + 1 < 2047)
                        wcscat(cfg->susie_ext_rules, pair);
                }
            }
            EndDialog(hDlg, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static int susie_mgr_dlg_show(HWND parent, IfCoverConfig *cfg)
{
    SusieMgrState st;
    DlgBuf b;
    DLGTEMPLATE dt;
    WORD item_count = 0;
    INT_PTR ret;
    INITCOMMONCONTROLSEX icc;
    const WORD ATOM_BUTTON = 0x0080;
    const WORD ATOM_EDIT   = 0x0081;
    const WORD ATOM_STATIC = 0x0082;

    memset(&icc, 0, sizeof(icc));
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icc);

    memset(&st, 0, sizeof(st));
    st.cfg = cfg;
    st.count = ifcover_list_sibling_plugins(cfg, st.items, 64);

    if (st.count == 0) {
        MessageBoxW(parent,
            L"\u540C\u3058\u30D5\u30A9\u30EB\u30C0\u306B\u4ED6\u306E Susie \u753B\u50CF\u30D7\u30E9\u30B0\u30A4\u30F3 (*.sph / *.spi) \u304C\u898B\u3064\u304B\u308A\u307E\u305B\u3093\u3067\u3057\u305F\u3002",
            L"ifcover", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    memset(&b, 0, sizeof(b));
    memset(&dt, 0, sizeof(dt));
    dt.style = DS_MODALFRAME | DS_CENTER | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU;
    dt.cdit = 0;
    dt.cx = 420;
    dt.cy = 204;

    db_write(&b, &dt, sizeof(dt));
    db_word(&b, 0);
    db_word(&b, 0);
    db_wstr(&b, L"ifcover - Susie \u30D7\u30E9\u30B0\u30A4\u30F3\u7BA1\u7406");
    db_word(&b, 9);
    db_wstr(&b, L"MS UI Gothic");

    db_add_item(&b, SS_LEFT, 8, 8, 404, 10, 0xFFFF, ATOM_STATIC,
        L"\u30C1\u30A7\u30C3\u30AF\u3067\u6709\u52B9/\u7121\u52B9\u3001\u300C\u4E0A\u3078/\u4E0B\u3078\u300D\u3067\u512A\u5148\u9806\u4F4D\u3092\u5909\u66F4\u3067\u304D\u307E\u3059\u3002"); item_count++;

    db_add_item_class(&b, LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP,
        8, 22, 336, 120, IDC_SM_LIST, L"SysListView32", L""); item_count++;

    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 350, 22,  62, 16, IDC_SM_UP,      ATOM_BUTTON, L"\u4E0A\u3078 (\u512A\u5148)"); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 350, 42,  62, 16, IDC_SM_DOWN,    ATOM_BUTTON, L"\u4E0B\u3078"); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 350, 72,  62, 16, IDC_SM_ALL_ON,  ATOM_BUTTON, L"\u3059\u3079\u3066\u6709\u52B9"); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 350, 92,  62, 16, IDC_SM_ALL_OFF, ATOM_BUTTON, L"\u3059\u3079\u3066\u7121\u52B9"); item_count++;

    db_add_item(&b, SS_LEFT, 8, 148, 336, 10, 0xFFFF, ATOM_STATIC,
        L"\u9078\u629E\u4E2D\u30D7\u30E9\u30B0\u30A4\u30F3\u306E\u5BFE\u8C61\u62E1\u5F35\u5B50 (\u7A7A\u6B04=\u6A19\u6E96 / \u4F8B: *.webp;*.avif):"); item_count++;
    db_add_item(&b, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 8, 159, 290, 14, IDC_SM_EXT_EDIT, ATOM_EDIT, L""); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 302, 159, 48, 14, IDC_SM_EXT_APPLY, ATOM_BUTTON, L"\u9069\u7528"); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 354, 159, 58, 14, IDC_SM_EXT_RESET, ATOM_BUTTON, L"\u6A19\u6E96\u306B\u623B\u3059"); item_count++;

    db_add_item(&b, BS_DEFPUSHBUTTON | WS_TABSTOP, 296, 182, 56, 15, IDOK,     ATOM_BUTTON, L"OK"); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP,    356, 182, 56, 15, IDCANCEL, ATOM_BUTTON, L"\u30AD\u30E3\u30F3\u30BB\u30EB"); item_count++;

    ((DLGTEMPLATE *)b.data)->cdit = item_count;
    ret = DialogBoxIndirectParamW(ifcover_get_module(), (LPCDLGTEMPLATEW)b.data, parent, susie_mgr_dlg_proc, (LPARAM)&st);
    free(b.data);
    return (ret == IDOK) ? 1 : 0;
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

static void update_susie_stat_label(HWND hDlg, const IfCoverConfig *cfg)
{
    IfCoverSusieDesc list[64];
    int n = ifcover_list_sibling_plugins(cfg, list, 64);
    int en = 0, i;
    wchar_t buf[96];
    for (i = 0; i < n; i++)
        if (list[i].enabled) en++;
    _snwprintf(buf, 95, L"\u691C\u51FA: %d \u500B / \u6709\u52B9: %d \u500B", n, en);
    buf[95] = L'\0';
    SetDlgItemTextW(hDlg, IDC_LBL_SUSIE_STAT, buf);
}

static void update_im_fields_enabled(HWND hDlg)
{
    HWND hCombo = GetDlgItem(hDlg, IDC_COMBO_FALLBACK);
    LRESULT sel = hCombo ? SendMessageW(hCombo, CB_GETCURSEL, 0, 0) : 0;
    BOOL use_susie = (sel == UI_FB_SUSIE_ONLY || sel == UI_FB_SUSIE_IM || sel == UI_FB_IM_SUSIE);
    BOOL use_im = (sel == UI_FB_SUSIE_IM || sel == UI_FB_IM_SUSIE || sel == UI_FB_IM_ONLY);
    HWND hMgr = GetDlgItem(hDlg, IDC_BTN_SUSIE_MGR);
    HWND hExe = GetDlgItem(hDlg, IDC_EDIT_IM_EXE);
    HWND hArgs = GetDlgItem(hDlg, IDC_EDIT_IM_ARGS);
    if (hMgr) EnableWindow(hMgr, use_susie);
    if (hExe) EnableWindow(hExe, use_im);
    if (hArgs) EnableWindow(hArgs, use_im);
}

static void add_cfg_tooltip(HWND hTT, HWND hDlg, int ctrl_id, const wchar_t *text)
{
    HWND hCtrl = GetDlgItem(hDlg, ctrl_id);
    TOOLINFOW ti;
    if (!hTT || !hCtrl || !text || !text[0]) return;
    memset(&ti, 0, sizeof(ti));
    ti.cbSize = TTTOOLINFOW_V1_SIZE;
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = hDlg;
    ti.uId = (UINT_PTR)hCtrl;
    ti.lpszText = (LPWSTR)text;
    if (!SendMessageW(hTT, TTM_ADDTOOLW, 0, (LPARAM)&ti)) {
        ti.cbSize = sizeof(ti);
        SendMessageW(hTT, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
}

static void init_config_tooltips(HWND hDlg)
{
    INITCOMMONCONTROLSEX icc;
    HWND hTT;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_WIN95_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icc);

    hTT = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
                          WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                          CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                          hDlg, NULL, ifcover_get_module(), NULL);
    if (!hTT) return;
    SetWindowPos(hTT, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SendMessageW(hTT, TTM_ACTIVATE, TRUE, 0);
    SendMessageW(hTT, TTM_SETMAXTIPWIDTH, 0, 340);
    SendMessageW(hTT, TTM_SETDELAYTIME, TTDT_INITIAL, 350);
    SendMessageW(hTT, TTM_SETDELAYTIME, TTDT_AUTOPOP, 15000);

    add_cfg_tooltip(hTT, hDlg, IDC_EDIT_MAX_PIC,
        L"\u672C\u8868\u793A(GetPicture / PPv\u7B49)\u3067\u8FD4\u3059\u8868\u7D19\u753B\u50CF\u306E\u6700\u5927\u9577\u8FBA\u30B5\u30A4\u30BA\uFF08\u30D4\u30AF\u30BB\u30EB\u30010\u3067\u7121\u5236\u9650\uFF09\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_EDIT_MAX_PREV,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u4E00\u89A7(GetPreview / PPc\u7B49)\u3067\u8FD4\u3059\u30D7\u30EC\u30D3\u30E5\u30FC\u753B\u50CF\u306E\u6700\u5927\u9577\u8FBA\u30B5\u30A4\u30BA\uFF08\u30D4\u30AF\u30BB\u30EB\uFF09\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_EDIT_PDF_DPI,
        L"PDF\u306E\u8868\u7D19\u3092\u753B\u50CF\u5316\u3059\u308B\u3068\u304D\u306E\u89E3\u50CF\u5EA6\uFF08DPI\u3001\u65E2\u5B9A150\uFF09\u3002\u5927\u304D\u3044\u307B\u3069\u7CBE\u7D30\u306B\u306A\u308A\u307E\u3059\u304C\u51E6\u7406\u304C\u91CD\u304F\u306A\u308A\u307E\u3059\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_COMBO_SORT,
        L"\u66F8\u5EAB\u5185\u3067\u3069\u306E\u753B\u50CF\u3092\u8868\u7D19\uFF08\u5148\u982D\uFF09\u3068\u3057\u3066\u9078\u3076\u304B\u306E\u4E26\u3073\u9806\u3002\n\u6570\u5024\u9806: 2.jpg\u219210.jpg / \u6587\u5B57\u9806: \u8F9E\u66F8\u9806 / \u683C\u7D0D\u9806: \u66F8\u5EAB\u5185\u306E\u683C\u7D0D\u9806\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_CHK_COVER,
        L"\u66F8\u5EAB\u5185\u306B cover / front / hyoushi \u306A\u3069\u306E\u8868\u7D19\u3089\u3057\u3044\u30D5\u30A1\u30A4\u30EB\u540D\u304C\u3042\u308B\u3068\u304D\u3001\u5148\u982D\u30DA\u30FC\u30B8\u3088\u308A\u512A\u5148\u3057\u3066\u8868\u7D19\u306B\u9078\u3073\u307E\u3059\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_CHK_RAR_FAST,
        L"RAR\u66F8\u5EAB\u306E\u8AAD\u307F\u8FBC\u307F\u3092\u901F\u304F\u3059\u308B\u305F\u3081\u3001\u5168\u30A8\u30F3\u30C8\u30EA\u3092\u4E26\u3079\u66FF\u3048\u305A\u6700\u521D\u306B\u898B\u3064\u304B\u3063\u305F\u753B\u50CF\u3092\u305D\u306E\u307E\u307E\u8868\u7D19\u306B\u4F7F\u3044\u307E\u3059\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_CHK_BADGE,
        L"\u751F\u6210\u3057\u305F\u8868\u7D19\u30B5\u30E0\u30CD\u30A4\u30EB\u306E\u9685\u306B\u5F62\u5F0F\u30D0\u30C3\u30B8\uFF08ZIP / RAR / PDF / EPUB \u7B49\uFF09\u3092\u91CD\u306D\u3066\u8868\u793A\u3057\u307E\u3059\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_COMBO_FALLBACK,
        L"\u5185\u8535\u30C7\u30B3\u30FC\u30C0\u30FC\u3084WIC\u3067\u958B\u3051\u306A\u3044\u753B\u50CF\uFF08AVIF / PSD \u7B49\uFF09\u3092\u3001\u4ED6\u306ESusie\u30D7\u30E9\u30B0\u30A4\u30F3\u3084ImageMagick\u3078\u6E21\u3059\u9806\u756A\u3092\u9078\u3073\u307E\u3059\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_BTN_SUSIE_MGR,
        L"\u9023\u643A\u306B\u4F7F\u3046\u4ED6\u306ESusie\u30D7\u30E9\u30B0\u30A4\u30F3\uFF08*.sph / *.spi\uFF09\u306E\u6709\u52B9/\u7121\u52B9\u3001\u512A\u5148\u9806\u4F4D\u3001\u62C5\u5F53\u3059\u308B\u62E1\u5F35\u5B50\u3092\u4E00\u89A7\u3067\u8A2D\u5B9A\u3057\u307E\u3059\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_EDIT_IM_EXE,
        L"ImageMagick\u306E\u5B9F\u884C\u30D5\u30A1\u30A4\u30EB\u540D\u307E\u305F\u306F\u30D1\u30B9\u3002\u7A7A\u6B04\u6642\u306FPATH\u304B\u3089 magick.exe \u3092\u81EA\u52D5\u691C\u51FA\u3057\u307E\u3059\u3002");
    add_cfg_tooltip(hTT, hDlg, IDC_EDIT_IM_ARGS,
        L"ImageMagick\u547C\u3073\u51FA\u3057\u6642\u306E\u5F15\u6570\u30C6\u30F3\u30D7\u30EC\u30FC\u30C8\uFF08\u7A7A\u6B04\u3067\u65E2\u5B9A\u5024\u306B\u623B\u308A\u307E\u3059\uFF09\u3002\n"
        L"{in}: \u5165\u529B\u6307\u5B9A\uFF08\u4F8B: webp:-[0] \u3084\u30D5\u30A1\u30A4\u30EB\u30D1\u30B9[0]\uFF09\n"
        L"{ext}: \u5143\u306E\u62E1\u5F35\u5B50\uFF08\u4F8B: avif, psd\uFF09\n"
        L"{resize}: \u30B5\u30E0\u30CD\u30A4\u30EB\u6642\u306E\u7E2E\u5C0F\u6307\u5B9A\uFF08\u4F8B: -thumbnail 512x512>\uFF09\n"
        L"{max}: \u6700\u5927\u9577\u8FBA\u30D4\u30AF\u30BB\u30EB\u6570\uFF08\u6570\u5024\u306E\u307F\uFF09");
    add_cfg_tooltip(hTT, hDlg, IDC_EDIT_PREV_ONLY,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u4E00\u89A7(GetPreview)\u306E\u307F\u5BFE\u8C61\u306B\u3057\u3001\u672C\u8868\u793A(GetPicture)\u3067\u306Fifcover\u3092\u4F7F\u308F\u306A\u3044\u62E1\u5F35\u5B50\uFF08\u4F8B: .zip;.rar\uFF09\u3002");
}

static INT_PTR CALLBACK config_dlg_proc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
    IfCoverConfig *cfg = (IfCoverConfig *)(INT_PTR)GetWindowLongPtrW(hDlg, GWLP_USERDATA);

    switch (msg) {
    case WM_INITDIALOG: {
        HWND hCombo;
        cfg = (IfCoverConfig *)lParam;
        SetWindowLongPtrW(hDlg, GWLP_USERDATA, (LONG_PTR)cfg);

        SetDlgItemInt(hDlg, IDC_EDIT_MAX_PIC,  (UINT)cfg->max_picture_size, FALSE);
        SetDlgItemInt(hDlg, IDC_EDIT_MAX_PREV, (UINT)cfg->max_preview_size, FALSE);
        SetDlgItemInt(hDlg, IDC_EDIT_PDF_DPI,  (UINT)cfg->pdf_dpi, FALSE);

        hCombo = GetDlgItem(hDlg, IDC_COMBO_SORT);
        if (hCombo) {
            SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"\u6570\u5024\u9806 (natural)");
            SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"\u6587\u5B57\u9806 (name)");
            SendMessageW(hCombo, CB_ADDSTRING, 0, (LPARAM)L"\u683C\u7D0D\u9806 (archive)");
            SendMessageW(hCombo, CB_SETCURSEL, (WPARAM)cfg->sort_order, 0);
        }

        CheckDlgButton(hDlg, IDC_CHK_COVER,    cfg->prefer_cover_name ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_CHK_RAR_FAST, cfg->rar_fast_first_image ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, IDC_CHK_BADGE,    cfg->overlay_badge ? BST_CHECKED : BST_UNCHECKED);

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
            SendMessageW(hCombo, CB_SETCURSEL, (WPARAM)cfg_to_ui_fb(cfg), 0);
        }

        SetDlgItemTextW(hDlg, IDC_EDIT_IM_EXE,    cfg->im_exe);
        SetDlgItemTextW(hDlg, IDC_EDIT_IM_ARGS,   cfg->im_args);
        SetDlgItemTextW(hDlg, IDC_EDIT_PREV_ONLY, cfg->preview_only_exts);
        update_susie_stat_label(hDlg, cfg);
        update_im_fields_enabled(hDlg);
        init_config_tooltips(hDlg);
        return TRUE;
    }

    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_COMBO_FALLBACK && HIWORD(wParam) == CBN_SELCHANGE) {
            update_im_fields_enabled(hDlg);
            return TRUE;
        }
        if (LOWORD(wParam) == IDC_BTN_SUSIE_MGR && cfg) {
            if (susie_mgr_dlg_show(hDlg, cfg))
                update_susie_stat_label(hDlg, cfg);
            return TRUE;
        }
        if (LOWORD(wParam) == IDOK && cfg) {
            BOOL ok = FALSE;
            int v;
            HWND hCombo;
            int prev_badge = cfg->overlay_badge;

            v = (int)GetDlgItemInt(hDlg, IDC_EDIT_MAX_PIC, &ok, FALSE);
            if (ok && v >= 64 && v <= 8192) cfg->max_picture_size = v;

            v = (int)GetDlgItemInt(hDlg, IDC_EDIT_MAX_PREV, &ok, FALSE);
            if (ok && v >= 0 && v <= 4096) cfg->max_preview_size = v;

            v = (int)GetDlgItemInt(hDlg, IDC_EDIT_PDF_DPI, &ok, FALSE);
            if (ok && v >= 36 && v <= 600) cfg->pdf_dpi = v;

            hCombo = GetDlgItem(hDlg, IDC_COMBO_SORT);
            if (hCombo) {
                LRESULT sel = SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel <= 2) cfg->sort_order = (int)sel;
            }

            cfg->prefer_cover_name    = (IsDlgButtonChecked(hDlg, IDC_CHK_COVER) == BST_CHECKED) ? 1 : 0;
            cfg->rar_fast_first_image = (IsDlgButtonChecked(hDlg, IDC_CHK_RAR_FAST) == BST_CHECKED) ? 1 : 0;
            if (IsDlgButtonChecked(hDlg, IDC_CHK_BADGE) == BST_CHECKED)
                cfg->overlay_badge = (prev_badge == 2) ? 2 : 1;
            else
                cfg->overlay_badge = 0;

            hCombo = GetDlgItem(hDlg, IDC_COMBO_FALLBACK);
            if (hCombo) {
                LRESULT sel = SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
                switch (sel) {
                case UI_FB_SUSIE_ONLY:
                    cfg->fallback_order = IFCOVER_FALLBACK_SUSIE_FIRST;
                    cfg->use_imagemagick = 0;
                    break;
                case UI_FB_SUSIE_IM:
                    cfg->fallback_order = IFCOVER_FALLBACK_SUSIE_FIRST;
                    cfg->use_imagemagick = 1;
                    break;
                case UI_FB_IM_SUSIE:
                    cfg->fallback_order = IFCOVER_FALLBACK_MAGICK_FIRST;
                    cfg->use_imagemagick = 1;
                    break;
                case UI_FB_IM_ONLY:
                    cfg->fallback_order = IFCOVER_FALLBACK_MAGICK_ONLY;
                    cfg->use_imagemagick = 1;
                    break;
                case UI_FB_NONE:
                    cfg->fallback_order = IFCOVER_FALLBACK_NONE;
                    cfg->use_imagemagick = 0;
                    break;
                default:
                    break;
                }
            }

            GetDlgItemTextW(hDlg, IDC_EDIT_IM_EXE,    cfg->im_exe,            MAX_PATH);
            GetDlgItemTextW(hDlg, IDC_EDIT_IM_ARGS,   cfg->im_args,           512);
            GetDlgItemTextW(hDlg, IDC_EDIT_PREV_ONLY, cfg->preview_only_exts, 512);

            ifcover_save_config(cfg);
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
    IfCoverConfig cfg;
    DlgBuf b;
    DLGTEMPLATE dt;
    WORD item_count = 0;
    INT_PTR res;

    ifcover_get_config(&cfg);
    memset(&b, 0, sizeof(b));
    memset(&dt, 0, sizeof(dt));
    dt.style = DS_MODALFRAME | DS_CENTER | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU;
    dt.cdit = 0;
    dt.x = 0; dt.y = 0; dt.cx = 276; dt.cy = 294;

    db_write(&b, &dt, sizeof(dt));
    db_word(&b, 0);
    db_word(&b, 0);
    db_wstr(&b, L"ifcover \u8A2D\u5B9A");
    db_word(&b, 9);
    db_wstr(&b, L"MS UI Gothic");

    db_add_item(&b, SS_LEFT, 10, 12, 178, 10, 0xFFFF, 0x0082,
        L"PDF \u901A\u5E38\u8868\u793A\u306E\u6700\u5927\u8FBA (px):"); item_count++;
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_RIGHT, 194, 10, 70, 13,
        IDC_EDIT_MAX_PIC, 0x0081, L""); item_count++;

    db_add_item(&b, SS_LEFT, 10, 29, 178, 10, 0xFFFF, 0x0082,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u6700\u5927\u8FBA (0=\u7121\u7E2E\u5C0F, px):"); item_count++;
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_RIGHT, 194, 27, 70, 13,
        IDC_EDIT_MAX_PREV, 0x0081, L""); item_count++;

    db_add_item(&b, SS_LEFT, 10, 46, 178, 10, 0xFFFF, 0x0082,
        L"PDF \u57FA\u6E96\u89E3\u50CF\u5EA6 (DPI):"); item_count++;
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_RIGHT, 194, 44, 70, 13,
        IDC_EDIT_PDF_DPI, 0x0081, L""); item_count++;

    db_add_item(&b, SS_LEFT, 10, 65, 118, 10, 0xFFFF, 0x0082,
        L"\u66F8\u5EAB\u5185\u753B\u50CF\u306E\u4E26\u3073\u9806:"); item_count++;
    db_add_item(&b, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 132, 63, 132, 60,
        IDC_COMBO_SORT, 0x0085, L""); item_count++;

    db_add_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 10, 84, 254, 12,
        IDC_CHK_COVER, 0x0080,
        L"\u8868\u7D19\u30D5\u30A1\u30A4\u30EB\u540D (cover / \u8868\u7D19 \u7B49) \u3092\u512A\u5148\u3059\u308B"); item_count++;
    db_add_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 10, 99, 254, 12,
        IDC_CHK_RAR_FAST, 0x0080,
        L"RAR \u306E\u5148\u982D\u753B\u50CF\u3092\u9AD8\u901F\u5C55\u958B\u3059\u308B (UnRAR DLL)"); item_count++;
    db_add_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 10, 114, 254, 12,
        IDC_CHK_BADGE, 0x0080,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u306B\u5F62\u5F0F\u30D0\u30C3\u30B8\u3092\u8868\u793A\u3059\u308B"); item_count++;

    db_add_item(&b, SS_LEFT, 10, 135, 118, 10, 0xFFFF, 0x0082,
        L"\u6A19\u6E96\u3067\u958B\u3051\u306A\u3044\u753B\u50CF\u306E\u51E6\u7406:"); item_count++;
    db_add_item(&b, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 132, 133, 132, 85,
        IDC_COMBO_FALLBACK, 0x0085, L""); item_count++;

    /* Susie Plugin Manager button + status */
    db_add_item(&b, SS_LEFT, 10, 155, 86, 10, 0xFFFF, 0x0082,
        L"Susie \u30D7\u30E9\u30B0\u30A4\u30F3:"); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 98, 152, 166, 15,
        IDC_BTN_SUSIE_MGR, 0x0080,
        L"\u30D7\u30E9\u30B0\u30A4\u30F3\u7BA1\u7406 (\u6709\u52B9/\u9806\u5E8F/\u62E1\u5F35\u5B50)..."); item_count++;
    db_add_item(&b, SS_LEFT, 98, 170, 166, 10, IDC_LBL_SUSIE_STAT, 0x0082, L""); item_count++;

    db_add_item(&b, SS_LEFT, 10, 184, 254, 10, 0xFFFF, 0x0082,
        L"ImageMagick \u5B9F\u884C\u30D5\u30A1\u30A4\u30EB (\u30D5\u30A1\u30A4\u30EB\u540D\u307E\u305F\u306F\u30D1\u30B9):"); item_count++;
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 10, 195, 254, 13,
        IDC_EDIT_IM_EXE, 0x0081, L""); item_count++;

    db_add_item(&b, SS_LEFT, 10, 213, 254, 10, 0xFFFF, 0x0082,
        L"ImageMagick \u5F15\u6570 ({in} {ext} {resize} {max}):"); item_count++;
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 10, 224, 254, 13,
        IDC_EDIT_IM_ARGS, 0x0081, L""); item_count++;

    db_add_item(&b, SS_LEFT, 10, 242, 254, 10, 0xFFFF, 0x0082,
        L"\u30B5\u30E0\u30CD\u30A4\u30EB\u306E\u307F\u8868\u793A\u3059\u308B\u62E1\u5F35\u5B50 (; \u533A\u5207\u308A\u3001* \u3067\u5168\u5F62\u5F0F):"); item_count++;
    db_add_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 10, 253, 254, 13,
        IDC_EDIT_PREV_ONLY, 0x0081, L""); item_count++;

    db_add_item(&b, BS_DEFPUSHBUTTON | WS_TABSTOP, 154, 273, 52, 15, IDOK, 0x0080, L"OK"); item_count++;
    db_add_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 212, 273, 52, 15, IDCANCEL, 0x0080, L"\u30AD\u30E3\u30F3\u30BB\u30EB"); item_count++;

    ((DLGTEMPLATE *)b.data)->cdit = item_count;
    res = DialogBoxIndirectParamW(
        ifcover_get_module(),
        (LPCDLGTEMPLATEW)b.data,
        parent,
        config_dlg_proc,
        (LPARAM)&cfg);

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
