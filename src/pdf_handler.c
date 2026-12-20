#include "pdf_handler.h"
#include "config.h"
#include "dib.h"
#include <stdlib.h>
#include <string.h>

/* Minimal PDFium C ABI definitions (matching bblanchon/pdfium-binaries: __cdecl on x86/x64) */
typedef void *FPDF_DOCUMENT;
typedef void *FPDF_PAGE;
typedef void *FPDF_BITMAP;

#define FPDFBitmap_BGR 2
#define FPDF_ANNOT     0x01

typedef struct FPDF_FILEACCESS {
    unsigned long m_FileLen;
    int (*m_GetBlock)(void *param, unsigned long position, unsigned char *pBuf, unsigned long size);
    void *m_Param;
} FPDF_FILEACCESS;

typedef void          (*FPDF_InitLibrary_fn)(void);
typedef FPDF_DOCUMENT (*FPDF_LoadMemDocument_fn)(const void *data_buf, int size, const char *password);
typedef FPDF_DOCUMENT (*FPDF_LoadCustomDocument_fn)(FPDF_FILEACCESS *pFileAccess, const char *password);
typedef void          (*FPDF_CloseDocument_fn)(FPDF_DOCUMENT document);
typedef int           (*FPDF_GetPageCount_fn)(FPDF_DOCUMENT document);
typedef FPDF_PAGE     (*FPDF_LoadPage_fn)(FPDF_DOCUMENT document, int page_index);
typedef void          (*FPDF_ClosePage_fn)(FPDF_PAGE page);
typedef double        (*FPDF_GetPageWidth_fn)(FPDF_PAGE page);
typedef double        (*FPDF_GetPageHeight_fn)(FPDF_PAGE page);
typedef FPDF_BITMAP   (*FPDFBitmap_CreateEx_fn)(int width, int height, int format, void *first_scan, int stride);
typedef void          (*FPDFBitmap_FillRect_fn)(FPDF_BITMAP bitmap, int left, int top, int width, int height, unsigned long color);
typedef void          (*FPDF_RenderPageBitmap_fn)(FPDF_BITMAP bitmap, FPDF_PAGE page, int start_x, int start_y, int size_x, int size_y, int rotate, int flags);
typedef void          (*FPDFBitmap_Destroy_fn)(FPDF_BITMAP bitmap);

typedef struct PdfiumApi {
    HMODULE mod;
    int tried_load;
    int ready;
    FPDF_InitLibrary_fn        InitLibrary;
    FPDF_LoadMemDocument_fn    LoadMemDocument;
    FPDF_LoadCustomDocument_fn LoadCustomDocument;
    FPDF_CloseDocument_fn      CloseDocument;
    FPDF_GetPageCount_fn       GetPageCount;
    FPDF_LoadPage_fn           LoadPage;
    FPDF_ClosePage_fn          ClosePage;
    FPDF_GetPageWidth_fn       GetPageWidth;
    FPDF_GetPageHeight_fn      GetPageHeight;
    FPDFBitmap_CreateEx_fn     Bitmap_CreateEx;
    FPDFBitmap_FillRect_fn     Bitmap_FillRect;
    FPDF_RenderPageBitmap_fn   RenderPageBitmap;
    FPDFBitmap_Destroy_fn      Bitmap_Destroy;
} PdfiumApi;

static CRITICAL_SECTION g_pdf_cs;
static int g_pdf_cs_init = 0;
static PdfiumApi g_pdf;

void ifcover_pdf_init(void)
{
    if (!g_pdf_cs_init) {
        InitializeCriticalSection(&g_pdf_cs);
        g_pdf_cs_init = 1;
    }
}

void ifcover_pdf_shutdown(void)
{
    if (g_pdf_cs_init) {
        DeleteCriticalSection(&g_pdf_cs);
        g_pdf_cs_init = 0;
    }
}

