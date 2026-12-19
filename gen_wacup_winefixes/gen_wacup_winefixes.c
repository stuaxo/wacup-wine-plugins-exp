/* wacup_winefixes: a small in-process plugin with fixes for running WACUP under Wine.
 * File must be named gen_*.dll for WACUP to load it (classic Winamp general-purpose plugin API).
 *
 * Fix 1 (unveto_moves): WACUP's BaseWindow_RootWnd windows (Lyrics, Playlist Editor, Media Library, Waveform
 * Seeker, Album Art, Big Clock ...) add SWP_NOMOVE inside WM_WINDOWPOSCHANGING to any move they did not start.
 * Under a compositor that repositions windows (e.g. GNOME Shell's 32px top bar moves a window at y=0 to y=32) Wine's
 * x11drv then re-requests the old position forever (a ~3000/s ConfigureNotify/SetWindowPos loop) and the window can
 * not be dragged. This plugin subclasses the UI thread's top-level windows and, after the window's own handler has
 * run, removes a SWP_NOMOVE that the handler added (the caller's own flags are never touched).
 *
 * Config (wacup_winefixes.ini next to the DLL), all optional:
 *   [wacup_winefixes]  unveto_moves=1   wine_only=1   log=0
 * The Configure button in the plugin list opens a dialog with an on/off checkbox (applies at once, saved to the ini).
 *   wine_only=1: do nothing when not running under Wine.   log=1: write wacup_winefixes.log/.summary
 * Build: i686-w64-mingw32-windres wacup_winefixes.rc -O coff -o rc.o && i686-w64-mingw32-gcc -O2 -shared -o gen_wacup_winefixes.dll gen_wacup_winefixes.c rc.o -luser32 -lgdi32 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <wchar.h>

typedef struct { int version; char *description; int (*init)(void); void (*config)(void); void (*quit)(void);
                 HWND hwndParent; HINSTANCE hDllInstance; } winampGeneralPurposePlugin;

#define MAXW 64
static struct { HWND h; WNDPROC orig; wchar_t title[48]; long changing, vetoed, fixed; int logged; } W[MAXW];
static int nw, unveto = 1, logging, on_wine; static wchar_t dir[MAX_PATH], inipath[MAX_PATH]; static FILE *lg; static UINT_PTR timer; static int ticks;

static int find(HWND h) { for (int i = 0; i < nw; i++) if (W[i].h == h) return i; return -1; }
static void logf_(const char *fmt, ...) { if (!lg) return; va_list a; va_start(a, fmt); vfprintf(lg, fmt, a); va_end(a); fflush(lg); }

static LRESULT CALLBACK sub(HWND h, UINT m, WPARAM w, LPARAM l)
{
    int i = find(h);
    if (i < 0) return DefWindowProcW(h, m, w, l);
    if (m == WM_WINDOWPOSCHANGING) {
        WINDOWPOS *p = (WINDOWPOS *)l; UINT bf = p->flags; int bx = p->x, by = p->y;
        LRESULT r = CallWindowProcW(W[i].orig, h, m, w, l);
        W[i].changing++;
        if (!(bf & SWP_NOMOVE) && (p->flags & SWP_NOMOVE)) {
            W[i].vetoed++;
            if (unveto) { p->flags &= ~SWP_NOMOVE; p->x = bx; p->y = by; W[i].fixed++; }
            if (logging && W[i].logged < 12) { W[i].logged++;
                logf_("%ls hwnd=%p NOMOVE added by window proc (flags %#x -> %#x) x=%d y=%d%s\n", W[i].title, h, bf, p->flags, bx, by, unveto ? " [removed]" : ""); }
        }
        return r;
    }
    return CallWindowProcW(W[i].orig, h, m, w, l);
}

static BOOL CALLBACK enumproc(HWND h, LPARAM lp)
{
    DWORD pid; DWORD tid = GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || tid != GetCurrentThreadId() || find(h) >= 0 || nw >= MAXW) return TRUE;
    wchar_t t[48] = L"", c[48] = L""; GetWindowTextW(h, t, 48); GetClassNameW(h, c, 48);
    /* Only WACUP's own window class has the behaviour; leave tooltips, IME and everything else alone. */
    if (wcscmp(c, L"BaseWindow_RootWnd") && wcscmp(c, L"Winamp Gen")) return TRUE;
    wcscpy(W[nw].title, t[0] ? t : c);
    W[nw].orig = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)sub); W[nw].h = h;
    logf_("hooked hwnd=%p class=%ls title=%ls\n", h, c, t); nw++; return TRUE;
}

static void summary(void)
{
    wchar_t p[MAX_PATH]; swprintf(p, MAX_PATH, L"%ls\\wacup_winefixes.summary", dir); FILE *f = _wfopen(p, L"w"); if (!f) return;
    fprintf(f, "unveto_moves=%d windows=%d\n", unveto, nw);
    for (int i = 0; i < nw; i++) fprintf(f, "%ls|%p|changing=%ld|nomove_added=%ld|removed=%ld\n", W[i].title, W[i].h, W[i].changing, W[i].vetoed, W[i].fixed);
    fclose(f);
}

static VOID CALLBACK tick(HWND h, UINT m, UINT_PTR id, DWORD t)
{
    EnumWindows(enumproc, 0);
    if (logging && ++ticks % 4 == 0) summary();
}

static winampGeneralPurposePlugin plug;
static HMODULE self_mod;

