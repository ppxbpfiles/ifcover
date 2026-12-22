#include "archive_handler.h"
#include "zip_reader.h"
#include "config.h"
#include "dib.h"
#include <objbase.h>
#include <oleauto.h>
#include <propidl.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

/* -------------------------------------------------------------------------
 * 7-Zip COM interface definitions (pure C, matching ip7z/7zip IArchive.h)
 * ------------------------------------------------------------------------- */

static const GUID Z7_IID_IUnknown =
    { 0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID Z7_IID_IProgress =
    { 0x23170F69, 0x40C1, 0x278A, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00 } };
static const GUID Z7_IID_ISequentialInStream =
    { 0x23170F69, 0x40C1, 0x278A, { 0x00, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00 } };
static const GUID Z7_IID_ISequentialOutStream =
    { 0x23170F69, 0x40C1, 0x278A, { 0x00, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00 } };
static const GUID Z7_IID_IInStream =
    { 0x23170F69, 0x40C1, 0x278A, { 0x00, 0x00, 0x00, 0x03, 0x00, 0x03, 0x00, 0x00 } };
static const GUID Z7_IID_IArchiveOpenCallback =
    { 0x23170F69, 0x40C1, 0x278A, { 0x00, 0x00, 0x00, 0x06, 0x00, 0x10, 0x00, 0x00 } };
static const GUID Z7_IID_IArchiveExtractCallback =
    { 0x23170F69, 0x40C1, 0x278A, { 0x00, 0x00, 0x00, 0x06, 0x00, 0x20, 0x00, 0x00 } };
static const GUID Z7_IID_IInArchive =
    { 0x23170F69, 0x40C1, 0x278A, { 0x00, 0x00, 0x00, 0x06, 0x00, 0x60, 0x00, 0x00 } };

/* Handler property IDs (NArchive::NHandlerPropID) */
enum {
    Z7_HPID_Name            = 0,
    Z7_HPID_ClassID         = 1,
    Z7_HPID_Extension       = 2,
    Z7_HPID_Signature       = 6,
    Z7_HPID_MultiSignature  = 7,
    Z7_HPID_SignatureOffset = 8
};

/* Item property IDs (PropID.h) */
enum {
    Z7_KPID_Path      = 3,
    Z7_KPID_IsDir     = 6,
    Z7_KPID_Size      = 7,
    Z7_KPID_Encrypted = 15
};

/* AskMode & OperationResult */
enum {
    Z7_ASK_EXTRACT = 0,
    Z7_OPRES_OK    = 0
};

typedef struct Z7InArchive Z7InArchive;
typedef struct Z7InArchiveVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Z7InArchive *This, REFIID riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(Z7InArchive *This);
    ULONG   (STDMETHODCALLTYPE *Release)(Z7InArchive *This);
    HRESULT (STDMETHODCALLTYPE *Open)(Z7InArchive *This, void *stream, const uint64_t *maxCheckStartPosition, void *openCallback);
    HRESULT (STDMETHODCALLTYPE *Close)(Z7InArchive *This);
    HRESULT (STDMETHODCALLTYPE *GetNumberOfItems)(Z7InArchive *This, uint32_t *numItems);
    HRESULT (STDMETHODCALLTYPE *GetProperty)(Z7InArchive *This, uint32_t index, PROPID propID, PROPVARIANT *value);
    HRESULT (STDMETHODCALLTYPE *Extract)(Z7InArchive *This, const uint32_t *indices, uint32_t numItems, int32_t testMode, void *extractCallback);
    HRESULT (STDMETHODCALLTYPE *GetArchiveProperty)(Z7InArchive *This, PROPID propID, PROPVARIANT *value);
    HRESULT (STDMETHODCALLTYPE *GetNumberOfProperties)(Z7InArchive *This, uint32_t *numProps);
    HRESULT (STDMETHODCALLTYPE *GetPropertyInfo)(Z7InArchive *This, uint32_t index, BSTR *name, PROPID *propID, VARTYPE *varType);
    HRESULT (STDMETHODCALLTYPE *GetNumberOfArchiveProperties)(Z7InArchive *This, uint32_t *numProps);
    HRESULT (STDMETHODCALLTYPE *GetArchivePropertyInfo)(Z7InArchive *This, uint32_t index, BSTR *name, PROPID *propID, VARTYPE *varType);
} Z7InArchiveVtbl;

struct Z7InArchive {
    const Z7InArchiveVtbl *lpVtbl;
};

typedef HRESULT (WINAPI *Z7_CreateObject_fn)(const GUID *clsid, const GUID *iid, void **outObject);
typedef HRESULT (WINAPI *Z7_GetNumberOfFormats_fn)(uint32_t *numFormats);
typedef HRESULT (WINAPI *Z7_GetHandlerProperty2_fn)(uint32_t index, PROPID propID, PROPVARIANT *value);

/* -------------------------------------------------------------------------
 * Format registry loaded from 7z.dll
 * ------------------------------------------------------------------------- */

#define MAX_SIGS_PER_FMT 8
#define MAX_SIG_LEN      32
#define MAX_FORMATS      16

typedef struct Z7Sig {
    uint8_t bytes[MAX_SIG_LEN];
    size_t  len;
} Z7Sig;

typedef struct Z7Format {
    wchar_t  name[32];
    GUID     clsid;
    uint32_t sig_offset;
    int      num_sigs;
    Z7Sig    sigs[MAX_SIGS_PER_FMT];
} Z7Format;

static CRITICAL_SECTION g_7z_cs;
static int g_7z_cs_init = 0;
static int g_7z_tried = 0;
static int g_7z_ready = 0;
static HMODULE g_7z_mod = NULL;
static Z7_CreateObject_fn g_7z_create = NULL;
static Z7Format g_formats[MAX_FORMATS];
static int g_num_formats = 0;

/* -------------------------------------------------------------------------
 * Multi-entry LRU extracted cover cache (eliminates re-reads across files)
 * ------------------------------------------------------------------------- */

#define COVER_CACHE_SLOTS       16
#define COVER_CACHE_MAX_BYTES   (16ULL * 1024ULL * 1024ULL)
#define COVER_CACHE_TOTAL_BYTES (32ULL * 1024ULL * 1024ULL)

typedef struct CoverCache {
    wchar_t  *path;
    LONG_PTR  offset;
    uint64_t  file_size;
    FILETIME  mtime;
    uint8_t  *data;
    size_t    size;
    wchar_t  *hint_name;
    uint64_t  stamp;
} CoverCache;

static CRITICAL_SECTION g_cache_cs;
static int g_cache_cs_init = 0;
static CoverCache g_cache[COVER_CACHE_SLOTS];
static size_t g_cache_total_bytes = 0;
static uint64_t g_cache_clock = 0;

static void cover_cache_free_slot_locked(int idx)
{
    g_cache_total_bytes -= g_cache[idx].size;
    free(g_cache[idx].path);
    free(g_cache[idx].data);
    free(g_cache[idx].hint_name);
    memset(&g_cache[idx], 0, sizeof(g_cache[idx]));
}

static void cover_cache_clear_locked(void)
{
    int i;
    for (i = 0; i < COVER_CACHE_SLOTS; i++) {
        free(g_cache[i].path);
        free(g_cache[i].data);
        free(g_cache[i].hint_name);
    }
    memset(g_cache, 0, sizeof(g_cache));
    g_cache_total_bytes = 0;
}

static void cover_cache_evict_one_locked(void)
{
    int i, victim = -1;
    uint64_t oldest = UINT64_MAX;
    for (i = 0; i < COVER_CACHE_SLOTS; i++) {
        if (g_cache[i].data && g_cache[i].stamp < oldest) {
            oldest = g_cache[i].stamp;
            victim = i;
        }
    }
    if (victim >= 0)
        cover_cache_free_slot_locked(victim);
}

static int get_file_stat(const wchar_t *path, uint64_t *out_size, FILETIME *out_mtime)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!path || !GetFileAttributesExW(path, GetFileExInfoStandard, &fad))
        return 0;
    *out_size = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    *out_mtime = fad.ftLastWriteTime;
    return 1;
}

static int cover_cache_lookup(const IfCoverInput *in, uint8_t **out_buf, size_t *out_size, wchar_t **out_hint)
{
    uint64_t fsize = 0;
    FILETIME mtime = {0, 0};
    int hit = 0;
    int i;

    *out_hint = NULL;
    if (!in || in->is_memory || !in->path || !g_cache_cs_init)
        return 0;
    if (!get_file_stat(in->path, &fsize, &mtime))
        return 0;

    EnterCriticalSection(&g_cache_cs);
    for (i = 0; i < COVER_CACHE_SLOTS; i++) {
        CoverCache *e = &g_cache[i];
        if (e->path && e->data && e->size > 0 &&
            e->offset == in->offset &&
            e->file_size == fsize &&
            e->mtime.dwLowDateTime == mtime.dwLowDateTime &&
            e->mtime.dwHighDateTime == mtime.dwHighDateTime &&
            _wcsicmp(e->path, in->path) == 0) {
            uint8_t *copy = (uint8_t *)malloc(e->size);
            if (copy) {
                memcpy(copy, e->data, e->size);
                *out_buf = copy;
                *out_size = e->size;
                if (e->hint_name)
                    *out_hint = _wcsdup(e->hint_name);
                e->stamp = ++g_cache_clock;
                hit = 1;
            }
            break;
        }
    }
    LeaveCriticalSection(&g_cache_cs);
    return hit;
}

