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
 * Build: see build.sh */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

#include "../common/wacup_plugin.h"

#define INI_SECTION                  L"wacup_winefixes"
#define MAX_TRACKED_WINDOWS          64
#define SCAN_INTERVAL_MS             250
#define MAX_LOGGED_VETOES_PER_WINDOW 12

typedef struct {
    HWND hwnd;
    WNDPROC original_proc;
    wchar_t title[48];
    long windowposchanging_count;
    long nomove_added_count;   /* times the window's own handler added SWP_NOMOVE */
    long nomove_removed_count; /* times we took it out again */
    int vetoes_logged;
} TrackedWindow;

static TrackedWindow tracked[MAX_TRACKED_WINDOWS];
static int tracked_count;

/* settings */
static int unveto_moves = 1;
static int logging;
static int on_wine;
static wchar_t plugin_dir[MAX_PATH];
static wchar_t ini_path[MAX_PATH];

static FILE *log_file;
static UINT_PTR scan_timer;
static int scan_ticks;

static void log_printf(const char *format, ...)
{
    if (!log_file) return;

    va_list args;
    va_start(args, format);
    vfprintf(log_file, format, args);
    va_end(args);
    fflush(log_file);
}

static TrackedWindow *find_tracked(HWND hwnd)
{
    for (int i = 0; i < tracked_count; i++) {
        if (tracked[i].hwnd == hwnd) return &tracked[i];
    }
    return NULL;
}

/* ---- the fix ---- */

static void undo_added_nomove(TrackedWindow *window, WINDOWPOS *pos, UINT flags_before, int x_before, int y_before)
{
    window->nomove_added_count++;

    if (unveto_moves) {
        pos->flags &= ~SWP_NOMOVE;
        pos->x = x_before;
        pos->y = y_before;
        window->nomove_removed_count++;
    }

    if (logging && window->vetoes_logged < MAX_LOGGED_VETOES_PER_WINDOW) {
        window->vetoes_logged++;
        log_printf("%ls hwnd=%p NOMOVE added by window proc (flags %#x -> %#x) x=%d y=%d%s\n", window->title,
                   window->hwnd, flags_before, pos->flags, x_before, y_before, unveto_moves ? " [removed]" : "");
    }
}

static LRESULT CALLBACK subclass_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    TrackedWindow *window = find_tracked(hwnd);
    if (!window) return DefWindowProcW(hwnd, message, wparam, lparam);

    if (message != WM_WINDOWPOSCHANGING) return CallWindowProcW(window->original_proc, hwnd, message, wparam, lparam);

    WINDOWPOS *pos = (WINDOWPOS *)lparam;
    UINT flags_before = pos->flags;
    int x_before = pos->x, y_before = pos->y;

    LRESULT result = CallWindowProcW(window->original_proc, hwnd, message, wparam, lparam);

    window->windowposchanging_count++;
    int nomove_was_added = !(flags_before & SWP_NOMOVE) && (pos->flags & SWP_NOMOVE);
    if (nomove_was_added) undo_added_nomove(window, pos, flags_before, x_before, y_before);

    return result;
}

/* Only WACUP's own window classes have the behaviour; leave tooltips, IME and everything else alone. */
static BOOL is_wacup_window_class(const wchar_t *class_name)
{
    return !wcscmp(class_name, L"BaseWindow_RootWnd") || !wcscmp(class_name, L"Winamp Gen");
}

static BOOL CALLBACK track_new_window(HWND hwnd, LPARAM unused)
{
    DWORD process_id;
    DWORD thread_id = GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id != GetCurrentProcessId() || thread_id != GetCurrentThreadId()) return TRUE; /* UI thread only */
    if (find_tracked(hwnd) || tracked_count >= MAX_TRACKED_WINDOWS) return TRUE;

    wchar_t title[48] = L"";
    wchar_t class_name[48] = L"";
    GetWindowTextW(hwnd, title, 48);
    GetClassNameW(hwnd, class_name, 48);
    if (!is_wacup_window_class(class_name)) return TRUE;

    TrackedWindow *window = &tracked[tracked_count];
    wcscpy(window->title, title[0] ? title : class_name);
    window->hwnd = hwnd;
    window->original_proc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)subclass_proc);
    tracked_count++;

    log_printf("hooked hwnd=%p class=%ls title=%ls\n", hwnd, class_name, title);
    return TRUE;
}

static void write_summary(void)
{
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\wacup_winefixes.summary", plugin_dir);
    FILE *file = _wfopen(path, L"w");
    if (!file) return;

    fprintf(file, "unveto_moves=%d windows=%d\n", unveto_moves, tracked_count);
    for (int i = 0; i < tracked_count; i++) {
        const TrackedWindow *window = &tracked[i];
        fprintf(file, "%ls|%p|changing=%ld|nomove_added=%ld|removed=%ld\n", window->title, window->hwnd,
                window->windowposchanging_count, window->nomove_added_count, window->nomove_removed_count);
    }
    fclose(file);
}