/* ---- Configure dialog (Preferences > Plugins > General Purpose > wacup_winefixes > Configure) ---- */
#define ID_CHK 101
static HWND cfg_wnd, cfg_chk; static int cfg_done;
static LRESULT CALLBACK cfgproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            unveto = SendMessageW(cfg_chk, BM_GETCHECK, 0, 0) == BST_CHECKED;   /* takes effect immediately */
            WritePrivateProfileStringW(L"wacup_winefixes", L"unveto_moves", unveto ? L"1" : L"0", inipath);
            cfg_done = 1; DestroyWindow(h); return 0;
        }
        if (LOWORD(w) == IDCANCEL) { cfg_done = 1; DestroyWindow(h); return 0; }
        break;
    case WM_CLOSE: cfg_done = 1; DestroyWindow(h); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static HWND mk(const wchar_t *cls, const wchar_t *txt, DWORD st, int x, int y, int w, int h, HWND par, int id)
{
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | st, x, y, w, h, par, (HMENU)(UINT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE); return c;
}
static void config(void)
{
    if (cfg_wnd) { SetForegroundWindow(cfg_wnd); return; }
    static int reg; static const wchar_t *CLS = L"wacup_winefixes_cfg";
    if (!reg) { WNDCLASSW wc = {0}; wc.lpfnWndProc = cfgproc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = CLS; wc.hIcon = LoadIconW(self_mod, MAKEINTRESOURCEW(1));
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW); RegisterClassW(&wc); reg = 1; }
    HWND owner = (plug.hwndParent && IsWindow(plug.hwndParent)) ? plug.hwndParent : NULL;
    int W_ = 400, H_ = 190, sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    cfg_wnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, CLS, L"wacup_winefixes", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                              (sx - W_) / 2, (sy - H_) / 2, W_, H_, owner, NULL, GetModuleHandleW(NULL), NULL);
    wchar_t info[256]; swprintf(info, 256, L"Stops WACUP's windows (Lyrics, Playlist Editor, Media Library ...) from cancelling window moves made by the "
        L"desktop. Fixes windows that cannot be dragged under Wine (e.g. GNOME). Running under Wine: %ls.", on_wine ? L"yes" : L"no");
    mk(L"STATIC", info, SS_LEFT, 12, 10, 370, 56, cfg_wnd, 0);
    cfg_chk = mk(L"BUTTON", L"Enable the window move fix", BS_AUTOCHECKBOX | WS_TABSTOP, 12, 76, 370, 22, cfg_wnd, ID_CHK);
    SendMessageW(cfg_chk, BM_SETCHECK, unveto ? BST_CHECKED : BST_UNCHECKED, 0);
    mk(L"STATIC", L"Other options (wine_only, log) are in wacup_winefixes.ini next to the plugin.", SS_LEFT, 12, 104, 370, 18, cfg_wnd, 0);
    mk(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 210, 128, 80, 26, cfg_wnd, IDOK);
    mk(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 300, 128, 80, 26, cfg_wnd, IDCANCEL);
    ShowWindow(cfg_wnd, SW_SHOW); if (owner) EnableWindow(owner, FALSE);
    cfg_done = 0; MSG msg;
    while (!cfg_done && GetMessageW(&msg, NULL, 0, 0) > 0) { if (!IsDialogMessageW(cfg_wnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); } }
    if (owner) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    cfg_wnd = NULL;
}

static int init(void)
{
    wchar_t path[MAX_PATH]; HMODULE me = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)init, &me);
    self_mod = me; GetModuleFileNameW(me, path, MAX_PATH); wcscpy(dir, path); wchar_t *s = wcsrchr(dir, L'\\'); if (s) *s = 0;
    wchar_t *ini = inipath; swprintf(ini, MAX_PATH, L"%ls\\wacup_winefixes.ini", dir);
    unveto  = GetPrivateProfileIntW(L"wacup_winefixes", L"unveto_moves", 1, ini);
    logging = GetPrivateProfileIntW(L"wacup_winefixes", L"log", 0, ini);
    int wine_only = GetPrivateProfileIntW(L"wacup_winefixes", L"wine_only", 1, ini);
    on_wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL;
    if (wine_only && !on_wine) return 0;            /* real Windows: do nothing */
    if (logging) { wchar_t lp[MAX_PATH]; swprintf(lp, MAX_PATH, L"%ls\\wacup_winefixes.log", dir); lg = _wfopen(lp, L"w");
        logf_("wacup_winefixes init unveto_moves=%d wine=%d tid=%lu\n", unveto, on_wine, GetCurrentThreadId()); }
    timer = SetTimer(NULL, 0, 250, tick); return 0;
}
static void quit(void)
{
    if (timer) KillTimer(NULL, timer); timer = 0;
    for (int i = 0; i < nw; i++) if (IsWindow(W[i].h)) SetWindowLongPtrW(W[i].h, GWLP_WNDPROC, (LONG_PTR)W[i].orig);
    if (logging) summary(); if (lg) fclose(lg); lg = NULL;
}

static winampGeneralPurposePlugin plug = { 0x10, "wacup_winefixes (window move fixes for Wine)", init, config, quit, NULL, NULL };
__declspec(dllexport) winampGeneralPurposePlugin *winampGetGeneralPurposePlugin(void) { return &plug; }
__declspec(dllexport) int winampUninstallPlugin(HINSTANCE h, HWND p, int a) { return 0; }
