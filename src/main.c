/*
 * DiskPack - distributes files over as few media as possible.
 * Plain WinAPI, no CRT; Windows 95 and later.
 *
 * Text is UTF-16 internally. Windows NT/2000/XP/... uses the "W" functions
 * (resolved at run time), Windows 95/98/Me uses the "A" functions.
 */
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include "pack.h"
#include "resource.h"

#ifndef BIF_NEWDIALOGSTYLE
#define BIF_NEWDIALOGSTYLE 0x0040
#endif

#define MAXP        32768
#define COPYBUF     65536
#define OPT_TIME_MS 10000

#define WMA_STATUS  (WM_APP + 1)
#define WMA_ASK     (WM_APP + 2)
#define WMA_DONE    (WM_APP + 3)

/* ------------------------------------------------------------------ */
/* No CRT: the compiler may emit memset/memcpy calls on its own        */
/* ------------------------------------------------------------------ */
#ifdef NOCRT
void __stosb(unsigned char *, unsigned char, size_t);
void __movsb(unsigned char *, const unsigned char *, size_t);
#pragma intrinsic(__stosb, __movsb)
#pragma function(memset, memcpy)
void *__cdecl memset(void *d, int c, size_t n) { __stosb((unsigned char *)d, (unsigned char)c, n); return d; }
void *__cdecl memcpy(void *d, const void *s, size_t n) { __movsb((unsigned char *)d, (const unsigned char *)s, n); return d; }
#endif

void *mem_alloc(DWORD count, DWORD size)
{
    if (size && count > 0x7FFFFFFF / size) return NULL;
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * size);
}
void mem_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }

/* ------------------------------------------------------------------ */
/* "W" functions - NT line only                                        */
/* ------------------------------------------------------------------ */
#define WLIST \
 X(k, HANDLE, FindFirstFileW, (LPCWSTR, WIN32_FIND_DATAW *)) \
 X(k, BOOL, FindNextFileW, (HANDLE, WIN32_FIND_DATAW *)) \
 X(k, HANDLE, CreateFileW, (LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE)) \
 X(k, BOOL, CreateDirectoryW, (LPCWSTR, LPSECURITY_ATTRIBUTES)) \
 X(k, BOOL, DeleteFileW, (LPCWSTR)) \
 X(k, DWORD, GetFileAttributesW, (LPCWSTR)) \
 X(k, BOOL, SetFileAttributesW, (LPCWSTR, DWORD)) \
 X(k, DWORD, GetFullPathNameW, (LPCWSTR, DWORD, LPWSTR, LPWSTR *)) \
 X(k, int, lstrcmpiW, (LPCWSTR, LPCWSTR)) \
 X(u, INT_PTR, DialogBoxParamW, (HINSTANCE, LPCWSTR, HWND, DLGPROC, LPARAM)) \
 X(u, BOOL, SetDlgItemTextW, (HWND, int, LPCWSTR)) \
 X(u, UINT, GetDlgItemTextW, (HWND, int, LPWSTR, int)) \
 X(u, LRESULT, SendDlgItemMessageW, (HWND, int, UINT, WPARAM, LPARAM)) \
 X(u, int, MessageBoxW, (HWND, LPCWSTR, LPCWSTR, UINT)) \
 X(s, LPITEMIDLIST, SHBrowseForFolderW, (BROWSEINFOW *)) \
 X(s, BOOL, SHGetPathFromIDListW, (LPCITEMIDLIST, LPWSTR)) \
 X(s, HINSTANCE, ShellExecuteW, (HWND, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, INT))

#define X(lib, ret, name, args) static ret (WINAPI *p##name) args;
WLIST
#undef X

typedef BOOL (WINAPI *PFN_FREEEX)(void *, ULARGE_INTEGER *, ULARGE_INTEGER *, ULARGE_INTEGER *);
static PFN_FREEEX pFreeEx;          /* missing in the first Windows 95 release */

static BOOL g_nt;
static HINSTANCE g_inst;

static void load_api(BOOL forceAnsi)
{
    HMODULE k = GetModuleHandleA("kernel32.dll");
    HMODULE u = GetModuleHandleA("user32.dll");
    HMODULE s = GetModuleHandleA("shell32.dll");
    g_nt = !forceAnsi && GetVersion() < 0x80000000;
    if (g_nt) {
#define X(lib, ret, name, args) \
        *(FARPROC *)&p##name = GetProcAddress(lib, #name); \
        if (!p##name) g_nt = FALSE;
        WLIST
#undef X
    }
    pFreeEx = (PFN_FREEEX)GetProcAddress(k, g_nt ? "GetDiskFreeSpaceExW" : "GetDiskFreeSpaceExA");
}

/* ------------------------------------------------------------------ */
/* Strings                                                             */
/* ------------------------------------------------------------------ */
static DWORD wlen(const WCHAR *s) { DWORD n = 0; while (s[n]) n++; return n; }
static void wcpy(WCHAR *d, const WCHAR *s) { while ((*d++ = *s++) != 0) ; }

static char *a_dup(const WCHAR *w)
{
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, NULL, 0, NULL, NULL);
    char *a = (char *)mem_alloc(n + 1, 1);
    if (a) WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL);
    return a;
}

static int w_cmpi(const WCHAR *a, const WCHAR *b)
{
    char x[600], y[600];
    if (g_nt) return plstrcmpiW(a, b);
    x[0] = y[0] = 0;
    WideCharToMultiByte(CP_ACP, 0, a, -1, x, sizeof x, NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, b, -1, y, sizeof y, NULL, NULL);
    return lstrcmpiA(x, y);
}

/* growing text buffer */
typedef struct { WCHAR *p; DWORD n, cap; BOOL fail; } SB;

static void sb_chars(SB *b, const WCHAR *s, DWORD len)
{
    DWORD i;
    if (b->fail) return;
    if (b->n + len + 1 > b->cap) {
        DWORD nc = (b->n + len + 1) * 2 + 256;
        WCHAR *np = (WCHAR *)mem_alloc(nc, sizeof(WCHAR));
        if (!np) { b->fail = TRUE; return; }
        for (i = 0; i < b->n; i++) np[i] = b->p[i];
        mem_free(b->p);
        b->p = np;
        b->cap = nc;
    }
    for (i = 0; i < len; i++) b->p[b->n++] = s[i];
    b->p[b->n] = 0;
}
static void sb_s(SB *b, const WCHAR *s) { sb_chars(b, s, wlen(s)); }

/* number with thousands separators, space-padded to width w */
static void sb_u(SB *b, U64 v, DWORD w)
{
    WCHAR t[40];
    DWORD i = 40, d = 0;
    do {
        if (d && d % 3 == 0) t[--i] = L',';
        t[--i] = (WCHAR)(L'0' + (DWORD)(v % 10));
        v /= 10;
        d++;
    } while (v);
    while (40 - i < w && i) t[--i] = L' ';
    sb_chars(b, t + i, 40 - i);
}
static void sb_plain(SB *b, DWORD v, DWORD width)
{
    WCHAR t[12];
    DWORD i = 12;
    do { t[--i] = (WCHAR)(L'0' + v % 10); v /= 10; } while (v);
    while (12 - i < width) t[--i] = L'0';
    sb_chars(b, t + i, 12 - i);
}
static void sb_pct(SB *b, U64 a, U64 of)
{
    DWORD p = of ? (DWORD)(a * 1000 / of) : 0;
    sb_u(b, p / 10, 0);
    sb_s(b, L".");
    sb_plain(b, p % 10, 0);
    sb_s(b, L"%");
}
static const WCHAR *sb_get(SB *b) { return b->p ? b->p : L""; }
static void sb_reset(SB *b) { b->n = 0; if (b->p) b->p[0] = 0; }
static void sb_free(SB *b) { mem_free(b->p); b->p = NULL; b->n = b->cap = 0; b->fail = FALSE; }