/* WACUP creates its windows lazily, so look for new ones on a timer. */
static VOID CALLBACK scan_for_windows(HWND unused_hwnd, UINT unused_message, UINT_PTR unused_id, DWORD unused_time)
{
    EnumWindows(track_new_window, 0);

    if (logging && ++scan_ticks % 4 == 0) write_summary();
}

/* ---- Configure dialog (Preferences > Plugins > General Purpose > wacup_winefixes > Configure) ---- */

#define ID_ENABLE_CHECKBOX 101

static winampGeneralPurposePlugin plugin;
static HWND config_window;
static HWND enable_checkbox;
static int config_done;

static void close_config_dialog(HWND dialog)
{
    config_done = 1;
    DestroyWindow(dialog);
}

static LRESULT CALLBACK config_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_COMMAND:
        if (LOWORD(wparam) == IDOK) {
            unveto_moves = SendMessageW(enable_checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED; /* applies at once */
            write_ini_flag(INI_SECTION, L"unveto_moves", unveto_moves, ini_path);
            close_config_dialog(hwnd);
            return 0;
        }
        if (LOWORD(wparam) == IDCANCEL) {
            close_config_dialog(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE: close_config_dialog(hwnd); return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void config(void)
{
    if (config_window) {
        SetForegroundWindow(config_window);
        return;
    }

    HWND owner = config_owner_window(plugin.hwndParent);
    config_window =
        create_config_window(L"wacup_winefixes_cfg", L"wacup_winefixes", config_window_proc, 400, 190, owner);

    wchar_t description[256];
    swprintf(description, 256,
             L"Stops WACUP's windows (Lyrics, Playlist Editor, Media Library ...) from cancelling window moves "
             L"made by the desktop. Fixes windows that cannot be dragged under Wine (e.g. GNOME). "
             L"Running under Wine: %ls.",
             on_wine ? L"yes" : L"no");
    create_child_control(config_window, L"STATIC", description, SS_LEFT, 12, 10, 370, 56, 0);

    enable_checkbox = create_child_control(config_window, L"BUTTON", L"Enable the window move fix",
                                           BS_AUTOCHECKBOX | WS_TABSTOP, 12, 76, 370, 22, ID_ENABLE_CHECKBOX);
    SendMessageW(enable_checkbox, BM_SETCHECK, unveto_moves ? BST_CHECKED : BST_UNCHECKED, 0);

    create_child_control(config_window, L"STATIC",
                         L"Other options (wine_only, log) are in wacup_winefixes.ini next to the plugin.", SS_LEFT, 12,
                         104, 370, 18, 0);
    create_child_control(config_window, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 210, 128, 80, 26, IDOK);
    create_child_control(config_window, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 300, 128, 80, 26, IDCANCEL);

    config_done = 0;
    run_config_dialog(config_window, owner, &config_done);
    config_window = NULL;
}

/* ---- plugin entry points ---- */

static void open_log(void)
{
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\wacup_winefixes.log", plugin_dir);
    log_file = _wfopen(path, L"w");
    log_printf("wacup_winefixes init unveto_moves=%d wine=%d tid=%lu\n", unveto_moves, on_wine, GetCurrentThreadId());
}

static int init(void)
{
    get_plugin_dir((const void *)init, plugin_dir, MAX_PATH);
    swprintf(ini_path, MAX_PATH, L"%ls\\wacup_winefixes.ini", plugin_dir);

    unveto_moves = GetPrivateProfileIntW(INI_SECTION, L"unveto_moves", 1, ini_path);
    logging = GetPrivateProfileIntW(INI_SECTION, L"log", 0, ini_path);
    int wine_only = GetPrivateProfileIntW(INI_SECTION, L"wine_only", 1, ini_path);
    on_wine = running_under_wine();

    if (wine_only && !on_wine) return 0; /* real Windows: do nothing */

    if (logging) open_log();
    scan_timer = SetTimer(NULL, 0, SCAN_INTERVAL_MS, scan_for_windows);
    return 0;
}

static void quit(void)
{
    if (scan_timer) KillTimer(NULL, scan_timer);
    scan_timer = 0;

    for (int i = 0; i < tracked_count; i++) {
        if (IsWindow(tracked[i].hwnd))
            SetWindowLongPtrW(tracked[i].hwnd, GWLP_WNDPROC, (LONG_PTR)tracked[i].original_proc);
    }

    if (logging) write_summary();
    if (log_file) fclose(log_file);
    log_file = NULL;
}

static winampGeneralPurposePlugin plugin = {
    GEN_PLUGIN_VERSION, "wacup_winefixes (window move fixes for Wine)", init, config, quit, NULL, NULL};

__declspec(dllexport) winampGeneralPurposePlugin *winampGetGeneralPurposePlugin(void)
{
    return &plugin;
}

__declspec(dllexport) int winampUninstallPlugin(HINSTANCE instance, HWND parent, int reason)
{
    return 0;
}