/* Must be called while holding g_pdf_cs */
static int pdfium_ensure_loaded(void)
{
    if (g_pdf.tried_load)
        return g_pdf.ready;

    g_pdf.tried_load = 1;
    g_pdf.mod = ifcover_load_companion_dll(L"pdfium.dll");
    if (!g_pdf.mod)
        return 0;

    g_pdf.InitLibrary        = (FPDF_InitLibrary_fn)GetProcAddress(g_pdf.mod, "FPDF_InitLibrary");
    g_pdf.LoadMemDocument    = (FPDF_LoadMemDocument_fn)GetProcAddress(g_pdf.mod, "FPDF_LoadMemDocument");
    g_pdf.LoadCustomDocument = (FPDF_LoadCustomDocument_fn)GetProcAddress(g_pdf.mod, "FPDF_LoadCustomDocument");
    g_pdf.CloseDocument      = (FPDF_CloseDocument_fn)GetProcAddress(g_pdf.mod, "FPDF_CloseDocument");
    g_pdf.GetPageCount       = (FPDF_GetPageCount_fn)GetProcAddress(g_pdf.mod, "FPDF_GetPageCount");
    g_pdf.LoadPage           = (FPDF_LoadPage_fn)GetProcAddress(g_pdf.mod, "FPDF_LoadPage");
    g_pdf.ClosePage          = (FPDF_ClosePage_fn)GetProcAddress(g_pdf.mod, "FPDF_ClosePage");
    g_pdf.GetPageWidth       = (FPDF_GetPageWidth_fn)GetProcAddress(g_pdf.mod, "FPDF_GetPageWidth");
    g_pdf.GetPageHeight      = (FPDF_GetPageHeight_fn)GetProcAddress(g_pdf.mod, "FPDF_GetPageHeight");
    g_pdf.Bitmap_CreateEx    = (FPDFBitmap_CreateEx_fn)GetProcAddress(g_pdf.mod, "FPDFBitmap_CreateEx");
    g_pdf.Bitmap_FillRect    = (FPDFBitmap_FillRect_fn)GetProcAddress(g_pdf.mod, "FPDFBitmap_FillRect");
    g_pdf.RenderPageBitmap   = (FPDF_RenderPageBitmap_fn)GetProcAddress(g_pdf.mod, "FPDF_RenderPageBitmap");
    g_pdf.Bitmap_Destroy     = (FPDFBitmap_Destroy_fn)GetProcAddress(g_pdf.mod, "FPDFBitmap_Destroy");

    if (!g_pdf.InitLibrary || !g_pdf.LoadMemDocument || !g_pdf.LoadCustomDocument ||
        !g_pdf.CloseDocument || !g_pdf.GetPageCount || !g_pdf.LoadPage ||
        !g_pdf.ClosePage || !g_pdf.GetPageWidth || !g_pdf.GetPageHeight ||
        !g_pdf.Bitmap_CreateEx || !g_pdf.Bitmap_FillRect ||
        !g_pdf.RenderPageBitmap || !g_pdf.Bitmap_Destroy) {
        return 0;
    }

    g_pdf.InitLibrary();
    g_pdf.ready = 1;
    return 1;
}

typedef struct PdfFileStream {
    HANDLE    hFile;
    ULONGLONG base_offset;
    ULONGLONG length;
} PdfFileStream;

static int pdf_file_get_block(
    void *param,
    unsigned long position,
    unsigned char *pBuf,
    unsigned long size)
{
    PdfFileStream *st = (PdfFileStream *)param;
    LARGE_INTEGER li;
    unsigned long total = 0;

    if (!st || st->hFile == INVALID_HANDLE_VALUE)
        return 0;
    if ((ULONGLONG)position + (ULONGLONG)size > st->length)
        return 0;

    li.QuadPart = (LONGLONG)(st->base_offset + (ULONGLONG)position);
    if (!SetFilePointerEx(st->hFile, li, NULL, FILE_BEGIN))
        return 0;

    while (total < size) {
        DWORD got = 0;
        if (!ReadFile(st->hFile, pBuf + total, size - total, &got, NULL) || got == 0)
            return 0;
        total += got;
    }
    return 1;
}