static void cover_cache_store(const IfCoverInput *in, const uint8_t *data, size_t size, const wchar_t *hint_name)
{
    uint64_t fsize = 0;
    FILETIME mtime = {0, 0};
    wchar_t *path_dup;
    uint8_t *data_dup;
    wchar_t *hint_dup;
    int i, slot = -1;

    if (!in || in->is_memory || !in->path || !data || size == 0 ||
        size > COVER_CACHE_MAX_BYTES || !g_cache_cs_init)
        return;
    if (!get_file_stat(in->path, &fsize, &mtime))
        return;

    path_dup = _wcsdup(in->path);
    data_dup = (uint8_t *)malloc(size);
    hint_dup = (hint_name && hint_name[0]) ? _wcsdup(hint_name) : NULL;
    if (!path_dup || !data_dup) {
        free(path_dup);
        free(data_dup);
        free(hint_dup);
        return;
    }
    memcpy(data_dup, data, size);

    EnterCriticalSection(&g_cache_cs);
    for (i = 0; i < COVER_CACHE_SLOTS; i++) {
        if (g_cache[i].path && g_cache[i].offset == in->offset &&
            _wcsicmp(g_cache[i].path, in->path) == 0) {
            cover_cache_free_slot_locked(i);
            slot = i;
            break;
        }
    }
    while (g_cache_total_bytes + size > COVER_CACHE_TOTAL_BYTES) {
        size_t before = g_cache_total_bytes;
        cover_cache_evict_one_locked();
        if (g_cache_total_bytes == before)
            break;
    }
    if (slot < 0) {
        for (i = 0; i < COVER_CACHE_SLOTS; i++) {
            if (!g_cache[i].data) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        cover_cache_evict_one_locked();
        for (i = 0; i < COVER_CACHE_SLOTS; i++) {
            if (!g_cache[i].data) {
                slot = i;
                break;
            }
        }
    }
    if (slot >= 0) {
        g_cache[slot].path = path_dup;
        g_cache[slot].offset = in->offset;
        g_cache[slot].file_size = fsize;
        g_cache[slot].mtime = mtime;
        g_cache[slot].data = data_dup;
        g_cache[slot].size = size;
        g_cache[slot].hint_name = hint_dup;
        g_cache[slot].stamp = ++g_cache_clock;
        g_cache_total_bytes += size;
    } else {
        free(path_dup);
        free(data_dup);
        free(hint_dup);
    }
    LeaveCriticalSection(&g_cache_cs);
}

/* -------------------------------------------------------------------------
 * Optional UnRAR64.dll / UnRAR.dll fast first-image path for RAR/CBR
 * (Official WinRAR dll.hpp uses #pragma pack(push, 1))
 * ------------------------------------------------------------------------- */

#define UNRAR_OM_EXTRACT       1
#define UNRAR_SKIP             0
#define UNRAR_TEST             1
#define UNRAR_RHDF_ENCRYPTED   0x04
#define UNRAR_RHDF_DIRECTORY   0x20
#define UNRAR_UCM_CHANGEVOL    0
#define UNRAR_UCM_PROCESSDATA  1
#define UNRAR_UCM_NEEDPASS     2
#define UNRAR_UCM_CHANGEVOLW   3
#define UNRAR_UCM_NEEDPASSW    4
#define UNRAR_UCM_LARGEDICT    5

typedef int (CALLBACK *UNRAR_CALLBACK)(UINT msg, LPARAM UserData, LPARAM P1, LPARAM P2);

#pragma pack(push, 1)
typedef struct UnrarOpenDataEx {
    char           *ArcName;
    wchar_t        *ArcNameW;
    unsigned int    OpenMode;
    unsigned int    OpenResult;
    char           *CmtBuf;
    unsigned int    CmtBufSize;
    unsigned int    CmtSize;
    unsigned int    CmtState;
    unsigned int    Flags;
    UNRAR_CALLBACK  Callback;
    LPARAM          UserData;
    unsigned int    OpFlags;
    wchar_t        *CmtBufW;
    wchar_t        *MarkOfTheWeb;
    unsigned int    Reserved[23];
} UnrarOpenDataEx;

typedef struct UnrarHeaderDataEx {
    char         ArcName[1024];
    wchar_t      ArcNameW[1024];
    char         FileName[1024];
    wchar_t      FileNameW[1024];
    unsigned int Flags;
    unsigned int PackSize;
    unsigned int PackSizeHigh;
    unsigned int UnpSize;
    unsigned int UnpSizeHigh;
    unsigned int HostOS;
    unsigned int FileCRC;
    unsigned int FileTime;
    unsigned int UnpVer;
    unsigned int Method;
    unsigned int FileAttr;
    char        *CmtBuf;
    unsigned int CmtBufSize;
    unsigned int CmtSize;
    unsigned int CmtState;
    unsigned int DictSize;
    unsigned int HashType;
    char         Hash[32];
    unsigned int RedirType;
    wchar_t     *RedirName;
    unsigned int RedirNameSize;
    unsigned int DirTarget;
    unsigned int MtimeLow;
    unsigned int MtimeHigh;
    unsigned int CtimeLow;
    unsigned int CtimeHigh;
    unsigned int AtimeLow;
    unsigned int AtimeHigh;
    wchar_t     *ArcNameEx;
    unsigned int ArcNameExSize;
    wchar_t     *FileNameEx;
    unsigned int FileNameExSize;
    unsigned int Reserved[982];
} UnrarHeaderDataEx;
#pragma pack(pop)

typedef HANDLE (WINAPI *RAROpenArchiveEx_fn)(UnrarOpenDataEx *);
typedef int    (WINAPI *RARCloseArchive_fn)(HANDLE);
typedef int    (WINAPI *RARReadHeaderEx_fn)(HANDLE, UnrarHeaderDataEx *);
typedef int    (WINAPI *RARProcessFileW_fn)(HANDLE, int, wchar_t *, wchar_t *);

static int g_unrar_tried = 0;
static int g_unrar_ready = 0;
static HMODULE g_unrar_mod = NULL;
static RAROpenArchiveEx_fn g_rar_open = NULL;
static RARCloseArchive_fn  g_rar_close = NULL;
static RARReadHeaderEx_fn  g_rar_read_hdr = NULL;
static RARProcessFileW_fn  g_rar_process = NULL;

static int unrar_ensure_loaded(void)
{
    if (g_unrar_tried)
        return g_unrar_ready;

    EnterCriticalSection(&g_7z_cs);
    if (!g_unrar_tried) {
        g_unrar_tried = 1;
#ifdef _WIN64
        g_unrar_mod = ifcover_load_companion_dll(L"UnRAR64.dll");
        if (!g_unrar_mod)
            g_unrar_mod = ifcover_load_companion_dll(L"UnRAR.dll");
#else
        g_unrar_mod = ifcover_load_companion_dll(L"UnRAR.dll");
#endif
        if (g_unrar_mod) {
            g_rar_open     = (RAROpenArchiveEx_fn)GetProcAddress(g_unrar_mod, "RAROpenArchiveEx");
            g_rar_close    = (RARCloseArchive_fn)GetProcAddress(g_unrar_mod, "RARCloseArchive");
            g_rar_read_hdr = (RARReadHeaderEx_fn)GetProcAddress(g_unrar_mod, "RARReadHeaderEx");
            g_rar_process  = (RARProcessFileW_fn)GetProcAddress(g_unrar_mod, "RARProcessFileW");
            if (g_rar_open && g_rar_close && g_rar_read_hdr && g_rar_process)
                g_unrar_ready = 1;
        }
    }
    LeaveCriticalSection(&g_7z_cs);
    return g_unrar_ready;
}

void ifcover_archive_init(void)
{
    if (!g_7z_cs_init) {
        InitializeCriticalSection(&g_7z_cs);
        g_7z_cs_init = 1;
    }
    if (!g_cache_cs_init) {
        InitializeCriticalSection(&g_cache_cs);
        g_cache_cs_init = 1;
    }
}

void ifcover_archive_shutdown(void)
{
    if (g_cache_cs_init) {
        EnterCriticalSection(&g_cache_cs);
        cover_cache_clear_locked();
        LeaveCriticalSection(&g_cache_cs);
        DeleteCriticalSection(&g_cache_cs);
        g_cache_cs_init = 0;
    }
    if (g_7z_cs_init) {
        DeleteCriticalSection(&g_7z_cs);
        g_7z_cs_init = 0;
    }
}

static int is_wanted_format_name(const wchar_t *name)
{
    static const wchar_t *const wanted[] = {
        L"zip", L"rar5", L"rar", L"7z", L"lzh", L"tar"
    };
    size_t i;
    if (!name) return 0;
    for (i = 0; i < sizeof(wanted) / sizeof(wanted[0]); i++) {
        if (_wcsicmp(name, wanted[i]) == 0)
            return 1;
    }
    return 0;
}

static int z7_ensure_loaded(void)
{
    Z7_GetNumberOfFormats_fn get_num;
    Z7_GetHandlerProperty2_fn get_prop2;
    uint32_t count = 0, i;

    if (g_7z_tried)
        return g_7z_ready;

    EnterCriticalSection(&g_7z_cs);
    if (g_7z_tried) {
        LeaveCriticalSection(&g_7z_cs);
        return g_7z_ready;
    }
    g_7z_tried = 1;

    g_7z_mod = ifcover_load_companion_dll(L"7z.dll");
    if (!g_7z_mod) {
        LeaveCriticalSection(&g_7z_cs);
        return 0;
    }

    g_7z_create = (Z7_CreateObject_fn)GetProcAddress(g_7z_mod, "CreateObject");
    get_num     = (Z7_GetNumberOfFormats_fn)GetProcAddress(g_7z_mod, "GetNumberOfFormats");
    get_prop2   = (Z7_GetHandlerProperty2_fn)GetProcAddress(g_7z_mod, "GetHandlerProperty2");

    if (!g_7z_create || !get_num || !get_prop2) {
        LeaveCriticalSection(&g_7z_cs);
        return 0;
    }

    if (SUCCEEDED(get_num(&count))) {
        for (i = 0; i < count && g_num_formats < MAX_FORMATS; i++) {
            PROPVARIANT pv;
            Z7Format fmt;
            memset(&fmt, 0, sizeof(fmt));

            PropVariantInit(&pv);
            if (FAILED(get_prop2(i, Z7_HPID_Name, &pv)) || pv.vt != VT_BSTR || !pv.bstrVal) {
                PropVariantClear(&pv);
                continue;
            }
            if (!is_wanted_format_name(pv.bstrVal)) {
                PropVariantClear(&pv);
                continue;
            }
            wcsncpy(fmt.name, pv.bstrVal, 31);
            fmt.name[31] = L'\0';
            PropVariantClear(&pv);

            PropVariantInit(&pv);
            if (FAILED(get_prop2(i, Z7_HPID_ClassID, &pv)) ||
                pv.vt != VT_BSTR || !pv.bstrVal ||
                SysStringByteLen(pv.bstrVal) != sizeof(GUID)) {
                PropVariantClear(&pv);
                continue;
            }
            memcpy(&fmt.clsid, pv.bstrVal, sizeof(GUID));
            PropVariantClear(&pv);

            PropVariantInit(&pv);
            if (SUCCEEDED(get_prop2(i, Z7_HPID_SignatureOffset, &pv)) && pv.vt == VT_UI4) {
                fmt.sig_offset = pv.ulVal;
            }
            PropVariantClear(&pv);

            PropVariantInit(&pv);
            if (SUCCEEDED(get_prop2(i, Z7_HPID_Signature, &pv)) &&
                pv.vt == VT_BSTR && pv.bstrVal) {
                UINT blen = SysStringByteLen(pv.bstrVal);
                if (blen > 0 && blen <= MAX_SIG_LEN) {
                    memcpy(fmt.sigs[0].bytes, pv.bstrVal, blen);
                    fmt.sigs[0].len = blen;
                    fmt.num_sigs = 1;
                }
            }
            PropVariantClear(&pv);

            if (fmt.num_sigs == 0) {
                PropVariantInit(&pv);
                if (SUCCEEDED(get_prop2(i, Z7_HPID_MultiSignature, &pv)) &&
                    pv.vt == VT_BSTR && pv.bstrVal) {
                    const uint8_t *p = (const uint8_t *)pv.bstrVal;
                    UINT rem = SysStringByteLen(pv.bstrVal);
                    while (rem > 0 && fmt.num_sigs < MAX_SIGS_PER_FMT) {
                        UINT slen = *p++;
                        rem--;
                        if (slen > rem)
                            break;
                        if (slen > 0 && slen <= MAX_SIG_LEN) {
                            memcpy(fmt.sigs[fmt.num_sigs].bytes, p, slen);
                            fmt.sigs[fmt.num_sigs].len = slen;
                            fmt.num_sigs++;
                        }
                        p += slen;
                        rem -= slen;
                    }
                }
                PropVariantClear(&pv);
            }

            g_formats[g_num_formats++] = fmt;
        }
    }

    g_7z_ready = (g_num_formats > 0);
    LeaveCriticalSection(&g_7z_cs);
    return g_7z_ready;
}

/* -------------------------------------------------------------------------
 * Custom COM IInStream (file handle or memory buffer)
 * ------------------------------------------------------------------------- */

typedef struct InStreamObj InStreamObj;
typedef struct InStreamVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(InStreamObj *This, REFIID riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(InStreamObj *This);
    ULONG   (STDMETHODCALLTYPE *Release)(InStreamObj *This);
    HRESULT (STDMETHODCALLTYPE *Read)(InStreamObj *This, void *data, uint32_t size, uint32_t *processedSize);
    HRESULT (STDMETHODCALLTYPE *Seek)(InStreamObj *This, int64_t offset, uint32_t seekOrigin, uint64_t *newPosition);
} InStreamVtbl;

#define INSTREAM_BUF_SIZE 65536

struct InStreamObj {
    const InStreamVtbl *lpVtbl;
    LONG           ref_count;
    int            is_memory;
    HANDLE         hFile;
    uint64_t       base_offset;
    uint64_t       length;
    uint64_t       pos;
    uint64_t       file_pos;      /* Actual Win32 file pointer relative to base_offset */
    uint64_t       buf_start;     /* Start offset of buffered window */
    size_t         buf_len;       /* Valid bytes in buf */
    uint8_t       *buf;           /* 64KB read-ahead buffer for disk files */
    const uint8_t *mem;
};

static HRESULT STDMETHODCALLTYPE InStream_QI(InStreamObj *This, REFIID riid, void **ppv)
{
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &Z7_IID_IUnknown) ||
        IsEqualIID(riid, &Z7_IID_ISequentialInStream) ||
        IsEqualIID(riid, &Z7_IID_IInStream)) {
        *ppv = This;
        InterlockedIncrement(&This->ref_count);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE InStream_AddRef(InStreamObj *This)
{
    return (ULONG)InterlockedIncrement(&This->ref_count);
}

static ULONG STDMETHODCALLTYPE InStream_Release(InStreamObj *This)
{
    LONG c = InterlockedDecrement(&This->ref_count);
    if (c == 0) {
        if (!This->is_memory && This->hFile != INVALID_HANDLE_VALUE)
            CloseHandle(This->hFile);
        free(This->buf);
        free(This);
    }
    return (ULONG)c;
}

static HRESULT STDMETHODCALLTYPE InStream_Read(InStreamObj *This, void *data, uint32_t size, uint32_t *processedSize)
{
    uint32_t to_read;
    if (processedSize) *processedSize = 0;
    if (size == 0) return S_OK;
    if (This->pos >= This->length) return S_OK;

    {
        uint64_t rem = This->length - This->pos;
        to_read = (rem < (uint64_t)size) ? (uint32_t)rem : size;
    }

    if (This->is_memory) {
        memcpy(data, This->mem + This->pos, to_read);
        This->pos += to_read;
        if (processedSize) *processedSize = to_read;
        return S_OK;
    }

    /* Fast path: serve directly from 64KB read-ahead buffer */
    if (This->buf && This->buf_len > 0 &&
        This->pos >= This->buf_start &&
        This->pos < This->buf_start + (uint64_t)This->buf_len) {
        size_t off = (size_t)(This->pos - This->buf_start);
        size_t avail = This->buf_len - off;
        uint32_t take = ((uint64_t)avail < (uint64_t)to_read) ? (uint32_t)avail : to_read;
        memcpy(data, This->buf + off, take);
        This->pos += take;
        if (processedSize) *processedSize = take;
        return S_OK;
    }

    /* Cache miss: seek OS file pointer lazily only when needed */
    if (This->file_pos != This->pos) {
        LARGE_INTEGER li;
        li.QuadPart = (LONGLONG)(This->base_offset + This->pos);
        if (!SetFilePointerEx(This->hFile, li, NULL, FILE_BEGIN))
            return HRESULT_FROM_WIN32(GetLastError());
        This->file_pos = This->pos;
    }

    /* Large read: bypass buffer directly into caller's destination */
    if (!This->buf || to_read >= INSTREAM_BUF_SIZE) {
        DWORD got = 0;
        if (!ReadFile(This->hFile, data, to_read, &got, NULL))
            return HRESULT_FROM_WIN32(GetLastError());
        This->pos += got;
        This->file_pos += got;
        if (processedSize) *processedSize = got;
        return S_OK;
    }

    /* Small read: refill 64KB read-ahead buffer in one ReadFile call */
    {
        uint64_t rem = This->length - This->pos;
        DWORD want = (rem < INSTREAM_BUF_SIZE) ? (DWORD)rem : INSTREAM_BUF_SIZE;
        DWORD got = 0;
        if (!ReadFile(This->hFile, This->buf, want, &got, NULL))
            return HRESULT_FROM_WIN32(GetLastError());
        This->buf_start = This->pos;
        This->buf_len = got;
        This->file_pos += got;

        {
            uint32_t take = (got < to_read) ? got : to_read;
            if (take > 0)
                memcpy(data, This->buf, take);
            This->pos += take;
            if (processedSize) *processedSize = take;
        }
        return S_OK;
    }
}

static HRESULT STDMETHODCALLTYPE InStream_Seek(InStreamObj *This, int64_t offset, uint32_t seekOrigin, uint64_t *newPosition)
{
    int64_t target;
    switch (seekOrigin) {
    case STREAM_SEEK_SET: target = offset; break;
    case STREAM_SEEK_CUR: target = (int64_t)This->pos + offset; break;
    case STREAM_SEEK_END: target = (int64_t)This->length + offset; break;
    default: return STG_E_INVALIDFUNCTION;
    }
    if (target < 0)
        return HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);

    /* Lazy seek: OS SetFilePointerEx is deferred until a cache-miss Read */
    This->pos = (uint64_t)target;
    if (newPosition) *newPosition = This->pos;
    return S_OK;
}