/* string storage, freed all at once */
typedef struct BLK { struct BLK *next; DWORD used, cap; } BLK;
static BLK *g_arena;

static WCHAR *ar_str(const WCHAR *s)
{
    DWORD n = wlen(s) + 1;
    WCHAR *r;
    if (!g_arena || g_arena->cap - g_arena->used < n) {
        DWORD cap = n > 16000 ? n : 16000;
        BLK *k = (BLK *)mem_alloc(sizeof(BLK) + cap * sizeof(WCHAR), 1);
        if (!k) return NULL;
        k->cap = cap;
        k->next = g_arena;
        g_arena = k;
    }
    r = (WCHAR *)(g_arena + 1) + g_arena->used;
    g_arena->used += n;
    wcpy(r, s);
    return r;
}
static void ar_free(void)
{
    while (g_arena) { BLK *n = g_arena->next; mem_free(g_arena); g_arena = n; }
}

/* ------------------------------------------------------------------ */
/* File system - common layer for both Windows lines                   */
/* ------------------------------------------------------------------ */

/* path as the OS wants it: ANSI, or UTF-16 with the \\?\ prefix */
static void *os_path(const WCHAR *p)
{
    WCHAR *r;
    if (!g_nt) return a_dup(p);
    r = (WCHAR *)mem_alloc(wlen(p) + 10, sizeof(WCHAR));
    if (!r) return NULL;
    if (p[0] == L'\\' && p[1] == L'\\') {
        if (p[2] == L'?' || p[2] == L'.') wcpy(r, p);
        else { wcpy(r, L"\\\\?\\UNC\\"); wcpy(r + 8, p + 2); }
    } else { wcpy(r, L"\\\\?\\"); wcpy(r + 4, p); }
    return r;
}