static void calc_pdf_render_size(
    double page_w,
    double page_h,
    int is_preview,
    const IfCoverConfig *cfg,
    int *out_w,
    int *out_h)
{
    double max_dim = (page_w > page_h) ? page_w : page_h;
    double scale;
    int max_px;
    int w, h;

    if (is_preview) {
        max_px = (cfg->max_preview_size > 0) ? cfg->max_preview_size : 512;
        scale = (double)max_px / max_dim;
        if (scale > 4.0)
            scale = 4.0;
    } else {
        max_px = cfg->max_picture_size;
        scale = (double)cfg->pdf_dpi / 72.0;
        if (max_dim * scale > (double)max_px)
            scale = (double)max_px / max_dim;
    }

    w = (int)(page_w * scale + 0.5);
    h = (int)(page_h * scale + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *out_w = w;
    *out_h = h;
}

static FPDF_DOCUMENT pdf_open_input(
    const IfCoverInput *in,
    PdfFileStream *file_stream,
    FPDF_FILEACCESS *access,
    int *err_code)
{
    *err_code = SPI_ALL_RIGHT;
    file_stream->hFile = INVALID_HANDLE_VALUE;

    if (in->is_memory) {
        if (!in->mem || in->mem_size == 0 || in->mem_size > 0x7FFFFFFFUL) {
            *err_code = SPI_NOT_SUPPORT;
            return NULL;
        }
        FPDF_DOCUMENT doc = g_pdf.LoadMemDocument(in->mem, (int)in->mem_size, NULL);
        if (!doc)
            *err_code = SPI_NOT_SUPPORT;
        return doc;
    } else {
        LARGE_INTEGER fsize;
        HANDLE hFile;
        ULONGLONG offset;

        if (!in->path || !in->path[0]) {
            *err_code = SPI_FILE_READ_ERROR;
            return NULL;
        }
        hFile = CreateFileW(
            in->path,
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            NULL);
        if (hFile == INVALID_HANDLE_VALUE) {
            *err_code = SPI_FILE_READ_ERROR;
            return NULL;
        }
        if (!GetFileSizeEx(hFile, &fsize) || fsize.QuadPart <= 0) {
            CloseHandle(hFile);
            *err_code = SPI_FILE_READ_ERROR;
            return NULL;
        }
        offset = (in->offset > 0) ? (ULONGLONG)in->offset : 0ULL;
        if (offset >= (ULONGLONG)fsize.QuadPart) {
            CloseHandle(hFile);
            *err_code = SPI_FILE_READ_ERROR;
            return NULL;
        }
        if ((ULONGLONG)fsize.QuadPart - offset > 0xFFFFFFFFULL) {
            CloseHandle(hFile);
            *err_code = SPI_NOT_SUPPORT;
            return NULL;
        }

        file_stream->hFile = hFile;
        file_stream->base_offset = offset;
        file_stream->length = (ULONGLONG)fsize.QuadPart - offset;

        access->m_FileLen = (unsigned long)file_stream->length;
        access->m_GetBlock = pdf_file_get_block;
        access->m_Param = file_stream;

        FPDF_DOCUMENT doc = g_pdf.LoadCustomDocument(access, NULL);
        if (!doc) {
            CloseHandle(hFile);
            file_stream->hFile = INVALID_HANDLE_VALUE;
            *err_code = SPI_NOT_SUPPORT;
            return NULL;
        }
        return doc;
    }
}

int ifcover_pdf_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    IfCoverConfig cfg;
    PdfFileStream file_stream;
    FPDF_FILEACCESS access;
    FPDF_DOCUMENT doc = NULL;
    FPDF_PAGE page = NULL;
    int ret = SPI_NOT_SUPPORT;

    if (!in || !lpInfo)
        return SPI_OTHER_ERROR;

    ifcover_get_config(&cfg);

    EnterCriticalSection(&g_pdf_cs);
    if (!pdfium_ensure_loaded()) {
        LeaveCriticalSection(&g_pdf_cs);
        return SPI_NOT_SUPPORT;
    }

    doc = pdf_open_input(in, &file_stream, &access, &ret);
    if (doc) {
        if (g_pdf.GetPageCount(doc) > 0) {
            page = g_pdf.LoadPage(doc, 0);
            if (page) {
                double pw = g_pdf.GetPageWidth(page);
                double ph = g_pdf.GetPageHeight(page);
                if (pw > 0.0 && ph > 0.0) {
                    int w, h;
                    calc_pdf_render_size(pw, ph, 0, &cfg, &w, &h);
                    memset(lpInfo, 0, sizeof(*lpInfo));
                    lpInfo->width = w;
                    lpInfo->height = h;
                    lpInfo->colorDepth = 24;
                    ret = SPI_ALL_RIGHT;
                } else {
                    ret = SPI_OUT_OF_ORDER;
                }
                g_pdf.ClosePage(page);
            } else {
                ret = SPI_OUT_OF_ORDER;
            }
        } else {
            ret = SPI_OUT_OF_ORDER;
        }
        g_pdf.CloseDocument(doc);
    }
    if (file_stream.hFile != INVALID_HANDLE_VALUE)
        CloseHandle(file_stream.hFile);

    LeaveCriticalSection(&g_pdf_cs);
    return ret;
}