static const InStreamVtbl g_in_stream_vtbl = {
    InStream_QI, InStream_AddRef, InStream_Release, InStream_Read, InStream_Seek
};

static InStreamObj *in_stream_create(const IfCoverInput *in)
{
    InStreamObj *obj = (InStreamObj *)calloc(1, sizeof(InStreamObj));
    if (!obj) return NULL;
    obj->lpVtbl = &g_in_stream_vtbl;
    obj->ref_count = 1;
    obj->hFile = INVALID_HANDLE_VALUE;

    if (in->is_memory) {
        if (!in->mem || in->mem_size == 0) {
            free(obj);
            return NULL;
        }
        obj->is_memory = 1;
        obj->mem = in->mem;
        obj->length = in->mem_size;
    } else {
        LARGE_INTEGER fsize;
        uint64_t offset;
        if (!in->path || !in->path[0]) {
            free(obj);
            return NULL;
        }
        obj->hFile = CreateFileW(
            in->path,
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            NULL);
        if (obj->hFile == INVALID_HANDLE_VALUE) {
            free(obj);
            return NULL;
        }
        if (!GetFileSizeEx(obj->hFile, &fsize) || fsize.QuadPart <= 0) {
            CloseHandle(obj->hFile);
            free(obj);
            return NULL;
        }
        offset = (in->offset > 0) ? (uint64_t)in->offset : 0ULL;
        if (offset >= (uint64_t)fsize.QuadPart) {
            CloseHandle(obj->hFile);
            free(obj);
            return NULL;
        }
        obj->base_offset = offset;
        obj->length = (uint64_t)fsize.QuadPart - offset;
        obj->file_pos = 0;
        obj->buf = (uint8_t *)malloc(INSTREAM_BUF_SIZE);
        if (offset > 0) {
            LARGE_INTEGER li;
            li.QuadPart = (LONGLONG)offset;
            SetFilePointerEx(obj->hFile, li, NULL, FILE_BEGIN);
        }
    }
    return obj;
}

/* -------------------------------------------------------------------------
 * Custom COM IArchiveOpenCallback (no password interface -> never prompts)
 * ------------------------------------------------------------------------- */

typedef struct OpenCbObj OpenCbObj;
typedef struct OpenCbVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(OpenCbObj *This, REFIID riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(OpenCbObj *This);
    ULONG   (STDMETHODCALLTYPE *Release)(OpenCbObj *This);
    HRESULT (STDMETHODCALLTYPE *SetTotal)(OpenCbObj *This, const uint64_t *files, const uint64_t *bytes);
    HRESULT (STDMETHODCALLTYPE *SetCompleted)(OpenCbObj *This, const uint64_t *files, const uint64_t *bytes);
} OpenCbVtbl;

struct OpenCbObj {
    const OpenCbVtbl *lpVtbl;
    LONG ref_count;
};