static HANDLE f_open(const WCHAR *path, BOOL write)
{
    void *p = os_path(path);
    DWORD acc = write ? GENERIC_WRITE : GENERIC_READ;
    DWORD shr = write ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE;
    DWORD how = write ? CREATE_NEW : OPEN_EXISTING;     /* never overwrite */
    DWORD err;
    HANDLE h;
    if (!p) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return INVALID_HANDLE_VALUE; }
    h = g_nt ? pCreateFileW((WCHAR *)p, acc, shr, NULL, how, FILE_FLAG_SEQUENTIAL_SCAN, NULL)
             : CreateFileA((char *)p, acc, shr, NULL, how, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    err = GetLastError();
    mem_free(p);
    SetLastError(err);
    return h;
}
static BOOL f_mkdir(const WCHAR *path)
{
    void *p = os_path(path);
    BOOL r = p && (g_nt ? pCreateDirectoryW((WCHAR *)p, NULL) : CreateDirectoryA((char *)p, NULL));
    mem_free(p);
    return r;
}
static void f_delete(const WCHAR *path)
{
    void *p = os_path(path);
    if (p) { if (g_nt) pDeleteFileW((WCHAR *)p); else DeleteFileA((char *)p); }
    mem_free(p);
}
static DWORD f_attr(const WCHAR *path)
{
    void *p = os_path(path);
    DWORD r = 0xFFFFFFFF;
    if (p) r = g_nt ? pGetFileAttributesW((WCHAR *)p) : GetFileAttributesA((char *)p);
    mem_free(p);
    return r;
}
static void f_setattr(const WCHAR *path, DWORD a)
{
    void *p = os_path(path);
    if (p) { if (g_nt) pSetFileAttributesW((WCHAR *)p, a); else SetFileAttributesA((char *)p, a); }
    mem_free(p);
}
static BOOL is_dir(const WCHAR *path)
{
    DWORD a = f_attr(path);
    return a != 0xFFFFFFFF && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* full path without trailing backslash (except "C:\") */
static BOOL f_full(const WCHAR *in, WCHAR *out)
{
    DWORD n;
    if (g_nt) {
        WCHAR *fp;
        n = pGetFullPathNameW(in, MAXP - 300, out, &fp);
        if (n == 0 || n >= MAXP - 300) return FALSE;
    } else {
        char a[MAX_PATH + 1], *fp, *src = a_dup(in);
        n = src ? GetFullPathNameA(src, MAX_PATH, a, &fp) : 0;
        mem_free(src);
        if (n == 0 || n >= MAX_PATH) return FALSE;
        MultiByteToWideChar(CP_ACP, 0, a, -1, out, MAXP);
    }
    n = wlen(out);
    while (n > 3 && out[n - 1] == L'\\') out[--n] = 0;
    return TRUE;
}

static BOOL join(WCHAR *out, const WCHAR *a, const WCHAR *b)
{
    DWORD n = wlen(a), m = wlen(b);
    if (n + m + 2 > MAXP) return FALSE;
    if (out != a) wcpy(out, a);
    if (m == 0) return TRUE;
    if (n && out[n - 1] != L'\\') out[n++] = L'\\';
    wcpy(out + n, b);
    return TRUE;
}

static BOOL mkdir_all(WCHAR *path)
{
    DWORD i;
    for (i = 3; path[i]; i++)
        if (path[i] == L'\\') {
            path[i] = 0;
            if (!is_dir(path)) f_mkdir(path);
            path[i] = L'\\';
        }
    if (!is_dir(path)) f_mkdir(path);
    return is_dir(path);
}

/* FALSE if it cannot be determined */
static BOOL free_space(const WCHAR *dir, U64 *out)
{
    ULARGE_INTEGER av, tot, fr;
    if (pFreeEx) {
        void *p = g_nt ? (void *)ar_str(dir) : (void *)a_dup(dir);
        BOOL ok = p && pFreeEx(p, &av, &tot, &fr);
        if (!g_nt) mem_free(p);
        if (ok) { *out = av.QuadPart; return TRUE; }
    }
    if (dir[1] == L':') {
        char root[4];
        DWORD spc, bps, nf, nt;
        root[0] = (char)dir[0]; root[1] = ':'; root[2] = '\\'; root[3] = 0;
        if (GetDiskFreeSpaceA(root, &spc, &bps, &nf, &nt)) {
            *out = (U64)spc * bps * nf;
            return TRUE;
        }
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* Media                                                               */
/* ------------------------------------------------------------------ */
typedef struct {
    const WCHAR *name;
    U64   bytes;     /* data space after formatting */
    DWORD cluster;
    DWORD entries;   /* root directory entries (0 = no limit) */
    DWORD perFile;   /* extra clusters per file */
} MEDIUM;

#define OPT_RESERVE 2097152     /* ISO 9660/Joliet/UDF structures */
#define OPTICAL(sectors) ((U64)(sectors) * 2048 - OPT_RESERVE), 2048, 0, 1

static const MEDIUM MEDIA[] = {
    { L"5.25\" floppy  360 KB (DD)",        362496, 1024, 112, 0 },
    { L"5.25\" floppy  1.2 MB (HD)",       1213952,  512, 224, 0 },
    { L"3.5\" floppy  720 KB (DD)",         730112, 1024, 112, 0 },
    { L"3.5\" floppy  1.44 MB (HD)",       1457664,  512, 224, 0 },
    { L"3.5\" floppy  2.88 MB (ED)",       2931712, 1024, 240, 0 },
    { L"Iomega ZIP 100 MB",                 100431872, 2048, 512, 0 },
    { L"Iomega ZIP 250 MB",                 250000000, 4096, 512, 0 },
    { L"CD 650 MB (74 min)",          OPTICAL(333000) },
    { L"CD 700 MB (80 min)",          OPTICAL(360000) },
    { L"DVD 4.7 GB (single layer)", OPTICAL(2295104) },
    { L"DVD 8.5 GB (dual layer)",   OPTICAL(4171712) },
    { L"Blu-ray 25 GB",               OPTICAL(12219392) },
    { L"Blu-ray 50 GB",               OPTICAL(24438784) },
    { L"Custom size...",                 0, 0, 0, 0 }
};
#define NMEDIA (sizeof MEDIA / sizeof MEDIA[0])
#define CUSTOM (NMEDIA - 1)
#define DEFAULT_MEDIUM 3

/* ------------------------------------------------------------------ */
/* Job state                                                           */
/* ------------------------------------------------------------------ */
#define ST_OK      0
#define ST_TOOBIG  1    /* does not fit on a single medium */
#define ST_FAILED  2    /* copy error, ignored by the user */

typedef struct {
    WCHAR *rel;         /* path relative to the source folder */
    WCHAR *name;        /* name (points into rel) */
    WCHAR *newName;     /* name after renaming, or NULL */
    U64    size;
    DWORD  cost, ents, disk, grp;
    DWORD  attr;
    BYTE   state, dup, changed;
} ITEM;

typedef struct DIRQ { struct DIRQ *next; WCHAR *rel; } DIRQ;

static struct {
    WCHAR  src[MAXP], dst[MAXP];
    MEDIUM med;
    WCHAR  medName[80];
    BOOL   recurse, report;
} J;

static HWND g_dlg;
static volatile LONG g_cancel;
static BOOL g_running, g_dstAuto = TRUE, g_setting;

static ITEM *g_items;
static DWORD g_n, g_cap;
static SB g_warn;                   /* skipped folders */
static DWORD g_warnN;
static WCHAR g_p1[MAXP], g_p2[MAXP], g_p3[MAXP];    /* worker thread only */
static BYTE g_buf[COPYBUF];
static DWORD g_lastTick;

/* ------------------------------------------------------------------ */
/* Window helpers                                                      */
/* ------------------------------------------------------------------ */
static void ui_set(HWND h, int id, const WCHAR *s)
{
    if (g_nt) pSetDlgItemTextW(h, id, s);
    else { char *a = a_dup(s); if (a) SetDlgItemTextA(h, id, a); mem_free(a); }
}
static void ui_get(HWND h, int id, WCHAR *out, DWORD cap)
{
    out[0] = 0;
    if (g_nt) pGetDlgItemTextW(h, id, out, cap);
    else {
        char a[1024];
        a[0] = 0;
        GetDlgItemTextA(h, id, a, sizeof a);
        MultiByteToWideChar(CP_ACP, 0, a, -1, out, cap);
    }
}
static void ui_combo(HWND h, int id, const WCHAR *s)
{
    if (g_nt) pSendDlgItemMessageW(h, id, CB_ADDSTRING, 0, (LPARAM)s);
    else { char *a = a_dup(s); if (a) SendDlgItemMessageA(h, id, CB_ADDSTRING, 0, (LPARAM)a); mem_free(a); }
}
static int ui_msg(HWND h, const WCHAR *s, UINT flags)
{
    int r = 0;
    char *a;
    if (g_nt) return pMessageBoxW(h, s, L"DiskPack", flags);
    a = a_dup(s);
    if (a) r = MessageBoxA(h, a, "DiskPack", flags);
    mem_free(a);
    return r;
}

/* called from the worker; the window handles them in its own thread */
typedef struct { const WCHAR *text; UINT flags; int result; } ASK;

static int ask(const WCHAR *s, UINT flags)
{
    ASK a;
    a.text = s; a.flags = flags; a.result = 0;
    SendMessageA(g_dlg, WMA_ASK, 0, (LPARAM)&a);
    return a.result;
}
static void status(const WCHAR *s, DWORD permille)
{
    SendMessageA(g_dlg, WMA_STATUS, permille, (LPARAM)s);
}
static BOOL due(void)
{
    DWORD t = GetTickCount();
    if (t - g_lastTick < 120) return FALSE;
    g_lastTick = t;
    return TRUE;
}
static void err_text(SB *b, DWORD e)
{
    sb_s(b, L"System error ");
    sb_plain(b, e, 0);
    if (e == ERROR_ACCESS_DENIED) sb_s(b, L" (access denied)");
    else if (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION) sb_s(b, L" (the file is in use by another program)");
    else if (e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL) sb_s(b, L" (disk full)");
    else if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) sb_s(b, L" (file not found)");
}

/* ------------------------------------------------------------------ */
/* Scanning                                                            */
/* ------------------------------------------------------------------ */

/*
 * Number of FAT directory entries a name takes. Only UPPERCASE 8.3 names count
 * as one; any other may need long-name entries (13 characters each).
 */
static DWORD dir_entries(const WCHAR *s, DWORD extra)
{
    static const char ok[] = "!#$%&'()-@^_`{}~";
    DWORD len = wlen(s), i, j, dot = len;
    BOOL s83 = extra == 0;
    for (i = 0; i < len && s83; i++) {
        WCHAR c = s[i];
        if (c == L'.') { if (dot != len || i == 0) s83 = FALSE; dot = i; continue; }
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) continue;
        for (j = 0; ok[j] && (WCHAR)ok[j] != c; j++) ;
        if (!ok[j]) s83 = FALSE;
    }
    if (s83 && dot <= 8 && (dot == len || (len - dot - 1 >= 1 && len - dot - 1 <= 3))) return 1;
    return 1 + (len + extra + 12) / 13;
}

static BOOL add_item(const WCHAR *rel, U64 size, DWORD attr)
{
    ITEM *it;
    DWORD i;
    if (g_n == g_cap) {
        DWORD nc = g_cap ? g_cap * 2 : 1024;
        ITEM *p = (ITEM *)mem_alloc(nc, sizeof(ITEM));
        if (!p) return FALSE;
        if (g_n) CopyMemory(p, g_items, g_n * sizeof(ITEM));
        mem_free(g_items);
        g_items = p;
        g_cap = nc;
    }
    it = &g_items[g_n];
    it->rel = ar_str(rel);
    if (!it->rel) return FALSE;
    it->name = it->rel;
    for (i = 0; it->rel[i]; i++) if (it->rel[i] == L'\\') it->name = it->rel + i + 1;
    it->size = size;
    it->attr = attr;
    g_n++;
    return TRUE;
}

static void warn_dir(const WCHAR *rel)
{
    sb_s(&g_warn, L"  ");
    sb_s(&g_warn, rel[0] ? rel : L"(root folder)");
    sb_s(&g_warn, L"\r\n");
    g_warnN++;
}

/* 0 - ok, 1 - cancelled, 2 - out of memory */
static int scan(void)
{
    DIRQ *q = (DIRQ *)mem_alloc(1, sizeof(DIRQ)), *tail = q, *nx;
    SB st = {0};
    int rc = 0;
    union { WIN32_FIND_DATAA a; WIN32_FIND_DATAW w; } fd;
    WCHAR nm[MAX_PATH + 1];

    if (!q) return 2;
    q->rel = ar_str(L"");
    if (!q->rel) rc = 2;
    while (q) {
        HANDLE h = INVALID_HANDLE_VALUE;
        void *p;
        if (rc == 0) {
            if (join(g_p1, J.src, q->rel) && join(g_p1, g_p1, L"*") && (p = os_path(g_p1)) != NULL) {
                h = g_nt ? pFindFirstFileW((WCHAR *)p, &fd.w) : FindFirstFileA((char *)p, &fd.a);
                mem_free(p);
            }
            /* an empty drive root does not even have "."; that is not an error */
            if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_NOT_FOUND) warn_dir(q->rel);
        }
        if (h != INVALID_HANDLE_VALUE) {
            BOOL more;
            do {
                DWORD at = g_nt ? fd.w.dwFileAttributes : fd.a.dwFileAttributes;
                if (g_nt) wcpy(nm, fd.w.cFileName);
                else MultiByteToWideChar(CP_ACP, 0, fd.a.cFileName, -1, nm, MAX_PATH + 1);

                if (g_cancel) { rc = 1; break; }
                if (nm[0] == L'.' && (nm[1] == 0 || (nm[1] == L'.' && nm[2] == 0))) goto next;
                if (!join(g_p2, q->rel, nm)) goto next;
                if (at & FILE_ATTRIBUTE_DIRECTORY) {
                    DWORD tag = g_nt ? fd.w.dwReserved0 : 0;
                    if (!J.recurse) goto next;
                    /* skip links and mount points - they could form loops */
                    if ((at & 0x400) && (tag == 0xA0000003 || tag == 0xA000000C)) { warn_dir(g_p2); goto next; }
                    if (!join(g_p1, J.src, g_p2)) goto next;
                    if (w_cmpi(g_p1, J.dst) == 0) goto next;    /* our own output */
                    nx = (DIRQ *)mem_alloc(1, sizeof(DIRQ));
                    if (!nx) { rc = 2; break; }
                    nx->rel = ar_str(g_p2);
                    tail->next = nx;
                    tail = nx;
                    if (!nx->rel) { rc = 2; break; }
                } else {
                    U64 sz = g_nt ? ((U64)fd.w.nFileSizeHigh << 32) | fd.w.nFileSizeLow
                                  : ((U64)fd.a.nFileSizeHigh << 32) | fd.a.nFileSizeLow;
                    if (!add_item(g_p2, sz, at)) { rc = 2; break; }
                }
                if (due()) {
                    sb_reset(&st);
                    sb_s(&st, L"Searching for files... found: ");
                    sb_u(&st, g_n, 0);
                    status(sb_get(&st), 0);
                }
next:
                more = g_nt ? pFindNextFileW(h, &fd.w) : FindNextFileA(h, &fd.a);
                if (!more && GetLastError() != ERROR_NO_MORE_FILES) warn_dir(q->rel);
            } while (more);
            FindClose(h);
        }
        nx = q->next;
        mem_free(q);
        q = nx;
    }
    sb_free(&st);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Index sorting (stable merge sort)                                   */
/* ------------------------------------------------------------------ */
typedef int (*CMP)(DWORD a, DWORD b);

static BOOL sort_idx(DWORD *a, DWORD n, CMP cmp)
{
    DWORD *t = (DWORD *)mem_alloc(n ? n : 1, sizeof(DWORD)), w, i;
    if (!t) return FALSE;
    for (w = 1; w < n; w *= 2) {
        for (i = 0; i < n; i += 2 * w) {
            DWORD l = i, m = i + w < n ? i + w : n, r = m, e = i + 2 * w < n ? i + 2 * w : n, o = i;
            while (l < m && r < e) t[o++] = cmp(a[r], a[l]) < 0 ? a[r++] : a[l++];
            while (l < m) t[o++] = a[l++];
            while (r < e) t[o++] = a[r++];
        }
        for (i = 0; i < n; i++) a[i] = t[i];
    }
    mem_free(t);
    return TRUE;
}
static int by_name(DWORD a, DWORD b) { return w_cmpi(g_items[a].name, g_items[b].name); }
static int by_cost(DWORD a, DWORD b)
{
    ITEM *x = &g_items[a], *y = &g_items[b];
    if (x->cost != y->cost) return x->cost > y->cost ? -1 : 1;
    if (x->ents != y->ents) return x->ents > y->ents ? -1 : 1;
    return 0;
}
static int by_disk(DWORD a, DWORD b)
{
    DWORD x = g_items[a].disk, y = g_items[b].disk;
    return x < y ? -1 : x > y;
}
static U64 *g_fill;
static int by_fill(DWORD a, DWORD b) { return g_fill[a] > g_fill[b] ? -1 : g_fill[a] < g_fill[b]; }

/* ------------------------------------------------------------------ */
/* Copying                                                             */
/* ------------------------------------------------------------------ */
static U64 g_done, g_total;
static DWORD g_curDisk, g_doneN, g_planN;

static void copy_status(void)
{
    SB s = {0};
    if (!due()) return;
    sb_s(&s, L"Copying: disk");
    sb_plain(&s, g_curDisk, 0);
    sb_s(&s, L", file ");
    sb_u(&s, g_doneN + 1, 0);
    sb_s(&s, L" of ");
    sb_u(&s, g_planN, 0);
    status(sb_get(&s), g_total ? (DWORD)(g_done * 1000 / g_total) : 0);
    sb_free(&s);
}

#define CP_OK     0
#define CP_ERR    1
#define CP_EXISTS 2
#define CP_CANCEL 3

static int copy_file(const WCHAR *from, const WCHAR *to, DWORD attr, U64 *copied, DWORD *err)
{
    HANDLE in, out;
    FILETIME c, a, w;
    BOOL times;
    DWORD got, put;
    int rc = CP_OK;

    *copied = 0;
    in = f_open(from, FALSE);
    if (in == INVALID_HANDLE_VALUE) { *err = GetLastError(); return CP_ERR; }
    out = f_open(to, TRUE);
    if (out == INVALID_HANDLE_VALUE) {
        *err = GetLastError();
        CloseHandle(in);
        return *err == ERROR_FILE_EXISTS || *err == ERROR_ALREADY_EXISTS ? CP_EXISTS : CP_ERR;
    }
    times = GetFileTime(in, &c, &a, &w);
    for (;;) {
        if (g_cancel) { rc = CP_CANCEL; break; }
        if (!ReadFile(in, g_buf, COPYBUF, &got, NULL)) { *err = GetLastError(); rc = CP_ERR; break; }
        if (!got) break;
        if (!WriteFile(out, g_buf, got, &put, NULL)) { *err = GetLastError(); rc = CP_ERR; break; }
        if (put != got) { *err = ERROR_DISK_FULL; rc = CP_ERR; break; }
        *copied += got;
        g_done += got;
        copy_status();
    }
    if (rc == CP_OK && times) SetFileTime(out, &c, &a, &w);
    CloseHandle(in);
    if (!CloseHandle(out) && rc == CP_OK) { *err = GetLastError(); rc = CP_ERR; }
    if (rc != CP_OK) {
        g_done -= *copied;
        f_delete(to);                       /* only a file we created ourselves */
    } else {
        attr &= FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE;
        f_setattr(to, attr ? attr : FILE_ATTRIBUTE_NORMAL);
    }
    return rc;
}

/* "name.txt" -> "name (2).txt" */
static WCHAR *numbered(const WCHAR *name, DWORD k)
{
    SB s = {0};
    WCHAR *r;
    DWORD len = wlen(name), dot = len, base;
    while (dot && name[dot - 1] != L'.') dot--;
    dot = dot > 1 ? dot - 1 : len;
    base = dot;
    if (len + 9 > 255 && base > 10) base -= 10;     /* name length limit */
    sb_chars(&s, name, base);
    sb_s(&s, L" (");
    sb_plain(&s, k, 0);
    sb_s(&s, L")");
    sb_s(&s, name + dot);
    r = s.fail ? NULL : ar_str(sb_get(&s));
    sb_free(&s);
    return r;
}

/* ------------------------------------------------------------------ */
/* Report                                                              */
/* ------------------------------------------------------------------ */
static void line(SB *b, WCHAR c)
{
    WCHAR t[78];
    DWORD i;
    for (i = 0; i < 76; i++) t[i] = c;
    t[76] = L'\r'; t[77] = L'\n';
    sb_chars(b, t, 78);
}

/* UTF-8 with BOM on NT, ANSI on 9x */
static BOOL write_text(const WCHAR *path, const WCHAR *text)
{
    UINT cp = g_nt ? CP_UTF8 : CP_ACP;
    int n = WideCharToMultiByte(cp, 0, text, -1, NULL, 0, NULL, NULL);
    char *a = n ? (char *)mem_alloc(n, 1) : NULL;
    HANDLE h;
    DWORD put;
    BOOL ok;
    if (!a) return FALSE;
    WideCharToMultiByte(cp, 0, text, -1, a, n, NULL, NULL);
    h = f_open(path, TRUE);
    ok = h != INVALID_HANDLE_VALUE;
    if (ok) {
        if (g_nt) ok = WriteFile(h, "\xEF\xBB\xBF", 3, &put, NULL) && put == 3;
        if (ok) ok = WriteFile(h, a, n - 1, &put, NULL) && put == (DWORD)(n - 1);
        CloseHandle(h);
    }
    mem_free(a);
    return ok;
}

static WCHAR *report(const DWORD *ord, DWORD disks, DWORD lb, DWORD cap)
{
    SB b = {0};
    SYSTEMTIME t;
    DWORD i, d, k, nOk = 0, nBig = 0, nFail = 0, nRen = 0, nChg = 0;
    U64 sum = 0;
    WCHAR *res = NULL;

    GetLocalTime(&t);
    line(&b, L'=');
    sb_s(&b, L"DiskPack - file placement report\r\n");
    line(&b, L'=');
    sb_s(&b, L"Date:              ");
    sb_plain(&b, t.wYear, 4); sb_s(&b, L"-"); sb_plain(&b, t.wMonth, 2); sb_s(&b, L"-"); sb_plain(&b, t.wDay, 2);
    sb_s(&b, L" "); sb_plain(&b, t.wHour, 2); sb_s(&b, L":"); sb_plain(&b, t.wMinute, 2);
    sb_s(&b, L"\r\nSource folder:     "); sb_s(&b, J.src);
    sb_s(&b, L"\r\nDestination:       "); sb_s(&b, J.dst);
    sb_s(&b, L"\r\nMedium:            "); sb_s(&b, J.medName);
    sb_s(&b, L"\r\nData space:        "); sb_u(&b, J.med.bytes, 0);
    sb_s(&b, L" B (allocation unit ");  sb_u(&b, J.med.cluster, 0);
    sb_s(&b, L" B)\r\n\r\n");

    for (d = 1, i = 0; d <= disks; d++) {
        U64 bytes = 0, cl = 0;
        DWORD first, cnt = 0;
        while (i < g_n && g_items[ord[i]].disk < d) i++;
        first = i;
        for (k = first; k < g_n && g_items[ord[k]].disk == d; k++) {
            ITEM *it = &g_items[ord[k]];
            if (it->state != ST_OK) continue;
            bytes += it->size; cl += it->cost; cnt++;
        }
        line(&b, L'-');
        sb_s(&b, L"disk"); sb_plain(&b, d, 0);
        sb_s(&b, L"   files: "); sb_u(&b, cnt, 0);
        sb_s(&b, L"   total: "); sb_u(&b, bytes, 0);
        sb_s(&b, L" B   used: "); sb_pct(&b, cl, cap);
        sb_s(&b, L"\r\n");
        line(&b, L'-');
        for (k = first; k < g_n && g_items[ord[k]].disk == d; k++) {
            ITEM *it = &g_items[ord[k]];
            sb_u(&b, it->size, 18);
            sb_s(&b, L" B  ");
            sb_s(&b, it->newName ? it->newName : it->name);
            if (it->newName || it->name != it->rel) { sb_s(&b, L"   <- "); sb_s(&b, it->rel); }
            if (it->state == ST_FAILED) sb_s(&b, L"   [ERROR - NOT COPIED]");
            if (it->changed) sb_s(&b, L"   [size changed while running]");
            sb_s(&b, L"\r\n");
        }
        sb_s(&b, L"\r\n");
        i = k;
    }

    for (i = 0; i < g_n; i++) {
        ITEM *it = &g_items[i];
        if (it->state == ST_TOOBIG) nBig++;
        else if (it->state == ST_FAILED) nFail++;
        else { nOk++; sum += it->size; if (it->newName) nRen++; if (it->changed) nChg++; }
    }
    if (nBig) {
        line(&b, L'-');
        sb_s(&b, L"SKIPPED - files larger than a single medium\r\n");
        line(&b, L'-');
        for (i = 0; i < g_n; i++) if (g_items[i].state == ST_TOOBIG) {
            sb_u(&b, g_items[i].size, 18); sb_s(&b, L" B  "); sb_s(&b, g_items[i].rel); sb_s(&b, L"\r\n");
        }
        sb_s(&b, L"\r\n");
    }
    if (g_warnN) {
        line(&b, L'-');
        sb_s(&b, L"SKIPPED FOLDERS - no access, or links\r\n");
        line(&b, L'-');
        sb_s(&b, sb_get(&g_warn));
        sb_s(&b, L"\r\n");
    }

    line(&b, L'=');
    sb_s(&b, L"SUMMARY\r\n");
    line(&b, L'=');
    sb_s(&b, L"Number of media:                ");   sb_u(&b, disks, 0);
    sb_s(&b, L"\r\nTheoretical minimum:            "); sb_u(&b, lb, 0);
    sb_s(&b, disks <= lb ? L"  (the result is optimal)" : L"  (no smaller number was found)");
    sb_s(&b, L"\r\nFiles copied:                   "); sb_u(&b, nOk, 0);
    sb_s(&b, L"\r\nTotal size:                     "); sb_u(&b, sum, 0); sb_s(&b, L" B");
    {
        U64 cl = 0;
        for (i = 0; i < g_n; i++) if (g_items[i].state == ST_OK) cl += g_items[i].cost;
        sb_s(&b, L"\r\nAverage medium usage:           "); sb_pct(&b, cl, (U64)cap * disks);
    }
    sb_s(&b, L"\r\nRenamed files:                  "); sb_u(&b, nRen, 0);
    sb_s(&b, L"\r\nSkipped (too large):            "); sb_u(&b, nBig, 0);
    sb_s(&b, L"\r\nCopy errors:                    "); sb_u(&b, nFail, 0);
    sb_s(&b, L"\r\nSkipped folders:                "); sb_u(&b, g_warnN, 0);
    if (nChg) { sb_s(&b, L"\r\nFiles with changed size:        "); sb_u(&b, nChg, 0); }
    sb_s(&b, L"\r\n\r\nUsage includes rounding files up to whole allocation units.\r\n");

    for (k = 1; k < 1000 && !b.fail; k++) {
        SB nm = {0};
        sb_s(&nm, L"report");
        if (k > 1) sb_plain(&nm, k, 0);
        sb_s(&nm, L".txt");
        join(g_p1, J.dst, sb_get(&nm));
        sb_free(&nm);
        if (f_attr(g_p1) != 0xFFFFFFFF) continue;
        if (write_text(g_p1, sb_get(&b))) res = g_p1;
        break;
    }
    sb_free(&b);
    return res;
}

/* ------------------------------------------------------------------ */
/* Worker thread                                                       */
/* ------------------------------------------------------------------ */
static int pack_tick(DWORD bins, DWORD lb)
{
    if (due()) {
        SB s = {0};
        sb_s(&s, L"Looking for the best arrangement... media: ");
        sb_u(&s, bins, 0);
        sb_s(&s, L" (theoretical minimum: ");
        sb_u(&s, lb, 0);
        sb_s(&s, L")");
        status(sb_get(&s), 0);
        sb_free(&s);
    }
    return g_cancel != 0;
}

static void disk_dir(WCHAR *out, DWORD d)
{
    SB s = {0};
    sb_s(&s, L"disk");
    sb_plain(&s, d, 0);
    join(out, J.dst, sb_get(&s));
    sb_free(&s);
}

static BOOL work(void)      /* TRUE - finished and the user wants the folder opened */
{
    DWORD i, k, m = 0, cap, entCap, nBig = 0, disks = 0, lb = 0, nFail = 0, nChg = 0;
    DWORD *idx = NULL, *sz = NULL, *en = NULL, *bin = NULL, *seen = NULL, *cnt = NULL;
    U64 bytes = 0, space;
    SB s = {0};
    BOOL ok = FALSE;
    int rc;

    status(L"Searching for files...", 0);
    rc = scan();
    if (rc == 1) goto cancelled;
    if (rc == 2) goto nomem;
    if (g_n == 0) {
        ask(g_warnN ? L"No files found (some folders could not be read)."
                    : L"The selected folder contains no files.", MB_OK | MB_ICONINFORMATION);
        goto out;
    }

    idx = (DWORD *)mem_alloc(g_n, sizeof(DWORD));
    sz  = (DWORD *)mem_alloc(g_n, sizeof(DWORD));
    en  = (DWORD *)mem_alloc(g_n, sizeof(DWORD));
    bin = (DWORD *)mem_alloc(g_n, sizeof(DWORD));
    if (!idx || !sz || !en || !bin) goto nomem;

    /* repeated names may get a " (2)" suffix, so reserve entries for it */
    for (i = 0; i < g_n; i++) idx[i] = i;
    if (!sort_idx(idx, g_n, by_name)) goto nomem;
    for (i = 0; i < g_n; i++) {
        ITEM *it = &g_items[idx[i]];
        it->grp = idx[i];
        if (i && by_name(idx[i - 1], idx[i]) == 0) {
            it->grp = g_items[idx[i - 1]].grp;
            it->dup = g_items[idx[i - 1]].dup = 1;
        }
    }

    cap = (DWORD)(J.med.bytes / J.med.cluster);
    entCap = J.med.entries ? J.med.entries - 1 : 0x7FFFFFFF;    /* -1: volume label */
    for (i = 0; i < g_n; i++) {
        ITEM *it = &g_items[i];
        U64 c = it->size / J.med.cluster + (it->size % J.med.cluster != 0) + J.med.perFile;
        it->ents = J.med.entries ? dir_entries(it->name, it->dup ? 8 : 0) : 1;
        if (c > cap || it->ents > entCap) { it->state = ST_TOOBIG; nBig++; continue; }
        it->cost = (DWORD)c;
        bytes += it->size;
        idx[m++] = i;
    }
    if (!sort_idx(idx, m, by_cost)) goto nomem;
    for (i = 0; i < m; i++) { sz[i] = g_items[idx[i]].cost; en[i] = g_items[idx[i]].ents; }

    rc = pack_run(m, sz, en, cap, entCap, OPT_TIME_MS, bin, &disks, &lb, pack_tick);
    if (rc == PACK_CANCELLED) goto cancelled;
    if (rc == PACK_NOMEM) goto nomem;

    if (m == 0) {
        ask(L"No file fits on a single medium.\n\nChoose a larger medium.", MB_OK | MB_ICONWARNING);
        goto out;
    }

    /* number the media starting from the fullest */
    g_fill = (U64 *)mem_alloc(disks, sizeof(U64));
    seen = (DWORD *)mem_alloc(disks, sizeof(DWORD));
    cnt = (DWORD *)mem_alloc(disks, sizeof(DWORD));
    if (!g_fill || !seen || !cnt) goto nomem;
    for (i = 0; i < m; i++) g_fill[bin[i]] += sz[i];
    for (i = 0; i < disks; i++) seen[i] = i;
    if (!sort_idx(seen, disks, by_fill)) goto nomem;
    for (i = 0; i < disks; i++) cnt[seen[i]] = i + 1;
    for (i = 0; i < m; i++) g_items[idx[i]].disk = cnt[bin[i]];

    sb_s(&s, L"Files to place: "); sb_u(&s, m, 0);
    sb_s(&s, L" ("); sb_u(&s, bytes, 0); sb_s(&s, L" B)\nMedia needed: "); sb_u(&s, disks, 0);
    if (disks <= lb) sb_s(&s, L" - the smallest possible number");
    else { sb_s(&s, L" (theoretical minimum: "); sb_u(&s, lb, 0); sb_s(&s, L")"); }
    if (nBig) {
        sb_s(&s, L"\n\nWARNING: files larger than a single medium that will be skipped: "); sb_u(&s, nBig, 0);
        for (i = k = 0; i < g_n && k < 5; i++)
            if (g_items[i].state == ST_TOOBIG) {
                DWORD l = wlen(g_items[i].rel);
                sb_s(&s, L"\n   ");
                if (l > 100) sb_s(&s, L"...");
                sb_s(&s, l > 100 ? g_items[i].rel + l - 100 : g_items[i].rel);
                k++;
            }
        if (nBig > k) sb_s(&s, L"\n   ...");
    }
    if (g_warnN) {
        sb_s(&s, L"\n\nWARNING: skipped folders (no access, or links): "); sb_u(&s, g_warnN, 0);
    }
    sb_s(&s, L"\n\nThe original files will not be changed. Start copying?");
    status(L"Waiting for confirmation...", 0);
    if (ask(sb_get(&s), MB_YESNO | (nBig || g_warnN ? MB_ICONWARNING : MB_ICONQUESTION)) != IDYES) goto cancelled;

    /* destination folder */
    if (!mkdir_all(J.dst)) { ask(L"Cannot create the destination folder.", MB_OK | MB_ICONERROR); goto out; }
    for (i = 1; i <= disks; i++) {
        disk_dir(g_p1, i);
        if (f_attr(g_p1) != 0xFFFFFFFF) {
            ask(L"The destination already contains disk1, disk2... folders.\n\n"
                L"Delete them or choose another destination folder.", MB_OK | MB_ICONERROR);
            goto out;
        }
    }
    if (free_space(J.dst, &space) && space < bytes) {
        sb_reset(&s);
        sb_s(&s, L"Not enough free space in the destination folder.\n\nNeeded: "); sb_u(&s, bytes, 0);
        sb_s(&s, L" B\nFree: "); sb_u(&s, space, 0); sb_s(&s, L" B");
        ask(sb_get(&s), MB_OK | MB_ICONERROR);
        goto out;
    }

    /* copy, medium by medium */
    mem_free(seen); mem_free(cnt);
    seen = (DWORD *)mem_alloc(g_n, sizeof(DWORD));      /* per name group: last medium... */
    cnt  = (DWORD *)mem_alloc(g_n, sizeof(DWORD));      /* ...and last number used */
    if (!seen || !cnt) goto nomem;
    for (i = 0; i < g_n; i++) idx[i] = i;
    if (!sort_idx(idx, g_n, by_disk)) goto nomem;
    g_done = 0; g_total = bytes; g_curDisk = 0; g_doneN = 0; g_planN = m;
    for (i = 0; i < g_n; i++) {
        ITEM *it = &g_items[idx[i]];
        U64 got;
        DWORD err = 0;
        if (it->state != ST_OK) continue;
        if (it->disk != g_curDisk) {
            g_curDisk = it->disk;
            disk_dir(g_p3, g_curDisk);
            if (!f_mkdir(g_p3)) { ask(L"Cannot create the disk folder.", MB_OK | MB_ICONERROR); goto out; }
        }
        if (seen[it->grp] != it->disk) { seen[it->grp] = it->disk; cnt[it->grp] = 0; }
        k = ++cnt[it->grp];
        copy_status();
        for (;;) {
            it->newName = NULL;
            if (k > 1) {
                it->newName = numbered(it->name, k);
                if (!it->newName) goto nomem;
            }
            if (!join(g_p1, J.src, it->rel) || !join(g_p2, g_p3, it->newName ? it->newName : it->name)) {
                rc = CP_ERR; err = ERROR_FILENAME_EXCED_RANGE;
            } else rc = copy_file(g_p1, g_p2, it->attr, &got, &err);
            if (rc == CP_EXISTS) { k = ++cnt[it->grp]; continue; }
            if (rc == CP_OK) { if (got != it->size) { it->changed = 1; nChg++; } break; }
            if (rc == CP_CANCEL) goto cancelled;
            sb_reset(&s);
            sb_s(&s, L"Could not copy the file:\n"); sb_s(&s, it->rel); sb_s(&s, L"\n\n");
            err_text(&s, err);
            rc = ask(sb_get(&s), MB_ABORTRETRYIGNORE | MB_ICONERROR);
            if (rc == IDRETRY) continue;
            if (rc != IDIGNORE) goto cancelled;
            it->state = ST_FAILED;
            nFail++;
            break;
        }
        g_doneN++;
    }

    sb_reset(&s);
    sb_s(&s, L"Done.\n\nFolders created: "); sb_u(&s, disks, 0);
    sb_s(&s, L"\nFiles copied: "); sb_u(&s, m - nFail, 0);
    if (nFail) { sb_s(&s, L"\nCopy errors: "); sb_u(&s, nFail, 0); }
    if (nBig) { sb_s(&s, L"\nSkipped (too large): "); sb_u(&s, nBig, 0); }
    if (nChg) {
        sb_s(&s, L"\n\nWARNING: files whose size changed while running: "); sb_u(&s, nChg, 0);
        sb_s(&s, L"\nCheck that their folders still fit on the medium.");
    }
    if (J.report) {
        WCHAR *rp;
        status(L"Writing the report...", 1000);
        rp = report(idx, disks, lb, cap);
        if (rp) { sb_s(&s, L"\n\nReport: "); sb_s(&s, rp); }
        else sb_s(&s, L"\n\nThe report could not be saved.");
    }
    sb_s(&s, L"\n\nOpen the destination folder?");
    status(L"Done.", 1000);
    ok = ask(sb_get(&s), MB_YESNO | (nFail || nChg ? MB_ICONWARNING : MB_ICONINFORMATION)) == IDYES;
    goto out;

nomem:
    ask(L"Out of memory.", MB_OK | MB_ICONERROR);
    goto out;
cancelled:
    if (g_curDisk) ask(L"Cancelled. The disk1, disk2... folders created so far are incomplete "
                       L"and remain in the destination folder.", MB_OK | MB_ICONWARNING);
out:
    if (!ok) status(L"", 0);
    mem_free(idx); mem_free(sz); mem_free(en); mem_free(bin); mem_free(seen); mem_free(cnt);
    mem_free(g_fill); g_fill = NULL;
    sb_free(&s);
    return ok;
}

static DWORD WINAPI worker(LPVOID arg)
{
    BOOL open;
    (void)arg;
    g_n = g_cap = g_warnN = g_curDisk = 0;
    open = work();
    mem_free(g_items);
    g_items = NULL;
    sb_free(&g_warn);
    ar_free();
    PostMessageA(g_dlg, WMA_DONE, open, 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Window                                                              */
/* ------------------------------------------------------------------ */
static WCHAR g_ui[MAXP];

static BOOL read_medium(HWND h, MEDIUM *m)
{
    int sel = (int)SendDlgItemMessageA(h, IDC_MEDIUM, CB_GETCURSEL, 0, 0);
    if (sel < 0) return FALSE;
    *m = MEDIA[sel];
    if (sel == CUSTOM) {
        WCHAR t[16];
        U64 v = 0;
        int i, unit = (int)SendDlgItemMessageA(h, IDC_UNIT, CB_GETCURSEL, 0, 0);
        ui_get(h, IDC_CUSTOM, t, 16);
        for (i = 0; t[i]; i++) {
            if (t[i] < L'0' || t[i] > L'9' || i > 8) return FALSE;
            v = v * 10 + (t[i] - L'0');
        }
        for (; unit >= 0; unit--) v *= 1024;
        if (v < 1024 || v > ((U64)16 << 40)) return FALSE;
        m->bytes = v;
        /* typical FAT allocation units for this size */
        m->cluster = v < 4194304 ? 512 : v < ((U64)4 << 30) ? 4096 : 32768;
    }
    return TRUE;
}

static void show_medium(HWND h)
{
    MEDIUM m;
    SB s = {0};
    BOOL cust = SendDlgItemMessageA(h, IDC_MEDIUM, CB_GETCURSEL, 0, 0) == CUSTOM;
    EnableWindow(GetDlgItem(h, IDC_CUSTOM), cust && !g_running);
    EnableWindow(GetDlgItem(h, IDC_UNIT), cust && !g_running);
    if (read_medium(h, &m)) {
        sb_s(&s, L"Data space: ");
        sb_u(&s, m.bytes, 0);
        sb_s(&s, L" B, allocation unit: ");
        sb_u(&s, m.cluster, 0);
        sb_s(&s, L" B");
    } else sb_s(&s, L"Enter the medium size (whole number).");
    ui_set(h, IDC_INFO, sb_get(&s));
    sb_free(&s);
}

static void set_running(HWND h, BOOL on)
{
    static const int ids[] = { IDC_SRC, IDC_SRCB, IDC_DST, IDC_DSTB, IDC_MEDIUM, IDC_RECURSE, IDC_REPORT, IDOK };
    int i;
    g_running = on;
    if (on) SetFocus(GetDlgItem(h, IDCANCEL));
    for (i = 0; i < sizeof ids / sizeof ids[0]; i++) EnableWindow(GetDlgItem(h, ids[i]), !on);
    ui_set(h, IDCANCEL, on ? L"Cancel" : L"Close");
    EnableWindow(GetDlgItem(h, IDCANCEL), TRUE);
    show_medium(h);
    if (!on) SetFocus(GetDlgItem(h, IDOK));
}

static int CALLBACK browse_cb(HWND h, UINT msg, LPARAM lp, LPARAM data)
{
    (void)lp;
    if (msg == BFFM_INITIALIZED && data)
        SendMessageA(h, g_nt ? BFFM_SETSELECTIONW : BFFM_SETSELECTIONA, TRUE, data);
    return 0;
}

static void browse(HWND h, int id, const WCHAR *title)
{
    static WCHAR path[MAX_PATH + 1];
    LPITEMIDLIST pidl;
    BOOL ok = FALSE;
    char *t = NULL, *cur = NULL, a[MAX_PATH + 1];

    ui_get(h, id, g_ui, MAXP);
    if (g_nt) {
        BROWSEINFOW bi;
        ZeroMemory(&bi, sizeof bi);
        bi.hwndOwner = h;
        bi.lpszTitle = title;
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        bi.lpfn = browse_cb;
        bi.lParam = g_ui[0] ? (LPARAM)g_ui : 0;
        pidl = pSHBrowseForFolderW(&bi);
        if (pidl) ok = pSHGetPathFromIDListW(pidl, path);
    } else {
        BROWSEINFOA bi;
        ZeroMemory(&bi, sizeof bi);
        t = a_dup(title);
        cur = g_ui[0] ? a_dup(g_ui) : NULL;
        bi.hwndOwner = h;
        bi.lpszTitle = t;
        bi.ulFlags = BIF_RETURNONLYFSDIRS;
        bi.lpfn = browse_cb;
        bi.lParam = (LPARAM)cur;
        pidl = SHBrowseForFolderA(&bi);
        if (pidl) ok = SHGetPathFromIDListA(pidl, a);
        if (ok) MultiByteToWideChar(CP_ACP, 0, a, -1, path, MAX_PATH + 1);
        mem_free(t);
        mem_free(cur);
    }
    if (pidl) CoTaskMemFree(pidl);
    if (ok) ui_set(h, id, path);
}

/* suggested destination: next to the source */
static void suggest_dst(HWND h)
{
    DWORD n;
    if (!g_dstAuto) return;
    ui_get(h, IDC_SRC, g_ui, MAXP - 16);
    n = wlen(g_ui);
    while (n && g_ui[n - 1] == L'\\') g_ui[--n] = 0;
    if (n == 2 && g_ui[1] == L':') wcpy(g_ui + n, L"\\disks");
    else if (n) wcpy(g_ui + n, L"_disks");
    g_setting = TRUE;
    ui_set(h, IDC_DST, g_ui);
    g_setting = FALSE;
}

static void complain(HWND h, int id, const WCHAR *s)
{
    ui_msg(h, s, MB_OK | MB_ICONWARNING);
    SetFocus(GetDlgItem(h, id));
}

static void start(HWND h)
{
    HANDLE th;
    DWORD tid;
    WCHAR *full = J.src;

    ui_get(h, IDC_SRC, g_ui, MAXP);
    if (!g_ui[0]) { complain(h, IDC_SRC, L"Select the folder with files."); return; }
    if (!f_full(g_ui, full) || !is_dir(full)) { complain(h, IDC_SRC, L"The source folder does not exist."); return; }
    ui_get(h, IDC_DST, g_ui, MAXP);
    if (!g_ui[0]) { complain(h, IDC_DST, L"Select the destination folder."); return; }
    if (!f_full(g_ui, J.dst)) { complain(h, IDC_DST, L"Invalid destination path."); return; }
    if (w_cmpi(J.src, J.dst) == 0) { complain(h, IDC_DST, L"The destination must differ from the source folder."); return; }
    if (!read_medium(h, &J.med)) { complain(h, IDC_CUSTOM, L"Enter a valid medium size (1 KB to 16 TB)."); return; }
    if (J.med.name == MEDIA[CUSTOM].name) wcpy(J.medName, L"Custom size");
    else wcpy(J.medName, J.med.name);
    J.recurse = IsDlgButtonChecked(h, IDC_RECURSE) == BST_CHECKED;
    J.report = IsDlgButtonChecked(h, IDC_REPORT) == BST_CHECKED;

    g_cancel = 0;
    set_running(h, TRUE);
    th = CreateThread(NULL, 0, worker, NULL, 0, &tid);
    if (th) CloseHandle(th);
    else { set_running(h, FALSE); ui_msg(h, L"Cannot start the worker thread.", MB_OK | MB_ICONERROR); }
}

static INT_PTR CALLBACK dlg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD i;
    switch (msg) {
    case WM_INITDIALOG:
        g_dlg = h;
        SendMessageA(h, WM_SETICON, ICON_BIG, (LPARAM)LoadIconA(g_inst, MAKEINTRESOURCEA(IDI_APP)));
        SendMessageA(h, WM_SETICON, ICON_SMALL, (LPARAM)LoadImageA(g_inst, MAKEINTRESOURCEA(IDI_APP),
                     IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        for (i = 0; i < NMEDIA; i++) ui_combo(h, IDC_MEDIUM, MEDIA[i].name);
        SendDlgItemMessageA(h, IDC_MEDIUM, CB_SETCURSEL, DEFAULT_MEDIUM, 0);
        ui_combo(h, IDC_UNIT, L"KB");
        ui_combo(h, IDC_UNIT, L"MB");
        ui_combo(h, IDC_UNIT, L"GB");
        SendDlgItemMessageA(h, IDC_UNIT, CB_SETCURSEL, 1, 0);
        SendDlgItemMessageA(h, IDC_CUSTOM, EM_LIMITTEXT, 9, 0);
        SendDlgItemMessageA(h, IDC_PROGRESS, PBM_SETRANGE, 0, MAKELPARAM(0, 1000));
        CheckDlgButton(h, IDC_RECURSE, BST_CHECKED);
        show_medium(h);
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_SRCB: browse(h, IDC_SRC, L"Select the folder with files:"); break;
        case IDC_DSTB: browse(h, IDC_DST, L"Select where the disk1, disk2... folders will be created:"); break;
        case IDC_SRC:  if (HIWORD(wp) == EN_CHANGE) suggest_dst(h); break;
        case IDC_DST:  if (HIWORD(wp) == EN_CHANGE && !g_setting) g_dstAuto = GetWindowTextLengthA(GetDlgItem(h, IDC_DST)) == 0; break;
        case IDC_MEDIUM: case IDC_UNIT: if (HIWORD(wp) == CBN_SELCHANGE) show_medium(h); break;
        case IDC_CUSTOM: if (HIWORD(wp) == EN_CHANGE) show_medium(h); break;
        case IDOK: if (!g_running) start(h); break;
        case IDCANCEL:
            if (!g_running) EndDialog(h, 0);
            else { g_cancel = 1; EnableWindow(GetDlgItem(h, IDCANCEL), FALSE); }
            break;
        }
        return TRUE;

    case WMA_STATUS:
        ui_set(h, IDC_STATUS, (const WCHAR *)lp);
        SendDlgItemMessageA(h, IDC_PROGRESS, PBM_SETPOS, wp, 0);
        return TRUE;
    case WMA_ASK: {
        ASK *a = (ASK *)lp;
        a->result = ui_msg(h, a->text, a->flags);
        return TRUE;
    }
    case WMA_DONE:
        set_running(h, FALSE);
        if (wp) {
            if (g_nt) pShellExecuteW(h, L"open", J.dst, NULL, NULL, SW_SHOWNORMAL);
            else { char *a = a_dup(J.dst); if (a) ShellExecuteA(h, "open", a, NULL, NULL, SW_SHOWNORMAL); mem_free(a); }
        }
        return TRUE;
    }
    return FALSE;
}

static int run(void)
{
    const char *c = GetCommandLineA();
    BOOL ansi = FALSE;
    /* /ansi - forces the Windows 95/98/Me code path (for testing) */
    for (; *c; c++)
        if (c[0] == '/' && c[1] == 'a' && c[2] == 'n' && c[3] == 's' && c[4] == 'i' && !c[5]) ansi = TRUE;
    g_inst = GetModuleHandleA(NULL);
    load_api(ansi);
    SetErrorMode(SEM_FAILCRITICALERRORS);
    InitCommonControls();
    CoInitialize(NULL);
    if (g_nt) pDialogBoxParamW(g_inst, (LPCWSTR)MAKEINTRESOURCEA(IDD_MAIN), NULL, dlg_proc, 0);
    else DialogBoxParamA(g_inst, MAKEINTRESOURCEA(IDD_MAIN), NULL, dlg_proc, 0);
    CoUninitialize();
    return 0;
}

#ifdef NOCRT
void __cdecl entry(void) { ExitProcess(run()); }
#else
int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPSTR c, int d) { (void)a; (void)b; (void)c; (void)d; return run(); }
#endif