int ifcover_pdf_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    PdfFileStream file_stream;
    FPDF_FILEACCESS access;
    FPDF_DOCUMENT doc = NULL;
    FPDF_PAGE page = NULL;
    FPDF_BITMAP bitmap = NULL;
    uint8_t *buf = NULL;
    int ret = SPI_NOT_SUPPORT;

    if (!in || !pHBInfo || !pHBm)
        return SPI_OTHER_ERROR;

    ifcover_get_config(&cfg);

    EnterCriticalSection(&g_pdf_cs);
    if (!pdfium_ensure_loaded()) {
        LeaveCriticalSection(&g_pdf_cs);
        return SPI_NOT_SUPPORT;
    }

    doc = pdf_open_input(in, &file_stream, &access, &ret);
    if (doc) {
        if (g_pdf.GetPageCount(doc) > 0) {
            page = g_pdf.LoadPage(doc, 0);
            if (page) {
                double pw = g_pdf.GetPageWidth(page);
                double ph = g_pdf.GetPageHeight(page);
                if (pw > 0.0 && ph > 0.0) {
                    int w, h;
                    int stride;
                    calc_pdf_render_size(pw, ph, is_preview, &cfg, &w, &h);
                    stride = (w * 3 + 3) & ~3;
                    buf = (uint8_t *)malloc((size_t)stride * (size_t)h);
                    if (buf) {
                        bitmap = g_pdf.Bitmap_CreateEx(w, h, FPDFBitmap_BGR, buf, stride);
                        if (bitmap) {
                            g_pdf.Bitmap_FillRect(bitmap, 0, 0, w, h, 0xFFFFFFFFUL);
                            g_pdf.RenderPageBitmap(bitmap, page, 0, 0, w, h, 0, FPDF_ANNOT);
                            g_pdf.Bitmap_Destroy(bitmap);
                            ret = ifcover_dib_from_bgr24_topdown(buf, w, h, stride, pHBInfo, pHBm);
                        } else {
                            ret = SPI_NO_MEMORY;
                        }
                        free(buf);
                    } else {
                        ret = SPI_NO_MEMORY;
                    }
                } else {
                    ret = SPI_OUT_OF_ORDER;
                }
                g_pdf.ClosePage(page);
            } else {
                ret = SPI_OUT_OF_ORDER;
            }
        } else {
            ret = SPI_OUT_OF_ORDER;
        }
        g_pdf.CloseDocument(doc);
    }
    if (file_stream.hFile != INVALID_HANDLE_VALUE)
        CloseHandle(file_stream.hFile);

    LeaveCriticalSection(&g_pdf_cs);
    return ret;
}