static HRESULT STDMETHODCALLTYPE OpenCb_QI(OpenCbObj *This, REFIID riid, void **ppv)
{
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &Z7_IID_IUnknown) || IsEqualIID(riid, &Z7_IID_IArchiveOpenCallback)) {
        *ppv = This;
        InterlockedIncrement(&This->ref_count);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE OpenCb_AddRef(OpenCbObj *This)
{
    return (ULONG)InterlockedIncrement(&This->ref_count);
}

static ULONG STDMETHODCALLTYPE OpenCb_Release(OpenCbObj *This)
{
    return (ULONG)InterlockedDecrement(&This->ref_count);
}

static HRESULT STDMETHODCALLTYPE OpenCb_SetTotal(OpenCbObj *This, const uint64_t *f, const uint64_t *b)
{
    (void)This; (void)f; (void)b;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE OpenCb_SetCompleted(OpenCbObj *This, const uint64_t *f, const uint64_t *b)
{
    (void)This; (void)f; (void)b;
    return S_OK;
}

static const OpenCbVtbl g_open_cb_vtbl = {
    OpenCb_QI, OpenCb_AddRef, OpenCb_Release, OpenCb_SetTotal, OpenCb_SetCompleted
};

/* -------------------------------------------------------------------------
 * Custom COM ISequentialOutStream & IArchiveExtractCallback (extract 1 item to RAM)
 * ------------------------------------------------------------------------- */

typedef struct MemOutStream MemOutStream;
typedef struct MemOutStreamVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(MemOutStream *This, REFIID riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(MemOutStream *This);
    ULONG   (STDMETHODCALLTYPE *Release)(MemOutStream *This);
    HRESULT (STDMETHODCALLTYPE *Write)(MemOutStream *This, const void *data, uint32_t size, uint32_t *processedSize);
} MemOutStreamVtbl;

struct MemOutStream {
    const MemOutStreamVtbl *lpVtbl;
    LONG     ref_count;
    uint8_t *buf;
    size_t   size;
    size_t   cap;
    size_t   max_bytes;
    int      overflow;
};

static HRESULT STDMETHODCALLTYPE MemOut_QI(MemOutStream *This, REFIID riid, void **ppv)
{
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &Z7_IID_IUnknown) || IsEqualIID(riid, &Z7_IID_ISequentialOutStream)) {
        *ppv = This;
        InterlockedIncrement(&This->ref_count);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE MemOut_AddRef(MemOutStream *This)
{
    return (ULONG)InterlockedIncrement(&This->ref_count);
}

static ULONG STDMETHODCALLTYPE MemOut_Release(MemOutStream *This)
{
    LONG c = InterlockedDecrement(&This->ref_count);
    if (c == 0) {
        free(This->buf);
        free(This);
    }
    return (ULONG)c;
}

static HRESULT STDMETHODCALLTYPE MemOut_Write(MemOutStream *This, const void *data, uint32_t size, uint32_t *processedSize)
{
    if (processedSize) *processedSize = 0;
    if (size == 0) return S_OK;

    if (This->size + (size_t)size > This->max_bytes) {
        This->overflow = 1;
        return E_ABORT;
    }
    if (This->size + (size_t)size > This->cap) {
        size_t new_cap = This->cap ? This->cap * 2 : 65536;
        while (new_cap < This->size + (size_t)size)
            new_cap *= 2;
        if (new_cap > This->max_bytes)
            new_cap = This->max_bytes;
        uint8_t *nb = (uint8_t *)realloc(This->buf, new_cap);
        if (!nb)
            return E_OUTOFMEMORY;
        This->buf = nb;
        This->cap = new_cap;
    }
    memcpy(This->buf + This->size, data, size);
    This->size += size;
    if (processedSize) *processedSize = size;
    return S_OK;
}

static const MemOutStreamVtbl g_mem_out_vtbl = {
    MemOut_QI, MemOut_AddRef, MemOut_Release, MemOut_Write
};

typedef struct ExtractCbObj ExtractCbObj;
typedef struct ExtractCbVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(ExtractCbObj *This, REFIID riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(ExtractCbObj *This);
    ULONG   (STDMETHODCALLTYPE *Release)(ExtractCbObj *This);
    HRESULT (STDMETHODCALLTYPE *SetTotal)(ExtractCbObj *This, uint64_t total);
    HRESULT (STDMETHODCALLTYPE *SetCompleted)(ExtractCbObj *This, const uint64_t *completeValue);
    HRESULT (STDMETHODCALLTYPE *GetStream)(ExtractCbObj *This, uint32_t index, void **outStream, int32_t askExtractMode);
    HRESULT (STDMETHODCALLTYPE *PrepareOperation)(ExtractCbObj *This, int32_t askExtractMode);
    HRESULT (STDMETHODCALLTYPE *SetOperationResult)(ExtractCbObj *This, int32_t opRes);
} ExtractCbVtbl;

struct ExtractCbObj {
    const ExtractCbVtbl *lpVtbl;
    LONG          ref_count;
    uint32_t      target_index;
    MemOutStream *out_stream;
    int32_t       op_res;
    int           got_stream;
};

static HRESULT STDMETHODCALLTYPE ExtractCb_QI(ExtractCbObj *This, REFIID riid, void **ppv)
{
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &Z7_IID_IUnknown) ||
        IsEqualIID(riid, &Z7_IID_IProgress) ||
        IsEqualIID(riid, &Z7_IID_IArchiveExtractCallback)) {
        *ppv = This;
        InterlockedIncrement(&This->ref_count);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE ExtractCb_AddRef(ExtractCbObj *This)
{
    return (ULONG)InterlockedIncrement(&This->ref_count);
}

static ULONG STDMETHODCALLTYPE ExtractCb_Release(ExtractCbObj *This)
{
    return (ULONG)InterlockedDecrement(&This->ref_count);
}

static HRESULT STDMETHODCALLTYPE ExtractCb_SetTotal(ExtractCbObj *This, uint64_t total)
{
    (void)This; (void)total;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ExtractCb_SetCompleted(ExtractCbObj *This, const uint64_t *v)
{
    (void)This; (void)v;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ExtractCb_GetStream(ExtractCbObj *This, uint32_t index, void **outStream, int32_t askExtractMode)
{
    if (!outStream) return E_POINTER;
    *outStream = NULL;
    if (askExtractMode == Z7_ASK_EXTRACT && index == This->target_index && This->out_stream) {
        This->got_stream = 1;
        MemOut_AddRef(This->out_stream);
        *outStream = This->out_stream;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ExtractCb_PrepareOperation(ExtractCbObj *This, int32_t mode)
{
    (void)This; (void)mode;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ExtractCb_SetOperationResult(ExtractCbObj *This, int32_t opRes)
{
    This->op_res = opRes;
    return S_OK;
}

static const ExtractCbVtbl g_extract_cb_vtbl = {
    ExtractCb_QI, ExtractCb_AddRef, ExtractCb_Release,
    ExtractCb_SetTotal, ExtractCb_SetCompleted,
    ExtractCb_GetStream, ExtractCb_PrepareOperation, ExtractCb_SetOperationResult
};

static int extract_item_to_mem(
    Z7InArchive *arc,
    uint32_t index,
    size_t max_bytes,
    uint8_t **out_buf,
    size_t *out_size)
{
    MemOutStream *ms;
    ExtractCbObj cb;
    HRESULT hr;

    *out_buf = NULL;
    *out_size = 0;

    ms = (MemOutStream *)calloc(1, sizeof(MemOutStream));
    if (!ms) return 0;
    ms->lpVtbl = &g_mem_out_vtbl;
    ms->ref_count = 1;
    ms->max_bytes = max_bytes;

    memset(&cb, 0, sizeof(cb));
    cb.lpVtbl = &g_extract_cb_vtbl;
    cb.ref_count = 1;
    cb.target_index = index;
    cb.out_stream = ms;
    cb.op_res = -1;

    hr = arc->lpVtbl->Extract(arc, &index, 1, 0, &cb);
    if (SUCCEEDED(hr) && cb.got_stream && cb.op_res == Z7_OPRES_OK &&
        !ms->overflow && ms->buf && ms->size > 0) {
        *out_buf = ms->buf;
        *out_size = ms->size;
        ms->buf = NULL; /* Transfer ownership */
        MemOut_Release(ms);
        return 1;
    }

    MemOut_Release(ms);
    return 0;
}

/* -------------------------------------------------------------------------
 * Path / Extension / Natural sort helpers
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

static int is_image_ext_w(const wchar_t *path)
{
    static const wchar_t *const exts[] = {
        L"jpg", L"jpeg", L"jfif", L"png", L"webp", L"bmp", L"gif",
        L"tif", L"tiff", L"ico", L"avif", L"heic", L"heif", L"jxl"
    };
    const wchar_t *ext = get_ext_w(path);
    size_t i;
    if (!ext) return 0;
    for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (_wcsicmp(ext, exts[i]) == 0)
            return 1;
    }
    return 0;
}

static int is_xhtml_or_svg_ext_w(const wchar_t *path)
{
    const wchar_t *ext = get_ext_w(path);
    if (!ext) return 0;
    return (_wcsicmp(ext, L"xhtml") == 0 ||
            _wcsicmp(ext, L"html") == 0 ||
            _wcsicmp(ext, L"htm") == 0 ||
            _wcsicmp(ext, L"svg") == 0);
}

static int is_office_ext_w(const wchar_t *path)
{
    static const wchar_t *const exts[] = {
        L"docx", L"xlsx", L"pptx", L"odt", L"ods", L"odp"
    };
    const wchar_t *ext = get_ext_w(path);
    size_t i;
    if (!ext) return 0;
    for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (_wcsicmp(ext, exts[i]) == 0)
            return 1;
    }
    return 0;
}

static int is_office_thumb_path_w(const wchar_t *path)
{
    static const wchar_t *const prefixes[] = {
        L"docProps/thumbnail.",
        L"Thumbnails/thumbnail."
    };
    const wchar_t *p = path;
    size_t i;
    if (!path) return 0;
    while (*p == L'/' || *p == L'\\') p++;
    for (i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        const wchar_t *a = p;
        const wchar_t *b = prefixes[i];
        int match = 1;
        while (*b) {
            wchar_t ca = (*a == L'\\') ? L'/' : towlower(*a);
            wchar_t cb = (*b == L'\\') ? L'/' : towlower(*b);
            if (!*a || ca != cb) {
                match = 0;
                break;
            }
            a++;
            b++;
        }
        if (match && *a) {
            if (is_image_ext_w(p) ||
                _wcsicmp(a, L"emf") == 0 ||
                _wcsicmp(a, L"wmf") == 0) {
                return 1;
            }
        }
    }
    return 0;
}

static int is_junk_archive_path(const wchar_t *path)
{
    const wchar_t *p = path;
    if (!path || !path[0]) return 1;

    while (*p) {
        while (*p == L'/' || *p == L'\\') p++;
        if (!*p) break;

        /* Skip hidden dotfiles/dotdirs (.DS_Store, ._foo, .git, etc.) */
        if (*p == L'.')
            return 1;

        /* Skip __MACOSX directory */
        if (_wcsnicmp(p, L"__MACOSX", 8) == 0 &&
            (p[8] == L'/' || p[8] == L'\\' || p[8] == L'\0'))
            return 1;

        /* Skip Thumbs.db / desktop.ini */
        if ((_wcsicmp(p, L"Thumbs.db") == 0) || (_wcsicmp(p, L"desktop.ini") == 0))
            return 1;

        while (*p && *p != L'/' && *p != L'\\') p++;
    }
    return 0;
}

static int is_ascii_digit_w(wchar_t c)
{
    return (c >= L'0' && c <= L'9');
}

static wchar_t norm_sep_lower(wchar_t c)
{
    if (c == L'\\') return L'/';
    return towlower(c);
}

static int natural_path_cmp(const wchar_t *a, const wchar_t *b)
{
    while (*a && *b) {
        if (is_ascii_digit_w(*a) && is_ascii_digit_w(*b)) {
            const wchar_t *sa = a, *sb = b;
            const wchar_t *za, *zb;
            size_t la, lb, ta, tb;

            while (*a == L'0') a++;
            while (*b == L'0') b++;
            za = a; zb = b;
            while (is_ascii_digit_w(*a)) a++;
            while (is_ascii_digit_w(*b)) b++;

            la = (size_t)(a - za);
            lb = (size_t)(b - zb);
            if (la != lb)
                return (la < lb) ? -1 : 1;
            {
                size_t k;
                for (k = 0; k < la; k++) {
                    if (za[k] != zb[k])
                        return (za[k] < zb[k]) ? -1 : 1;
                }
            }
            ta = (size_t)(a - sa);
            tb = (size_t)(b - sb);
            if (ta != tb)
                return (ta < tb) ? -1 : 1;
        } else {
            wchar_t ca = norm_sep_lower(*a);
            wchar_t cb = norm_sep_lower(*b);
            if (ca != cb)
                return (ca < cb) ? -1 : 1;
            a++;
            b++;
        }
    }
    if (*a == *b) return 0;
    return (*a < *b) ? -1 : 1;
}

static int paths_equal_norm(const wchar_t *a, const wchar_t *b)
{
    while (*a == L'/' || *a == L'\\') a++;
    while (*b == L'/' || *b == L'\\') b++;
    while (*a && *b) {
        if (norm_sep_lower(*a) != norm_sep_lower(*b))
            return 0;
        a++;
        b++;
    }
    return (*a == L'\0' && *b == L'\0');
}

static int lex_path_cmp(const wchar_t *a, const wchar_t *b)
{
    while (*a && *b) {
        wchar_t ca = norm_sep_lower(*a);
        wchar_t cb = norm_sep_lower(*b);
        if (ca != cb)
            return (ca < cb) ? -1 : 1;
        a++;
        b++;
    }
    if (*a == *b) return 0;
    return (*a < *b) ? -1 : 1;
}

static int has_cover_word_in_basename(const wchar_t *path)
{
    static const wchar_t *const keywords[] = {
        L"cover", L"folder", L"front", L"title", L"hyoushi", L"hyoshi", L"\u8868\u7D19"
    };
    const wchar_t *base = path;
    const wchar_t *p = path;
    const wchar_t *dot = NULL;
    size_t blen, k;

    while (*p) {
        if (*p == L'/' || *p == L'\\') {
            base = p + 1;
            dot = NULL;
        } else if (*p == L'.') {
            dot = p;
        }
        p++;
    }
    blen = dot ? (size_t)(dot - base) : wcslen(base);
    if (blen == 0) return 0;

    for (k = 0; k < sizeof(keywords) / sizeof(keywords[0]); k++) {
        size_t kwlen = wcslen(keywords[k]);
        size_t i;
        if (kwlen > blen) continue;
        for (i = 0; i + kwlen <= blen; i++) {
            if (_wcsnicmp(base + i, keywords[k], kwlen) == 0)
                return 1;
        }
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Minimal safe XML tag/attribute scanner for EPUB container.xml / .opf / .xhtml
 * ------------------------------------------------------------------------- */

static int ascii_icmp_n(const char *a, size_t alen, const char *b)
{
    size_t blen = strlen(b);
    size_t i;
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

static int xml_unescape_copy(const char *src, size_t slen, char *dst, size_t cap)
{
    size_t i = 0, o = 0;
    if (cap == 0) return 0;
    while (i < slen && o + 1 < cap) {
        if (src[i] == '&') {
            if (i + 5 <= slen && memcmp(src + i, "&amp;", 5) == 0) {
                dst[o++] = '&'; i += 5; continue;
            }
            if (i + 4 <= slen && memcmp(src + i, "&lt;", 4) == 0) {
                dst[o++] = '<'; i += 4; continue;
            }
            if (i + 4 <= slen && memcmp(src + i, "&gt;", 4) == 0) {
                dst[o++] = '>'; i += 4; continue;
            }
            if (i + 6 <= slen && memcmp(src + i, "&quot;", 6) == 0) {
                dst[o++] = '"'; i += 6; continue;
            }
            if (i + 6 <= slen && memcmp(src + i, "&apos;", 6) == 0) {
                dst[o++] = '\''; i += 6; continue;
            }
        }
        dst[o++] = src[i++];
    }
    dst[o] = '\0';
    return (int)o;
}

/* Extracts attribute by local name (ignores namespace prefix like xlink:href) */
static int xml_get_attr(
    const char *tag_start,
    const char *tag_end,
    const char *attr_local_name,
    char *out_val,
    size_t out_cap)
{
    const char *p = tag_start;
    while (p < tag_end) {
        const char *name_s, *name_e, *local_s;
        const char *val_s, *val_e;
        char quote;

        while (p < tag_end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == '/'))
            p++;
        if (p >= tag_end) break;

        name_s = p;
        local_s = p;
        while (p < tag_end && *p != '=' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '>') {
            if (*p == ':') local_s = p + 1;
            p++;
        }
        name_e = p;

        while (p < tag_end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            p++;
        if (p >= tag_end || *p != '=')
            continue;
        p++;
        while (p < tag_end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            p++;
        if (p >= tag_end) break;

        if (*p == '"' || *p == '\'') {
            quote = *p++;
            val_s = p;
            while (p < tag_end && *p != quote) p++;
            val_e = p;
            if (p < tag_end) p++;
        } else {
            val_s = p;
            while (p < tag_end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '>')
                p++;
            val_e = p;
        }

        if (ascii_icmp_n(local_s, (size_t)(name_e - local_s), attr_local_name) == 0) {
            xml_unescape_copy(val_s, (size_t)(val_e - val_s), out_val, out_cap);
            return 1;
        }
        (void)name_s;
    }
    return 0;
}

/* Finds next opening/self-closing XML tag matching local_name.
   Returns pointer to start of attributes (inside tag), sets *out_end to '>' and *cursor after '>'. */
static const char *xml_next_tag(
    const char **cursor,
    const char *end,
    const char *local_name,
    const char **out_tag_end)
{
    const char *p = *cursor;
    while (p < end) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
        const char *gt;
        const char *name_s, *name_e, *local_s;
        if (!lt || lt + 1 >= end) {
            *cursor = end;
            return NULL;
        }
        p = lt + 1;
        /* Skip comments */
        if (p + 3 <= end && memcmp(p, "!--", 3) == 0) {
            const char *c = p + 3;
            while (c + 3 <= end) {
                if (c[0] == '-' && c[1] == '-' && c[2] == '>') {
                    p = c + 3;
                    break;
                }
                c++;
            }
            if (c + 3 > end) { *cursor = end; return NULL; }
            continue;
        }
        /* Skip closing tags, PI, DOCTYPE */
        if (*p == '/' || *p == '?' || *p == '!') {
            gt = (const char *)memchr(p, '>', (size_t)(end - p));
            if (!gt) { *cursor = end; return NULL; }
            p = gt + 1;
            continue;
        }

        /* Find matching '>' respecting quotes */
        {
            const char *q = p;
            char in_q = 0;
            while (q < end) {
                if (in_q) {
                    if (*q == in_q) in_q = 0;
                } else {
                    if (*q == '"' || *q == '\'') in_q = *q;
                    else if (*q == '>') break;
                }
                q++;
            }
            if (q >= end) { *cursor = end; return NULL; }
            gt = q;
        }

        name_s = p;
        local_s = p;
        while (p < gt && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '/') {
            if (*p == ':') local_s = p + 1;
            p++;
        }
        name_e = p;

        *cursor = gt + 1;
        if (ascii_icmp_n(local_s, (size_t)(name_e - local_s), local_name) == 0) {
            *out_tag_end = gt;
            return p;
        }
        p = gt + 1;
        (void)name_s;
    }
    *cursor = end;
    return NULL;
}

static int token_list_contains(const char *list, const char *token)
{
    const char *p = list;
    while (*p) {
        const char *s;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        if (ascii_icmp_n(s, (size_t)(p - s), token) == 0)
            return 1;
    }
    return 0;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Resolves relative href (UTF-8, possibly URL-encoded) against base_file_w (archive path) */
static int resolve_epub_href(
    const wchar_t *base_file_w,
    const char *href_utf8,
    wchar_t *out_w,
    size_t out_cap)
{
    char decoded[1024];
    wchar_t href_w[1024];
    wchar_t joined[2048];
    const wchar_t *segs[128];
    size_t seg_lens[128];
    int nsegs = 0;
    size_t i = 0, o = 0;
    const wchar_t *p;

    if (!href_utf8 || !href_utf8[0]) return 0;

    /* URL-decode and stop at '#' or '?' */
    while (href_utf8[i] && href_utf8[i] != '#' && href_utf8[i] != '?' && o + 1 < sizeof(decoded)) {
        if (href_utf8[i] == '%' && href_utf8[i + 1] && href_utf8[i + 2]) {
            int h1 = hex_val(href_utf8[i + 1]);
            int h2 = hex_val(href_utf8[i + 2]);
            if (h1 >= 0 && h2 >= 0) {
                decoded[o++] = (char)((h1 << 4) | h2);
                i += 3;
                continue;
            }
        }
        decoded[o++] = href_utf8[i++];
    }
    decoded[o] = '\0';

    if (MultiByteToWideChar(CP_UTF8, 0, decoded, -1, href_w, (int)(sizeof(href_w) / sizeof(href_w[0]))) <= 0)
        return 0;

    joined[0] = L'\0';
    if (href_w[0] == L'/') {
        wcsncpy(joined, href_w + 1, (sizeof(joined) / sizeof(joined[0])) - 1);
    } else {
        if (base_file_w && base_file_w[0]) {
            const wchar_t *last_sep = NULL;
            for (p = base_file_w; *p; p++) {
                if (*p == L'/' || *p == L'\\') last_sep = p;
            }
            if (last_sep) {
                size_t dlen = (size_t)(last_sep - base_file_w + 1);
                if (dlen < (sizeof(joined) / sizeof(joined[0])) - 1) {
                    memcpy(joined, base_file_w, dlen * sizeof(wchar_t));
                    joined[dlen] = L'\0';
                }
            }
        }
        wcsncat(joined, href_w, (sizeof(joined) / sizeof(joined[0])) - wcslen(joined) - 1);
    }

    /* Normalize '.' and '..' path segments */
    p = joined;
    while (*p) {
        const wchar_t *s;
        size_t slen;
        while (*p == L'/' || *p == L'\\') p++;
        if (!*p) break;
        s = p;
        while (*p && *p != L'/' && *p != L'\\') p++;
        slen = (size_t)(p - s);
        if (slen == 1 && s[0] == L'.') {
            continue;
        } else if (slen == 2 && s[0] == L'.' && s[1] == L'.') {
            if (nsegs > 0) nsegs--;
        } else if (nsegs < 128) {
            segs[nsegs] = s;
            seg_lens[nsegs] = slen;
            nsegs++;
        }
    }

    o = 0;
    for (i = 0; (int)i < nsegs; i++) {
        if (i > 0 && o + 1 < out_cap) out_w[o++] = L'/';
        if (o + seg_lens[i] + 1 >= out_cap) return 0;
        memcpy(out_w + o, segs[i], seg_lens[i] * sizeof(wchar_t));
        o += seg_lens[i];
    }
    out_w[o] = L'\0';
    return (o > 0);
}

/* -------------------------------------------------------------------------
 * Archive item enumeration and cover selection
 * ------------------------------------------------------------------------- */

typedef struct ArcItem {
    uint32_t index;
    wchar_t *path;
    uint64_t size;
    int      is_image;
} ArcItem;

static int cmp_arc_item_natural(const void *a, const void *b)
{
    const ArcItem *ia = (const ArcItem *)a;
    const ArcItem *ib = (const ArcItem *)b;
    return natural_path_cmp(ia->path, ib->path);
}

static int cmp_arc_item_name(const void *a, const void *b)
{
    const ArcItem *ia = (const ArcItem *)a;
    const ArcItem *ib = (const ArcItem *)b;
    return lex_path_cmp(ia->path, ib->path);
}

static int find_item_by_path(const ArcItem *items, size_t count, const wchar_t *target)
{
    size_t i;
    for (i = 0; i < count; i++) {
        if (paths_equal_norm(items[i].path, target))
            return (int)i;
    }
    return -1;
}

typedef int (*ArcExtractFn)(
    void *ctx,
    uint32_t index,
    size_t max_bytes,
    uint8_t **out_buf,
    size_t *out_size);

static int z7_extract_adapter(
    void *ctx,
    uint32_t index,
    size_t max_bytes,
    uint8_t **out_buf,
    size_t *out_size)
{
    return extract_item_to_mem((Z7InArchive *)ctx, index, max_bytes, out_buf, out_size);
}

static int zip_extract_adapter(
    void *ctx,
    uint32_t index,
    size_t max_bytes,
    uint8_t **out_buf,
    size_t *out_size)
{
    return ifcover_zip_extract((ZipArchive *)ctx, (size_t)index, max_bytes, out_buf, out_size);
}

static int find_xhtml_cover_image(
    ArcExtractFn extract_fn,
    void *extract_ctx,
    const ArcItem *items,
    size_t count,
    const wchar_t *xhtml_path,
    uint32_t xhtml_index,
    uint32_t *out_index)
{
    uint8_t *buf = NULL;
    size_t sz = 0;
    const char *cur, *end, *tag_s, *tag_e;
    char href[512];
    wchar_t resolved[1024];

    if (!extract_fn(extract_ctx, xhtml_index, 1024 * 1024, &buf, &sz))
        return 0;

    /* Look for <img src="..."> or <image href="..." / xlink:href="..."> */
    cur = (const char *)buf;
    end = (const char *)buf + sz;
    while ((tag_s = xml_next_tag(&cur, end, "img", &tag_e)) != NULL) {
        if (xml_get_attr(tag_s, tag_e, "src", href, sizeof(href))) {
            if (resolve_epub_href(xhtml_path, href, resolved, 1024)) {
                int idx = find_item_by_path(items, count, resolved);
                if (idx >= 0 && items[idx].is_image) {
                    *out_index = items[idx].index;
                    free(buf);
                    return 1;
                }
            }
        }
    }

    cur = (const char *)buf;
    while ((tag_s = xml_next_tag(&cur, end, "image", &tag_e)) != NULL) {
        if (xml_get_attr(tag_s, tag_e, "href", href, sizeof(href))) {
            if (resolve_epub_href(xhtml_path, href, resolved, 1024)) {
                int idx = find_item_by_path(items, count, resolved);
                if (idx >= 0 && items[idx].is_image) {
                    *out_index = items[idx].index;
                    free(buf);
                    return 1;
                }
            }
        }
    }

    free(buf);
    return 0;
}

static int find_epub_cover_index(
    ArcExtractFn extract_fn,
    void *extract_ctx,
    const ArcItem *items,
    size_t count,
    uint32_t *out_index)
{
    int container_idx = find_item_by_path(items, count, L"META-INF/container.xml");
    int opf_idx = -1;
    uint8_t *buf = NULL;
    size_t sz = 0;

    if (container_idx >= 0) {
        if (extract_fn(extract_ctx, items[container_idx].index, 1024 * 1024, &buf, &sz)) {
            const char *cur = (const char *)buf;
            const char *end = (const char *)buf + sz;
            const char *tag_s, *tag_e;
            char full_path[512];
            while ((tag_s = xml_next_tag(&cur, end, "rootfile", &tag_e)) != NULL) {
                if (xml_get_attr(tag_s, tag_e, "full-path", full_path, sizeof(full_path))) {
                    wchar_t opf_w[1024];
                    if (resolve_epub_href(L"", full_path, opf_w, 1024)) {
                        opf_idx = find_item_by_path(items, count, opf_w);
                        if (opf_idx >= 0) break;
                    }
                }
            }
            free(buf);
            buf = NULL;
        }
    }

    if (opf_idx < 0) {
        size_t i;
        for (i = 0; i < count; i++) {
            const wchar_t *ext = get_ext_w(items[i].path);
            if (ext && _wcsicmp(ext, L"opf") == 0) {
                opf_idx = (int)i;
                break;
            }
        }
    }

    if (opf_idx >= 0 && extract_fn(extract_ctx, items[opf_idx].index, 4 * 1024 * 1024, &buf, &sz)) {
        const wchar_t *opf_path = items[opf_idx].path;
        const char *cur, *end, *tag_s, *tag_e;
        char cover_meta_id[256] = "";
        char first_spine_id[256] = "";
        char prop_val[256], id_val[256], href_val[512], media_val[128];
        wchar_t resolved[1024];
        int xhtml_candidate_idx = -1;

        end = (const char *)buf + sz;

        /* 1. Look for <meta name="cover" content="..."> */
        cur = (const char *)buf;
        while ((tag_s = xml_next_tag(&cur, end, "meta", &tag_e)) != NULL) {
            char name_v[128];
            if (xml_get_attr(tag_s, tag_e, "name", name_v, sizeof(name_v)) &&
                _stricmp(name_v, "cover") == 0) {
                if (xml_get_attr(tag_s, tag_e, "content", cover_meta_id, sizeof(cover_meta_id)))
                    break;
            }
        }

        /* 2. Pass A (EPUB 3): <item properties="...cover-image..." href="..."> */
        cur = (const char *)buf;
        while ((tag_s = xml_next_tag(&cur, end, "item", &tag_e)) != NULL) {
            if (xml_get_attr(tag_s, tag_e, "properties", prop_val, sizeof(prop_val)) &&
                token_list_contains(prop_val, "cover-image") &&
                xml_get_attr(tag_s, tag_e, "href", href_val, sizeof(href_val))) {
                if (resolve_epub_href(opf_path, href_val, resolved, 1024)) {
                    int idx = find_item_by_path(items, count, resolved);
                    if (idx >= 0) {
                        if (items[idx].is_image) {
                            *out_index = items[idx].index;
                            free(buf);
                            return 1;
                        } else if (xhtml_candidate_idx < 0 && is_xhtml_or_svg_ext_w(items[idx].path)) {
                            xhtml_candidate_idx = idx;
                        }
                    }
                }
            }
        }

        /* 3. Pass B (EPUB 2): <item id="<cover_meta_id>" href="..."> */
        if (cover_meta_id[0]) {
            cur = (const char *)buf;
            while ((tag_s = xml_next_tag(&cur, end, "item", &tag_e)) != NULL) {
                if (xml_get_attr(tag_s, tag_e, "id", id_val, sizeof(id_val)) &&
                    strcmp(id_val, cover_meta_id) == 0 &&
                    xml_get_attr(tag_s, tag_e, "href", href_val, sizeof(href_val))) {
                    if (resolve_epub_href(opf_path, href_val, resolved, 1024)) {
                        int idx = find_item_by_path(items, count, resolved);
                        if (idx >= 0) {
                            if (items[idx].is_image) {
                                *out_index = items[idx].index;
                                free(buf);
                                return 1;
                            } else if (xhtml_candidate_idx < 0 && is_xhtml_or_svg_ext_w(items[idx].path)) {
                                xhtml_candidate_idx = idx;
                            }
                        }
                    }
                    break;
                }
            }
        }

        /* 4. Pass C: <item id="cover" / "cover-image"> with image href/media-type */
        cur = (const char *)buf;
        while ((tag_s = xml_next_tag(&cur, end, "item", &tag_e)) != NULL) {
            if (xml_get_attr(tag_s, tag_e, "id", id_val, sizeof(id_val)) &&
                (_stricmp(id_val, "cover") == 0 || _stricmp(id_val, "cover-image") == 0) &&
                xml_get_attr(tag_s, tag_e, "href", href_val, sizeof(href_val))) {
                media_val[0] = '\0';
                xml_get_attr(tag_s, tag_e, "media-type", media_val, sizeof(media_val));
                if (resolve_epub_href(opf_path, href_val, resolved, 1024)) {
                    int idx = find_item_by_path(items, count, resolved);
                    if (idx >= 0) {
                        if (items[idx].is_image || _strnicmp(media_val, "image/", 6) == 0) {
                            if (items[idx].is_image) {
                                *out_index = items[idx].index;
                                free(buf);
                                return 1;
                            }
                        }
                        if (xhtml_candidate_idx < 0 && is_xhtml_or_svg_ext_w(items[idx].path))
                            xhtml_candidate_idx = idx;
                    }
                }
            }
        }

        /* 5. Pass D: First <spine><itemref idref="..."> if it wraps a cover image */
        if (xhtml_candidate_idx < 0) {
            cur = (const char *)buf;
            if ((tag_s = xml_next_tag(&cur, end, "itemref", &tag_e)) != NULL) {
                xml_get_attr(tag_s, tag_e, "idref", first_spine_id, sizeof(first_spine_id));
            }
            if (first_spine_id[0]) {
                cur = (const char *)buf;
                while ((tag_s = xml_next_tag(&cur, end, "item", &tag_e)) != NULL) {
                    if (xml_get_attr(tag_s, tag_e, "id", id_val, sizeof(id_val)) &&
                        strcmp(id_val, first_spine_id) == 0 &&
                        xml_get_attr(tag_s, tag_e, "href", href_val, sizeof(href_val))) {
                        if (resolve_epub_href(opf_path, href_val, resolved, 1024)) {
                            int idx = find_item_by_path(items, count, resolved);
                            if (idx >= 0 && is_xhtml_or_svg_ext_w(items[idx].path))
                                xhtml_candidate_idx = idx;
                        }
                        break;
                    }
                }
            }
        }

        free(buf);

        if (xhtml_candidate_idx >= 0) {
            if (find_xhtml_cover_image(
                    extract_fn, extract_ctx, items, count,
                    items[xhtml_candidate_idx].path,
                    items[xhtml_candidate_idx].index,
                    out_index)) {
                return 1;
            }
        }
    }

    return 0;
}

/* -------------------------------------------------------------------------
 * Open archive via 7z.dll (matching signature first, then extension fallback)
 * ------------------------------------------------------------------------- */

static int format_matches_header(const Z7Format *fmt, const uint8_t *hdr, size_t hdr_len)
{
    int s;
    for (s = 0; s < fmt->num_sigs; s++) {
        if (fmt->sigs[s].len > 0 &&
            (size_t)fmt->sig_offset + fmt->sigs[s].len <= hdr_len &&
            memcmp(hdr + fmt->sig_offset, fmt->sigs[s].bytes, fmt->sigs[s].len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int format_matches_ext(const Z7Format *fmt, const wchar_t *ext)
{
    if (!ext) return 0;
    if (_wcsicmp(fmt->name, L"zip") == 0)
        return (_wcsicmp(ext, L"zip") == 0 || _wcsicmp(ext, L"cbz") == 0 ||
                _wcsicmp(ext, L"epub") == 0 ||
                _wcsicmp(ext, L"docx") == 0 || _wcsicmp(ext, L"xlsx") == 0 ||
                _wcsicmp(ext, L"pptx") == 0 || _wcsicmp(ext, L"odt") == 0 ||
                _wcsicmp(ext, L"ods") == 0 || _wcsicmp(ext, L"odp") == 0);
    if (_wcsicmp(fmt->name, L"rar5") == 0 || _wcsicmp(fmt->name, L"rar") == 0)
        return (_wcsicmp(ext, L"rar") == 0 || _wcsicmp(ext, L"cbr") == 0);
    if (_wcsicmp(fmt->name, L"7z") == 0)
        return (_wcsicmp(ext, L"7z") == 0 || _wcsicmp(ext, L"cb7") == 0);
    if (_wcsicmp(fmt->name, L"lzh") == 0)
        return (_wcsicmp(ext, L"lzh") == 0 || _wcsicmp(ext, L"lha") == 0);
    if (_wcsicmp(fmt->name, L"tar") == 0)
        return (_wcsicmp(ext, L"cbt") == 0 || _wcsicmp(ext, L"tar") == 0);
    return 0;
}

static Z7InArchive *open_archive_with_format(
    const Z7Format *fmt,
    InStreamObj *stream,
    OpenCbObj *open_cb)
{
    Z7InArchive *arc = NULL;
    uint64_t max_check = 65536;
    uint64_t new_pos = 0;

    if (FAILED(g_7z_create(&fmt->clsid, &Z7_IID_IInArchive, (void **)&arc)) || !arc)
        return NULL;

    InStream_Seek(stream, 0, STREAM_SEEK_SET, &new_pos);
    if (arc->lpVtbl->Open(arc, stream, &max_check, open_cb) == S_OK)
        return arc;

    arc->lpVtbl->Close(arc);
    arc->lpVtbl->Release(arc);
    return NULL;
}

static Z7InArchive *open_archive_auto(const IfCoverInput *in, InStreamObj *stream)
{
    uint8_t hdr[2048];
    uint32_t hdr_len = 0;
    uint64_t pos = 0;
    int tried[MAX_FORMATS];
    int i;
    const wchar_t *ext = (!in->is_memory && in->path) ? get_ext_w(in->path) : NULL;
    OpenCbObj open_cb;
    Z7InArchive *arc = NULL;

    memset(tried, 0, sizeof(tried));
    open_cb.lpVtbl = &g_open_cb_vtbl;
    open_cb.ref_count = 1;

    InStream_Seek(stream, 0, STREAM_SEEK_SET, &pos);
    InStream_Read(stream, hdr, sizeof(hdr), &hdr_len);

    /* Pass 1: exact signature matches */
    for (i = 0; i < g_num_formats; i++) {
        if (format_matches_header(&g_formats[i], hdr, hdr_len)) {
            tried[i] = 1;
            arc = open_archive_with_format(&g_formats[i], stream, &open_cb);
            if (arc) return arc;
        }
    }

    /* Pass 2: extension matches (handles SFX or offset headers) */
    if (ext) {
        for (i = 0; i < g_num_formats; i++) {
            if (!tried[i] && format_matches_ext(&g_formats[i], ext)) {
                tried[i] = 1;
                arc = open_archive_with_format(&g_formats[i], stream, &open_cb);
                if (arc) return arc;
            }
        }
    }

    return NULL;
}

/* -------------------------------------------------------------------------
 * Fast RAR/CBR path via UnRAR64.dll / UnRAR.dll (stops at first valid image)
 * ------------------------------------------------------------------------- */

typedef struct UnrarMemBuf {
    uint8_t *buf;
    size_t   size;
    size_t   cap;
    size_t   max_bytes;
    int      overflow;
} UnrarMemBuf;

static int CALLBACK unrar_mem_cb(UINT msg, LPARAM user, LPARAM p1, LPARAM p2)
{
    UnrarMemBuf *mb = (UnrarMemBuf *)user;
    if (msg == UNRAR_UCM_PROCESSDATA) {
        size_t chunk = (size_t)p2;
        if (chunk == 0) return 1;
        if (!mb || mb->size + chunk > mb->max_bytes) {
            if (mb) mb->overflow = 1;
            return -1;
        }
        if (mb->size + chunk > mb->cap) {
            size_t new_cap = mb->cap ? mb->cap * 2 : 65536;
            while (new_cap < mb->size + chunk)
                new_cap *= 2;
            if (new_cap > mb->max_bytes)
                new_cap = mb->max_bytes;
            uint8_t *nb = (uint8_t *)realloc(mb->buf, new_cap);
            if (!nb)
                return -1;
            mb->buf = nb;
            mb->cap = new_cap;
        }
        memcpy(mb->buf + mb->size, (const void *)p1, chunk);
        mb->size += chunk;
        return 1;
    }
    if (msg == UNRAR_UCM_NEEDPASS || msg == UNRAR_UCM_NEEDPASSW ||
        msg == UNRAR_UCM_CHANGEVOL || msg == UNRAR_UCM_CHANGEVOLW ||
        msg == UNRAR_UCM_LARGEDICT) {
        return -1; /* Never prompt or block */
    }
    return 1;
}

static int file_starts_with_rar(const wchar_t *path)
{
    HANDLE h;
    uint8_t hdr[8];
    DWORD got = 0;
    if (!path || !path[0]) return 0;
    h = CreateFileW(
        path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    ReadFile(h, hdr, sizeof(hdr), &got, NULL);
    CloseHandle(h);
    if (got >= 7 && memcmp(hdr, "Rar!\x1a\x07\x00", 7) == 0)
        return 1;
    if (got >= 8 && memcmp(hdr, "Rar!\x1a\x07\x01\x00", 8) == 0)
        return 1;
    return 0;
}

/* Returns SPI_ALL_RIGHT if decoded, or -999 to indicate "UnRAR not applicable, try 7z.dll" */
static int try_unrar_fast_first_image(
    const IfCoverInput *in,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    UnrarOpenDataEx od;
    UnrarHeaderDataEx *hd = NULL;
    UnrarMemBuf mb;
    HANDLE hArc = NULL;
    int tries = 0;
    int ret = SPI_NOT_SUPPORT;

    if (!in || in->is_memory || in->offset != 0 || !in->path)
        return -999;
    if (!file_starts_with_rar(in->path))
        return -999;
    if (!unrar_ensure_loaded())
        return -999;

    memset(&od, 0, sizeof(od));
    memset(&mb, 0, sizeof(mb));
    mb.max_bytes = 64ULL * 1024ULL * 1024ULL;

    od.ArcNameW = (wchar_t *)in->path;
    od.OpenMode = UNRAR_OM_EXTRACT;
    od.Callback = unrar_mem_cb;
    od.UserData = (LPARAM)&mb;

    hArc = g_rar_open(&od);
    if (!hArc || od.OpenResult != 0) {
        if (hArc) g_rar_close(hArc);
        /* Encrypted headers or bad RAR: fail fast without rescanning in 7z.dll */
        return SPI_NOT_SUPPORT;
    }

    hd = (UnrarHeaderDataEx *)calloc(1, sizeof(UnrarHeaderDataEx));
    if (!hd) {
        g_rar_close(hArc);
        return SPI_NO_MEMORY;
    }

    while (g_rar_read_hdr(hArc, hd) == 0 && tries < 5) {
        int is_dir = (hd->Flags & UNRAR_RHDF_DIRECTORY) != 0;
        int is_enc = (hd->Flags & UNRAR_RHDF_ENCRYPTED) != 0;
        const wchar_t *fname = hd->FileNameW;

        if (!is_dir && !is_enc && fname[0] &&
            !is_junk_archive_path(fname) && is_image_ext_w(fname)) {
            tries++;
            mb.size = 0;
            mb.overflow = 0;
            if (g_rar_process(hArc, UNRAR_TEST, NULL, NULL) == 0 &&
                !mb.overflow && mb.buf && mb.size > 0) {
                int dret;
                if (want_info_only)
                    dret = ifcover_decode_image_info(mb.buf, mb.size, fname, lpInfo);
                else
                    dret = ifcover_decode_image_dib(mb.buf, mb.size, max_size, fname, pHBInfo, pHBm);

                if (dret == SPI_ALL_RIGHT) {
                    cover_cache_store(in, mb.buf, mb.size, fname);
                    ret = SPI_ALL_RIGHT;
                    break;
                }
            }
        } else {
            if (g_rar_process(hArc, UNRAR_SKIP, NULL, NULL) != 0)
                break;
        }
    }

    free(mb.buf);
    free(hd);
    g_rar_close(hArc);
    return ret;
}

/* -------------------------------------------------------------------------
 * Shared candidate selection & decoding (used by native ZIP and 7z.dll)
 * ------------------------------------------------------------------------- */

static int select_and_decode_cover(
    const IfCoverInput *in,
    const IfCoverConfig *cfg,
    int want_info_only,
    int max_size,
    int is_epub,
    ArcExtractFn extract_fn,
    void *extract_ctx,
    const ArcItem *all_items,
    size_t all_count,
    ArcItem *img_items,
    size_t img_count,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm,
    int *out_any_extract_failed)
{
    uint32_t candidates[6];
    const wchar_t *cand_paths[6];
    int num_candidates = 0;
    int ret = SPI_NOT_SUPPORT;
    int c;

    if (out_any_extract_failed)
        *out_any_extract_failed = 0;

    if (img_count == 0)
        return SPI_NOT_SUPPORT;

    if (cfg->sort_order == IFCOVER_SORT_NATURAL)
        qsort(img_items, img_count, sizeof(ArcItem), cmp_arc_item_natural);
    else if (cfg->sort_order == IFCOVER_SORT_NAME)
        qsort(img_items, img_count, sizeof(ArcItem), cmp_arc_item_name);
    /* IFCOVER_SORT_ARCHIVE keeps archive storage order */

    memset(cand_paths, 0, sizeof(cand_paths));

    if (is_epub) {
        uint32_t epub_idx = 0;
        if (find_epub_cover_index(extract_fn, extract_ctx, all_items, all_count, &epub_idx)) {
            size_t a;
            candidates[num_candidates] = epub_idx;
            for (a = 0; a < all_count; a++) {
                if (all_items[a].index == epub_idx) {
                    cand_paths[num_candidates] = all_items[a].path;
                    break;
                }
            }
            num_candidates++;
        }
    }

    if (is_epub || cfg->prefer_cover_name) {
        size_t k;
        for (k = 0; k < img_count && num_candidates < 3; k++) {
            if (has_cover_word_in_basename(img_items[k].path)) {
                int dup = 0;
                for (c = 0; c < num_candidates; c++)
                    if (candidates[c] == img_items[k].index) dup = 1;
                if (!dup) {
                    candidates[num_candidates] = img_items[k].index;
                    cand_paths[num_candidates] = img_items[k].path;
                    num_candidates++;
                }
            }
        }
    }

    {
        size_t k;
        for (k = 0; k < img_count && num_candidates < 5; k++) {
            int dup = 0;
            for (c = 0; c < num_candidates; c++)
                if (candidates[c] == img_items[k].index) dup = 1;
            if (!dup) {
                candidates[num_candidates] = img_items[k].index;
                cand_paths[num_candidates] = img_items[k].path;
                num_candidates++;
            }
        }
    }

    for (c = 0; c < num_candidates; c++) {
        uint8_t *img_buf = NULL;
        size_t img_size = 0;
        if (!extract_fn(extract_ctx, candidates[c], 64ULL * 1024ULL * 1024ULL, &img_buf, &img_size)) {
            if (out_any_extract_failed)
                *out_any_extract_failed = 1;
            continue;
        }

        if (want_info_only)
            ret = ifcover_decode_image_info(img_buf, img_size, cand_paths[c], lpInfo);
        else
            ret = ifcover_decode_image_dib(img_buf, img_size, max_size, cand_paths[c], pHBInfo, pHBm);

        if (ret == SPI_ALL_RIGHT)
            cover_cache_store(in, img_buf, img_size, cand_paths[c]);

        free(img_buf);
        if (ret == SPI_ALL_RIGHT)
            break;
    }

    return ret;
}

/* Native ZIP fast path (bypasses 7z.dll for Store/Deflate ZIP, CBZ, EPUB, Office).
 * Returns -999 to signal fallback to 7z.dll. */
static int try_native_zip_archive(
    const IfCoverInput *in,
    const IfCoverConfig *cfg,
    int want_info_only,
    int max_size,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    ZipArchive *z = NULL;
    size_t num_entries, i;
    ArcItem *all_items = NULL;
    size_t all_count = 0;
    ArcItem *img_items = NULL;
    size_t img_count = 0;
    int is_epub = 0;
    int is_office = 0;
    int any_extract_failed = 0;
    int ret = -999;

    z = ifcover_zip_open(in);
    if (!z)
        return -999;

    num_entries = ifcover_zip_num_entries(z);
    if (num_entries == 0) {
        ifcover_zip_close(z);
        return -999;
    }

    all_items = (ArcItem *)calloc(num_entries, sizeof(ArcItem));
    img_items = (ArcItem *)calloc(num_entries, sizeof(ArcItem));
    if (!all_items || !img_items) {
        free(all_items);
        free(img_items);
        ifcover_zip_close(z);
        return SPI_NO_MEMORY;
    }

    if (!in->is_memory && in->path) {
        const wchar_t *ext = get_ext_w(in->path);
        if (ext && _wcsicmp(ext, L"epub") == 0)
            is_epub = 1;
        else if (is_office_ext_w(in->path))
            is_office = 1;
    }

    for (i = 0; i < num_entries; i++) {
        const ZipEntry *e = ifcover_zip_get_entry(z, i);
        int junk, img;
        if (!e || e->is_dir || e->is_encrypted || !e->path || !e->path[0])
            continue;

        if (!is_epub && !is_office && paths_equal_norm(e->path, L"META-INF/container.xml"))
            is_epub = 1;

        junk = is_junk_archive_path(e->path);
        img = is_office ? (!junk && is_office_thumb_path_w(e->path))
                        : (!junk && is_image_ext_w(e->path));

        all_items[all_count].index = (uint32_t)i;
        all_items[all_count].path = e->path; /* Borrowed from ZipArchive */
        all_items[all_count].size = e->uncomp_size;
        all_items[all_count].is_image = img;
        all_count++;

        if (img) {
            img_items[img_count].index = (uint32_t)i;
            img_items[img_count].path = e->path; /* Borrowed from ZipArchive */
            img_items[img_count].size = e->uncomp_size;
            img_items[img_count].is_image = 1;
            img_count++;
        }
    }

    if (img_count == 0) {
        ret = SPI_NOT_SUPPORT;
    } else {
        ret = select_and_decode_cover(
            in, cfg, want_info_only, max_size, is_epub,
            zip_extract_adapter, z,
            all_items, all_count, img_items, img_count,
            lpInfo, pHBInfo, pHBm, &any_extract_failed);
        if (ret != SPI_ALL_RIGHT && any_extract_failed) {
            /* May be an unsupported ZIP compression method (e.g. Deflate64/LZMA) -> fall back to 7z.dll */
            ret = -999;
        }
    }

    free(all_items);
    free(img_items);
    ifcover_zip_close(z);
    return ret;
}

/* -------------------------------------------------------------------------
 * Shared archive processing (info or render)
 * ------------------------------------------------------------------------- */

static int process_archive(
    const IfCoverInput *in,
    int want_info_only,
    int is_preview,
    PictureInfo *lpInfo,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    IfCoverConfig cfg;
    InStreamObj *stream = NULL;
    Z7InArchive *arc = NULL;
    uint32_t num_items = 0, i;
    ArcItem *all_items = NULL;
    size_t all_count = 0;
    ArcItem *img_items = NULL;
    size_t img_count = 0;
    int is_epub = 0;
    int is_office = 0;
    int fast_first_scan = 0;
    int ret = SPI_NOT_SUPPORT;
    int max_size = 0;

    ifcover_get_config(&cfg);
    if (!want_info_only && is_preview)
        max_size = cfg.max_preview_size;

    /* 1. Check LRU cover cache first */
    {
        uint8_t *cached_buf = NULL;
        size_t cached_size = 0;
        wchar_t *cached_hint = NULL;
        if (cover_cache_lookup(in, &cached_buf, &cached_size, &cached_hint)) {
            if (want_info_only)
                ret = ifcover_decode_image_info(cached_buf, cached_size, cached_hint, lpInfo);
            else
                ret = ifcover_decode_image_dib(cached_buf, cached_size, max_size, cached_hint, pHBInfo, pHBm);
            free(cached_buf);
            free(cached_hint);
            if (ret == SPI_ALL_RIGHT)
                return SPI_ALL_RIGHT;
        }
    }

    /* 2. Fast path for ZIP / CBZ / EPUB / Office via built-in ZIP reader (no 7z.dll) */
    {
        int zret = try_native_zip_archive(in, &cfg, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
        if (zret != -999)
            return zret;
    }

    /* 3. Fast path for RAR/CBR via UnRAR64.dll / UnRAR.dll */
    if (cfg.rar_fast_first_image) {
        int rret = try_unrar_fast_first_image(in, want_info_only, max_size, lpInfo, pHBInfo, pHBm);
        if (rret != -999)
            return rret;
    }

    if (!z7_ensure_loaded())
        return SPI_NOT_SUPPORT;

    stream = in_stream_create(in);
    if (!stream)
        return SPI_FILE_READ_ERROR;

    arc = open_archive_auto(in, stream);
    if (!arc) {
        InStream_Release(stream);
        return SPI_NOT_SUPPORT;
    }

    if (FAILED(arc->lpVtbl->GetNumberOfItems(arc, &num_items)) || num_items == 0)
        goto cleanup;

    /* Guard against absurd item counts */
    if (num_items > 200000)
        num_items = 200000;

    all_items = (ArcItem *)calloc(num_items, sizeof(ArcItem));
    img_items = (ArcItem *)calloc(num_items, sizeof(ArcItem));
    if (!all_items || !img_items) {
        ret = SPI_NO_MEMORY;
        goto cleanup;
    }

    if (!in->is_memory && in->path) {
        const wchar_t *ext = get_ext_w(in->path);
        if (ext && _wcsicmp(ext, L"epub") == 0)
            is_epub = 1;
        else if (is_office_ext_w(in->path))
            is_office = 1;
    }

    fast_first_scan = (!is_epub && !is_office &&
                       !cfg.prefer_cover_name &&
                       cfg.sort_order == IFCOVER_SORT_ARCHIVE);

    for (i = 0; i < num_items; i++) {
        PROPVARIANT pv;
        int is_dir = 0;
        int is_enc = 0;
        uint64_t fsize = 0;
        wchar_t *path_copy = NULL;

        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, Z7_KPID_IsDir, &pv)) &&
            pv.vt == VT_BOOL && pv.boolVal == VARIANT_TRUE) {
            is_dir = 1;
        }
        PropVariantClear(&pv);
        if (is_dir) continue;

        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, Z7_KPID_Encrypted, &pv)) &&
            pv.vt == VT_BOOL && pv.boolVal == VARIANT_TRUE) {
            is_enc = 1;
        }
        PropVariantClear(&pv);
        if (is_enc) continue;

        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, Z7_KPID_Size, &pv))) {
            if (pv.vt == VT_UI8) fsize = pv.uhVal.QuadPart;
            else if (pv.vt == VT_UI4) fsize = pv.ulVal;
            else if (pv.vt == VT_I8 && pv.hVal.QuadPart > 0) fsize = (uint64_t)pv.hVal.QuadPart;
        }
        PropVariantClear(&pv);

        PropVariantInit(&pv);
        if (SUCCEEDED(arc->lpVtbl->GetProperty(arc, i, Z7_KPID_Path, &pv)) &&
            pv.vt == VT_BSTR && pv.bstrVal && pv.bstrVal[0]) {
            path_copy = _wcsdup(pv.bstrVal);
        }
        PropVariantClear(&pv);
        if (!path_copy) continue;

        if (!is_epub && !is_office && paths_equal_norm(path_copy, L"META-INF/container.xml")) {
            is_epub = 1;
            fast_first_scan = 0;
        }

        {
            int junk = is_junk_archive_path(path_copy);
            int img = is_office ? (!junk && is_office_thumb_path_w(path_copy))
                                : (!junk && is_image_ext_w(path_copy));

            all_items[all_count].index = i;
            all_items[all_count].path = path_copy;
            all_items[all_count].size = fsize;
            all_items[all_count].is_image = img;
            all_count++;

            if (img) {
                img_items[img_count].index = i;
                img_items[img_count].path = path_copy; /* Borrowed from all_items */
                img_items[img_count].size = fsize;
                img_items[img_count].is_image = 1;
                img_count++;
                if (fast_first_scan && img_count >= 1)
                    break;
            }
        }
    }

    if (img_count == 0) {
        ret = SPI_NOT_SUPPORT;
        goto cleanup;
    }

    ret = select_and_decode_cover(
        in, &cfg, want_info_only, max_size, is_epub,
        z7_extract_adapter, arc,
        all_items, all_count, img_items, img_count,
        lpInfo, pHBInfo, pHBm, NULL);

cleanup:
    if (all_items) {
        size_t k;
        for (k = 0; k < all_count; k++)
            free(all_items[k].path);
        free(all_items);
    }
    free(img_items);
    if (arc) {
        arc->lpVtbl->Close(arc);
        arc->lpVtbl->Release(arc);
    }
    if (stream)
        InStream_Release(stream);

    return ret;
}

int ifcover_archive_get_info(const IfCoverInput *in, PictureInfo *lpInfo)
{
    return process_archive(in, 1, 0, lpInfo, NULL, NULL);
}

int ifcover_archive_render(
    const IfCoverInput *in,
    int is_preview,
    HLOCAL *pHBInfo,
    HLOCAL *pHBm)
{
    return process_archive(in, 0, is_preview, NULL, pHBInfo, pHBm);
}
